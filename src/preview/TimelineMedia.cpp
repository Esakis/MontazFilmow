#include "preview/TimelineMedia.h"

#include "app/EditorController.h"
#include "preview/Thumbnails.h"

#include <QHash>
#include <QPainter>
#include <QSettings>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <utility>

namespace montaz::preview {
namespace {

constexpr int maxRequests = 96;
constexpr qint64 maxCacheBytes = 4 * 1024 * 1024;
constexpr double minimumClipPixels = 8;
constexpr double thumbnailPixels = 56;
constexpr double microsecondsPerSecond = 1'000'000;
static_assert(maxRequests * thumbnailWidth * thumbnailHeight * 4 <= maxCacheBytes);
static_assert(maxRequests * maxPeakBins * sizeof(AudioPeak) <= maxCacheBytes);

struct Viewport {
    double startUs = 0;
    double width = 0;
    double pixelsPerSecond = 0;
    bool operator==(const Viewport&) const = default;
};

struct MediaJob {
    std::shared_ptr<const TimelineMediaClip> clip;
    Viewport view;
    double tileLeft;
    double left;
    double right;
    std::size_t bins;
};

struct MediaResult {
    QString clipId;
    double left;
    double right;
    QImage thumbnail;
    std::vector<AudioPeak> peaks;
    bool cacheHit = false;

    [[nodiscard]] qint64 bytes() const
    {
        return thumbnail.sizeInBytes() + static_cast<qint64>(peaks.capacity() * sizeof(AudioPeak));
    }
};

double relativeUs(core::PreciseTimeUs time, double origin)
{
    const auto originWhole = static_cast<core::TimeUs>(origin);
    return static_cast<double>(time.wholeUs - originWhole)
        + static_cast<double>(time.fraction.numerator()) / time.fraction.denominator()
        - (origin - originWhole);
}

core::PreciseTimeUs addDisplayOffset(core::TimeUs origin, double offset)
{
    constexpr int fractionDenominator = 1'000'000;
    if (!(offset >= 0 && offset < 0x1p63)) {
        throw std::out_of_range("Pozycja podglądu przekracza zakres czasu osi.");
    }
    const auto whole = static_cast<core::TimeUs>(std::floor(offset));
    const auto fraction = std::llround((offset - whole) * fractionDenominator);
    return core::addSignedPreciseTime({origin, {}}, {whole + fraction / fractionDenominator,
        core::Submicrosecond(fraction % fractionDenominator, fractionDenominator)});
}

MediaResult decode(const MediaJob& job, std::stop_token stop, cache::CacheStore* store)
{
    MediaResult result{job.clip->id, job.left - job.tileLeft, job.right - job.tileLeft, {}, {}};
    const auto& range = job.clip->range;
    const auto& clip = range.clip;
    const double usPerPixel = microsecondsPerSecond / job.view.pixelsPerSecond;
    const auto viewWhole = static_cast<core::TimeUs>(job.view.startUs);
    const double viewFraction = job.view.startUs - viewWhole;
    if (job.bins != 0) {
        std::vector<std::int64_t> boundaries;
        boundaries.reserve(job.bins + 1);
        for (std::size_t i = 0; i <= job.bins; ++i) {
            const auto x = std::lerp(job.left, job.right, static_cast<double>(i) / job.bins);
            const auto time = addDisplayOffset(viewWhole, viewFraction + x * usPerPixel);
            boundaries.push_back(peakSampleBoundary(range, time));
        }
        if (clip.reversed) {
            std::ranges::reverse(boundaries);
        }
        result.peaks = readPeaks(range, boundaries, stop, store, &result.cacheHit).bins;
        if (clip.reversed) {
            std::ranges::reverse(result.peaks);
        }
        return result;
    }

    if (const auto& freeze = clip.freezeFrame) {
        const core::PlannedClip plan{
            .clipId = clip.id,
            .sourceId = clip.sourceId,
            .track = clip.track,
            .sourcePath = range.sourcePath,
            .availability = range.availability,
            .stream = *job.clip->videoStream,
            .sourceUs = freeze->source.frame.timeUs,
            .startUs = clip.startUs,
            .endUs = range.end.wholeUs,
            .rate = core::Rate(1, 1),
            .fileStamp = range.fileStamp,
            .frozenFrame = freeze->source,
        };
        result.thumbnail = readThumbnail(plan, stop).image;
        return result;
    }

    const auto& timing = *job.clip->videoTiming;
    const auto targetX = std::midpoint(job.left, job.right);
    const auto elapsed = std::max(0.0, targetX * usPerPixel
        - relativeUs({clip.startUs, clip.startFraction}, job.view.startUs));
    const auto origin = clip.reversed ? timing.sourceOut : timing.sourceIn;
    const auto fraction = static_cast<double>(origin.fraction.numerator()) / origin.fraction.denominator();
    const auto offset = elapsed * clip.rateNum / clip.rateDen;
    const auto position = clip.reversed ? fraction - offset : fraction + offset;
    auto sourceTime = position < 0
        ? core::subtractPreciseTime({origin.wholeUs, {}}, addDisplayOffset(0, -position))
        : addDisplayOffset(origin.wholeUs, position);
    if (clip.reversed) {
        sourceTime = std::clamp(sourceTime, timing.sourceIn, timing.sourceOut);
    }
    const core::PlannedClip plan{
        .clipId = clip.id,
        .sourceId = clip.sourceId,
        .track = clip.track,
        .sourcePath = range.sourcePath,
        .availability = range.availability,
        .stream = *job.clip->videoStream,
        .sourceUs = sourceTime.wholeUs,
        .startUs = clip.startUs,
        .endUs = range.end.wholeUs,
        .inUs = clip.inUs,
        .outUs = clip.outUs,
        .rate = core::Rate(clip.rateNum, clip.rateDen),
        .frameRange = clip.frameRange,
        .startFraction = clip.startFraction,
        .fileStamp = range.fileStamp,
        .exactSourceTime = sourceTime,
        .isStill = job.clip->isStill,
        .beforeSourceBoundary = clip.reversed,
    };
    result.thumbnail = readThumbnail(plan, stop, store, &result.cacheHit).image;
    return result;
}

} // namespace

struct TimelineMedia::State {
    explicit State(app::EditorController& owner) : editor(owner) {}

