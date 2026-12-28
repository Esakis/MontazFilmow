#include "preview/SourceResolver.h"

#include "media/SeekIndex.h"
#include "media/SourceFile.h"

#include <QThreadPool>
#include <QTimerEvent>

#include <atomic>
#include <stdexcept>
#include <utility>

namespace montaz::preview {
namespace {

std::optional<std::int64_t> timestamp(std::int64_t value)
{
    return value == cache::ProxyFrame::missing ? std::nullopt : std::optional{value};
}

} // namespace

const cache::ProxyFrame* ProxySource::frameFor(const core::PlannedClip& clip) const
{
    // Zamrożenie i eksport korzystają z tych samych pikseli oryginału.
    if (clip.frozenFrame || !index || clip.sourcePath != original || clip.stream.index != map.sourceStreamIndex) {
        return nullptr;
    }
    const auto* sample = clip.videoSample ? &*clip.videoSample : nullptr;
    if (clip.frameRange) {
        const auto& range = *clip.frameRange;
        const auto first = range.in.presentationIndex;
        const auto last = range.out.presentationIndex;
        if (first > last || last >= map.frames.size() || range.streamIndex != map.sourceStreamIndex
            || std::int64_t{range.timeBaseNum} * map.sourceTimeBaseDen
                != std::int64_t{range.timeBaseDen} * map.sourceTimeBaseNum) {
            return nullptr;
        }
        const auto matches = [&](const core::SourceFramePoint& point) {
            const auto& frame = map.frames[point.presentationIndex];
            return point.pts == timestamp(frame.sourcePts)
                && point.presentationPts == timestamp(frame.presentationPts)
                && point.presentationPts && point.timeUs == frame.sourceTimeUs;
        };
        const auto endPts = last + 1 < map.frames.size()
            ? map.frames[last + 1].presentationPts : map.sourceEndPts;
        const auto endTime = last + 1 < map.frames.size()
            ? map.frames[last + 1].sourceTimeUs : map.sourceEndUs;
        if (!matches(range.in) || !matches(range.out) || range.end.pts != endPts
            || range.end.timeUs != endTime) {
            return nullptr;
        }
        const auto* exact = clip.exactFrameRangeOffset ? &*clip.exactFrameRangeOffset : nullptr;
        const auto fraction = clip.rate.numerator() == clip.rate.denominator()
            ? clip.startFraction : core::Submicrosecond{};
        if (exact) {
            const auto end = core::addTimestampSpan({}, *range.in.presentationPts,
                                                     endPts, range.timeBaseNum, range.timeBaseDen);
            if (exact->wholeUs < 0 || end < *exact
                || (clip.beforeSourceBoundary ? *exact == core::PreciseTimeUs{} : end == *exact)) {
                return nullptr;
            }
        } else if (clip.frameRangeOffsetUs < 0
                || clip.frameRangeOffsetUs > range.durationOnTimelineUs(fraction)
                || (clip.frameRangeOffsetUs == range.durationOnTimelineUs(fraction) && !sample)) {
            return nullptr;
        }
        return &map.frames[index->findInRange(first, last, clip.frameRangeOffsetUs, fraction, sample,
                                              exact, clip.beforeSourceBoundary)];
    }

    const auto rawOrigin = clip.stream.startUs ? clip.stream.startPts.value_or(0) : 0;
    // Starsze rekordy bez startPts nie pozwalają odtworzyć ułamka PTS.
    if (clip.stream.startUs && !clip.stream.startPts && (sample || clip.exactSourceTime)) {
        return nullptr;
    }
    const auto phase = sample ? std::optional{media::detail::TimelinePhase{
        *sample, clip.startFraction, rawOrigin}} : std::nullopt;
    const auto found = index->lookupTime(clip.sourceUs, phase ? &*phase : nullptr,
        clip.exactSourceTime ? &*clip.exactSourceTime : nullptr, rawOrigin, clip.beforeSourceBoundary);
    return found.index ? &map.frames[*found.index] : nullptr;
}

struct SourceResolver::Work {
    std::stop_source stop;
    std::atomic<qint64> completed = 0;
    std::atomic<qint64> total = 0;
    std::atomic<bool> done = false;
    std::shared_ptr<const ProxySource> result;
    QString error;
};

SourceResolver::SourceResolver(QObject* parent) : QObject(parent) {}

SourceResolver::~SourceResolver()
{
    if (work_) {
        work_->stop.request_stop();
    }
}

void SourceResolver::configure(cache::CacheStore::Options options)
{
    const bool sameDirectory = options.directory == options_.directory;
    const bool sameLimit = options.limitBytes == options_.limitBytes;
    const bool simulation = options.simulateDiskFull || options_.simulateDiskFull;
    options_ = std::move(options);
    if (sameDirectory && sameLimit && !simulation) {
        return;
    }
    if (!sameDirectory || !options_.limitBytes || !proxy_) {
        start(false);
    }
}

void SourceResolver::select(std::filesystem::path source, std::optional<core::SourceFileStamp> stamp)
{
    if (original_ == source && selectedStamp_ == stamp) {
        return;
    }
    if (original_ != source) {
        choice_ = ProxyChoice::Automatic;
    }
    original_ = std::move(source);
    selectedStamp_ = stamp;
    start(false);
}

void SourceResolver::create()
{
    if (state_ == ProxyState::Missing || state_ == ProxyState::Failed) {
        start(true);
    }
}

void SourceResolver::cancel()
{
    if (state_ != ProxyState::Building) {
        return;
    }
    start(false);
}

void SourceResolver::setChoice(ProxyChoice choice)
{
    if (choice_ != choice && (choice != ProxyChoice::Proxy || proxy_)) {
        choice_ = choice;
        emit changed();
    }
}

std::shared_ptr<const ProxySource> SourceResolver::playbackProxy(bool overloaded) const
{
    return (choice_ == ProxyChoice::Proxy || (choice_ == ProxyChoice::Automatic && overloaded))
        ? proxy_ : nullptr;
}

void SourceResolver::invalidate(const std::shared_ptr<const ProxySource>& source)
{
    if (source && source == proxy_) {
        proxy_.reset();
        state_ = ProxyState::Missing;
        error_ = tr("Kopia robocza jest niedostępna. Możesz utworzyć ją ponownie.");
        emit changed();
    }
}

void SourceResolver::start(bool build)
{
    if (work_) {
        work_->stop.request_stop();
        work_.reset();
    }
    if (timer_) {
        killTimer(std::exchange(timer_, 0));
    }
    proxy_.reset();
    completed_ = total_ = 0;
    error_.clear();
    if (original_.empty() || options_.directory.isEmpty() || options_.limitBytes <= 0) {
        state_ = ProxyState::Unavailable;
        emit changed();
        return;
    }

    state_ = build ? ProxyState::Building : ProxyState::Checking;
    work_ = std::make_shared<Work>();
    QThreadPool::globalInstance()->start([job = work_, original = original_, expected = selectedStamp_,
                                          options = options_, build] {
        const auto stop = job->stop.get_token();
        try {
            if (!stop.stop_requested()) {
                cache::CacheStore cache(options);
                const auto before = media::checkSourceFile(original, expected);
                std::optional<cache::ProxyResult> result;
                if (before.stamp && build) {
                    result = cache::ProxyJob::run(cache, original, stop, [&](qint64 completed, qint64 total) {
                        job->completed.store(completed);
                        job->total.store(total);
                    });
                } else if (before.stamp) {
                    result = cache::ProxyJob::find(cache, original, stop);
                } else if (build) {
                    throw std::runtime_error(before.error.toUtf8().toStdString());
                }
                if (result && !stop.stop_requested()) {
                    auto source = std::make_shared<ProxySource>();
                    source->original = original;
                    source->path = std::move(result->path);
                    source->map = std::move(result->map);
                    source->originalStamp = before.stamp;
                    source->endUs = timestamp(source->map.sourceEndUs);
                    source->proxyStamp = media::checkSourceFile(source->path).stamp;
                    result->lease.reset();
                    const auto after = media::checkSourceFile(original, source->originalStamp);
                    if (source->proxyStamp && after.stamp) {
                        auto index = std::make_shared<media::detail::SeekIndex>();
                        for (const auto& frame : source->map.frames) {
                            if (stop.stop_requested()) {
                                break;
                            }
                            index->appendTiming({.streamIndex = source->map.sourceStreamIndex,
                                .timeBase = {source->map.sourceTimeBaseNum, source->map.sourceTimeBaseDen},
                                .pts = timestamp(frame.sourcePts),
                                .presentationPts = timestamp(frame.presentationPts),
                                .presentationUs = timestamp(frame.sourceTimeUs)});
                        }
                        if (source->endUs && timestamp(source->map.sourceEndPts)) {
                            index->end = media::FrameBoundary{source->map.sourceEndPts,
                                {source->map.sourceTimeBaseNum, source->map.sourceTimeBaseDen},
                                *source->endUs, {}};
                        }
                        index->complete = true;
                        source->index = std::move(index);
                        job->result = std::move(source);
                    }
                }
            }
        } catch (const std::exception& error) {
            if (!stop.stop_requested() && build) {
                job->error = SourceResolver::tr("Nie udało się utworzyć kopii roboczej. %1")
                    .arg(QString::fromUtf8(error.what()));
            }
        }
        job->done.store(true, std::memory_order_release);
    });
    timer_ = startTimer(80);
    emit changed();
}

void SourceResolver::timerEvent(QTimerEvent* event)
{
    if (event->timerId() == timer_) {
        poll();
    } else {
        QObject::timerEvent(event);
    }
}

void SourceResolver::poll()
{
    const bool finished = work_->done.load(std::memory_order_acquire);
    const auto completed = work_->completed.load();
    const auto total = work_->total.load();
    const bool changedProgress = completed != completed_ || total != total_;
    completed_ = completed;
    total_ = total;
    if (finished) {
        killTimer(std::exchange(timer_, 0));
        proxy_ = std::move(work_->result);
        error_ = std::move(work_->error);
        work_.reset();
        state_ = proxy_ ? ProxyState::Ready : error_.isEmpty() ? ProxyState::Missing : ProxyState::Failed;
        emit changed();
    } else if (changedProgress) {
        emit changed();
    }
}

} // namespace montaz::preview