    app::EditorController& editor;
    Viewport view;
    QTimer debounce;
    quint64 requestCount = 0;
    qint64 cacheBytes = 0;
    QHash<QString, std::vector<MediaResult>> cache;

    cache::CacheStore::Options diskOptions;
    bool persistDiskLimit = false;
    bool diskWriteDisabled = false;
    quint64 thumbnailHits = 0;
    quint64 peakHits = 0;

    struct DiskConfiguration {
        std::optional<cache::CacheStore::Options> replacement;
        qint64 limitBytes = 0;
        bool saveLimit = false;
    };

    std::mutex mutex;
    std::optional<DiskConfiguration> diskConfiguration;
    bool workerWriteDisabled = false;
    std::condition_variable changed;
    std::deque<MediaJob> pending;
    std::vector<MediaResult> completed;
    std::stop_source generation;
    bool collecting = false;
    bool running = false;
    bool stopped = false;
    std::jthread worker;
};

TimelineMedia::TimelineMedia(app::EditorController& editor)
    : QObject(&editor), state_(std::make_unique<State>(editor))
{
    setObjectName(QStringLiteral("timelineMedia"));
    state_->debounce.setSingleShot(true);
    state_->debounce.setInterval(45);
    connect(&state_->debounce, &QTimer::timeout, this, &TimelineMedia::submit);
    state_->worker = std::jthread([this] {
        auto& state = *state_;
        std::unique_ptr<cache::CacheStore> diskCache;
        std::unique_lock lock(state.mutex);
        const auto scheduleCollection = [&] {
            if (!state.collecting && !state.stopped) {
                state.collecting = true;
                QMetaObject::invokeMethod(this, &TimelineMedia::collect, Qt::QueuedConnection);
            }
        };
        for (;;) {
            state.changed.wait(lock, [&] { return state.stopped || state.diskConfiguration || !state.pending.empty(); });
            if (state.stopped && !state.diskConfiguration) {
                return;
            }
            if (state.diskConfiguration) {
                auto configuration = std::move(*state.diskConfiguration);
                state.diskConfiguration.reset();
                lock.unlock();
                if (configuration.replacement) {
                    diskCache.reset();
                    if (!configuration.replacement->directory.isEmpty()) {
                        diskCache = std::make_unique<cache::CacheStore>(std::move(*configuration.replacement));
                    }
                }
                if (diskCache) {
                    diskCache->setLimitBytes(configuration.limitBytes);
                }
                if (configuration.saveLimit) {
                    QSettings settings(QSettings::NativeFormat, QSettings::UserScope,
                                       QStringLiteral("Montaż Filmów"), QStringLiteral("Edytor"));
                    settings.setValue(QStringLiteral("cache/limitBytes"), configuration.limitBytes);
                    settings.sync();
                }
                lock.lock();
                state.workerWriteDisabled = diskCache && diskCache->writeDisabled();
                scheduleCollection();
                continue;
            }
            auto job = std::move(state.pending.front());
            state.pending.pop_front();
            auto token = state.generation.get_token();
            state.running = true;
            lock.unlock();
            MediaResult result;
            try {
                result = decode(job, token, diskCache.get());
            } catch (const std::exception&) {
                // Błąd jednego podglądu nie zatrzymuje dekodowania pozostałych klipów.
            }
            lock.lock();
            state.running = false;
            state.workerWriteDisabled = diskCache && diskCache->writeDisabled();
            if (!token.stop_requested() && result.bytes() > 0) {
                state.completed.push_back(std::move(result));
            }
            scheduleCollection();
        }
    });
}

TimelineMedia::~TimelineMedia()
{
    stop();
    state_->worker.join();
}

void TimelineMedia::setViewport(double startUs, double width, double pixelsPerSecond)
{
    const auto endUs = startUs + width * microsecondsPerSecond / pixelsPerSecond;
    const Viewport view = startUs >= 0 && width > 0 && pixelsPerSecond > 0 && endUs < 0x1p63
        && std::isfinite(pixelsPerSecond) && std::isfinite(endUs)
        ? Viewport{startUs, width, pixelsPerSecond} : Viewport{};
    if (state_->view != view) {
        state_->view = view;
        invalidate();
    }
}

void TimelineMedia::configureDiskCache(cache::CacheStore::Options options, bool persistLimit)
{
    auto& state = *state_;
    options.limitBytes = std::clamp<qint64>(options.limitBytes, 0, 1000'000'000'000LL);
    state.diskOptions = std::move(options);
    state.persistDiskLimit = persistLimit;
    {
        std::lock_guard lock(state.mutex);
        state.diskConfiguration = State::DiskConfiguration{state.diskOptions, state.diskOptions.limitBytes, false};
    }
    state.changed.notify_one();
    invalidate();
    emit diskCacheChanged();
}

cache::CacheStore::Options TimelineMedia::diskCacheOptions() const { return state_->diskOptions; }

bool TimelineMedia::diskCacheEnabled() const { return !state_->diskOptions.directory.isEmpty(); }
qint64 TimelineMedia::diskCacheLimitBytes() const { return state_->diskOptions.limitBytes; }
quint64 TimelineMedia::thumbnailCacheHits() const { return state_->thumbnailHits; }
quint64 TimelineMedia::peakCacheHits() const { return state_->peakHits; }
bool TimelineMedia::diskCacheWriteDisabled() const { return state_->diskWriteDisabled; }

void TimelineMedia::setDiskCacheLimitBytes(qint64 bytes)
{
    auto& state = *state_;
    if (!diskCacheEnabled() || bytes < 0 || bytes > 1000'000'000'000LL
        || bytes == state.diskOptions.limitBytes) {
        return;
    }
    state.diskOptions.limitBytes = bytes;
    queueDiskCacheConfiguration();
    emit diskCacheChanged();
}

void TimelineMedia::queueDiskCacheConfiguration()
{
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (!state.diskConfiguration) {
            state.diskConfiguration.emplace();
        }
        state.diskConfiguration->limitBytes = state.diskOptions.limitBytes;
        state.diskConfiguration->saveLimit = state.persistDiskLimit;
    }
    state.changed.notify_one();
}

void TimelineMedia::invalidate()
{
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        state.generation.request_stop();
        state.generation = {};
        state.pending.clear();
        state.completed.clear();
    }
    state.cache.clear();
    state.cacheBytes = 0;
    if (!state.stopped && state.view.width > 0) {
        state.debounce.start();
    }
    emit contentChanged();
    emit statisticsChanged();
}

void TimelineMedia::stop()
{
    {
        std::lock_guard lock(state_->mutex);
        if (state_->stopped) {
            return;
        }
        state_->stopped = true;
    }
    state_->debounce.stop();
    invalidate();
    state_->changed.notify_one();
}

void TimelineMedia::submit()
{
    auto& state = *state_;
    const auto view = state.view;
    if (state.stopped || view.width <= 0 || state.editor.relinking()) {
        return;
    }
    const auto pxPerUs = view.pixelsPerSecond / microsecondsPerSecond;
    const auto endUs = view.startUs + view.width / pxPerUs;
    auto clips = state.editor.timelineMediaClips(view.startUs, endUs, minimumClipPixels / pxPerUs, maxRequests);
    struct ClipJobs {
        std::shared_ptr<const TimelineMediaClip> clip;
        double left;
        double right;
        int thumbnails;
        std::size_t bins;
        int next = 0;
    };
    std::vector<ClipJobs> jobs;
    jobs.reserve(clips.size());
    for (auto& clip : clips) {
        const auto& item = clip.range.clip;
        const auto left = std::clamp(relativeUs({item.startUs, item.startFraction}, view.startUs) * pxPerUs,
            0.0, view.width);
        const auto right = std::clamp(relativeUs(clip.range.end, view.startUs) * pxPerUs, 0.0, view.width);
        if (right <= left) {
            continue;
        }
        const auto isVideo = clip.videoStream.has_value();
        const auto shared = std::make_shared<const TimelineMediaClip>(std::move(clip));
        const auto thumbnails = isVideo && !item.freezeFrame ? static_cast<int>(std::clamp(
            std::ceil((right - left) / thumbnailPixels), 1.0, static_cast<double>(maxRequests))) : 1;
        const auto bins = isVideo ? 0 : static_cast<std::size_t>(std::clamp(
            std::ceil((right - left) / 2), 1.0, static_cast<double>(maxPeakBins)));
        jobs.push_back({shared, left, right, thumbnails, bins});
    }
    std::ranges::stable_sort(jobs, [](const ClipJobs& left, const ClipJobs& right) {
        return left.right - left.left > right.right - right.left;
    });
    {
        std::lock_guard lock(state.mutex);
        const auto limit = static_cast<std::size_t>(maxRequests - int(state.running));
        // Najpierw po jednym fragmencie na klip, potem pozostałe miniatury.
        for (bool added = true; added && state.pending.size() < limit;) {
            added = false;
            for (auto& clipJobs : jobs) {
                if (clipJobs.next < clipJobs.thumbnails && state.pending.size() < limit) {
                    const auto [clip, left, right, thumbnails, bins, next] = clipJobs;
                    state.pending.push_back({clip, view, left,
                        std::lerp(left, right, double(next) / thumbnails),
                        std::lerp(left, right, double(next + 1) / thumbnails), bins});
                    ++clipJobs.next;
                    added = true;
                }
            }
        }
        state.requestCount += state.pending.size();
    }
    state.changed.notify_one();
    emit statisticsChanged();
}

void TimelineMedia::collect()
{
    std::vector<MediaResult> results;
    {
        std::lock_guard lock(state_->mutex);
        state_->collecting = false;
        results.swap(state_->completed);
        state_->diskWriteDisabled = state_->workerWriteDisabled;
    }
    bool updated = false;
    for (auto& result : results) {
        if (result.cacheHit) {
            if (result.thumbnail.isNull()) {
                ++state_->peakHits;
            } else {
                ++state_->thumbnailHits;
            }
        }
        const auto bytes = result.bytes();
        if (bytes <= maxCacheBytes - state_->cacheBytes) {
            state_->cacheBytes += bytes;
            state_->cache[result.clipId].push_back(std::move(result));
            updated = true;
        }
    }
    if (updated) {
        emit contentChanged();
    }
    emit statisticsChanged();
}

quint64 TimelineMedia::requestCount() const { return state_->requestCount; }

int TimelineMedia::pendingRequestCount() const
{
    std::lock_guard lock(state_->mutex);
    return static_cast<int>(state_->pending.size()) + int(state_->running);
}

int TimelineMedia::requestLimit() const { return maxRequests; }
qint64 TimelineMedia::cacheBytes() const { return state_->cacheBytes; }
qint64 TimelineMedia::cacheLimitBytes() const { return maxCacheBytes; }

void TimelineMedia::paintClip(QPainter& painter, const QString& clipId, double startUs, double width,
                              double pixelsPerSecond, const QRectF& rect) const
{
    if (state_->view != Viewport{startUs, width, pixelsPerSecond}) {
        return;
    }
    const auto found = state_->cache.constFind(clipId);
    if (found == state_->cache.cend()) {
        return;
    }
    painter.setClipRect(rect.adjusted(1, 1, -1, -1));
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (const auto& result : *found) {
        const auto width = result.right - result.left;
        if (!result.thumbnail.isNull()) {
            const QRectF area(result.left, 1, width, rect.height() - 2);
            painter.save();
            painter.setClipRect(area, Qt::IntersectClip);
            painter.setOpacity(0.82);
            const double scale = std::max(area.width() / result.thumbnail.width(),
                area.height() / result.thumbnail.height());
            const QSizeF size = QSizeF(result.thumbnail.size()) * scale;
            const QRectF imageRect(area.center() - QPointF(size.width() / 2, size.height() / 2), size);
            painter.drawImage(imageRect, result.thumbnail);
            painter.restore();
        } else {
            painter.setPen(QColor(QStringLiteral("#c1adeb")));
            const auto top = 17.0;
            const auto halfHeight = std::max(1.0, (rect.height() - top - 2) / 2);
            const auto center = top + halfHeight;
            const auto step = width / result.peaks.size();
            for (std::size_t i = 0; i < result.peaks.size(); ++i) {
                const auto& peak = result.peaks[i];
                const auto x = result.left + (i + 0.5) * step;
                const auto y = center - std::clamp(peak.maximum, -1.0f, 1.0f) * halfHeight;
                const auto bottom = center - std::clamp(peak.minimum, -1.0f, 1.0f) * halfHeight;
                painter.drawLine(QPointF(x, y), QPointF(x, std::max(y + 1, bottom)));
            }
        }
    }
}

TimelineMediaItem::TimelineMediaItem(QQuickItem* parent) : QQuickPaintedItem(parent)
{
    connect(this, &TimelineMediaItem::geometryKeyChanged, this, [this] { update(); });
}

TimelineMedia* TimelineMediaItem::media() const { return media_; }

void TimelineMediaItem::setMedia(TimelineMedia* media)
{
    if (media_ == media) {
        return;
    }
    if (media_) {
        disconnect(media_, nullptr, this, nullptr);
    }
    media_ = media;
    if (media_) {
        connect(media_, &TimelineMedia::contentChanged, this, [this] { update(); });
    }
    emit mediaChanged();
    update();
}

void TimelineMediaItem::paint(QPainter* painter)
{
    if (media_) {
        media_->paintClip(*painter, clipId_, viewStartUs_, viewportWidth_, pixelsPerSecond_, boundingRect());
    }
}

} // namespace montaz::preview
