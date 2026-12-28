#include "EditorController.h"

#include "core/Append.h"
#include "core/AudioEdits.h"
#include "core/ChangeRate.h"
#include "core/ClipEdit.h"
#include "core/Cue.h"
#include "core/CueAnchor.h"
#include "core/FreezeFrame.h"
#include "core/Link.h"
#include "core/Move.h"
#include "core/Remove.h"
#include "core/Split.h"
#include "core/Time.h"
#include "core/TransformAnimation.h"
#include "core/Trim.h"
#include "audio/AudioReader.h"
#include "audio/SilenceAnalysis.h"
#include "audio/Transcription.h"
#include "media/Probe.h"
#include "media/SourceFile.h"
#include "media/StabilizationAnalysis.h"
#include "media/VerticalReframe.h"
#include "preview/FrameWorker.h"
#include "preview/PreviewItem.h"
#include "render/TrackingTransform.h"
#include "storage/CubeLut.h"
#include "storage/ProjectJson.h"
#include "storage/Srt.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QMetaType>
#include <QPersistentModelIndex>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <deque>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <utility>

namespace montaz::app {
namespace {

constexpr int maxPendingImports = 256;

qreal displayTime(core::PreciseTimeUs time, qreal offsetUs = 0)
{
    return (static_cast<qreal>(time.wholeUs) + offsetUs)
        + static_cast<qreal>(time.fraction.numerator()) / time.fraction.denominator();
}

core::PreciseTimeUs clipStart(const core::Clip& clip)
{
    return {clip.startUs, clip.startFraction};
}

ClipModel::Track modelAudioTrack(core::TrackKind track)
{
    switch (track) {
    case core::TrackKind::Original: return ClipModel::Original;
    case core::TrackKind::Music: return ClipModel::Music;
    case core::TrackKind::Voice: return ClipModel::Voice;
    default: return ClipModel::Video;
    }
}

const core::Clip* editableClip(const core::Project& project, std::string_view id, bool includeLayers = false)
{
    const auto* audio = core::independentAudioClip(project, id);
    return audio ? audio : core::trimVideoClip(project, id, includeLayers);
}

const core::Clip* clipAudio(const core::Project& project, const QString& clipId)
{
    const auto id = clipId.toStdString();
    auto clip = std::ranges::find_if(project.clips, [&id](const core::Clip& candidate) {
        return core::detail::sameId(candidate.id, id);
    });
    if (clip == project.clips.end()) {
        return nullptr;
    }
    if (clip->track == core::TrackKind::Video && clip->linkId) {
        const auto link = *clip->linkId;
        clip = std::ranges::find_if(project.clips, [&link](const core::Clip& candidate) {
            return candidate.track == core::TrackKind::Original && candidate.linkId
                && core::detail::sameId(link, *candidate.linkId);
        });
    }
    return clip != project.clips.end() && core::streamKindForTrack(clip->track) == core::StreamKind::Audio
        ? &*clip : nullptr;
}

std::optional<core::TrackKind> audioTrack(int track)
{
    switch (track) {
    case ClipModel::Music: return core::TrackKind::Music;
    case ClipModel::Voice: return core::TrackKind::Voice;
    default: return {};
    }
}

std::optional<core::TrackKind> mixerTrack(int track)
{
    return track == ClipModel::Original ? std::optional{core::TrackKind::Original} : audioTrack(track);
}

constexpr qint64 microsecondsPerSecond = 1'000'000;

QString formatSeconds(qint64 timeUs)
{
    auto text = QString::number(timeUs / microsecondsPerSecond);
    const auto remainder = timeUs % microsecondsPerSecond;
    if (remainder != 0) {
        auto fraction = QString::number(remainder).rightJustified(6, u'0');
        while (fraction.endsWith(u'0')) {
            fraction.chop(1);
        }
        text += u',';
        text += fraction;
    }
    return text;
}

std::optional<qint64> parseDecimalMillionths(const QString& value)
{
    static const QRegularExpression decimal(QStringLiteral(R"(\A([0-9]+)(?:[,.]([0-9]{0,6}))?\z)"));
    const auto match = decimal.match(value.trimmed());
    if (!match.hasMatch()) {
        return {};
    }
    bool ok = false;
    const auto whole = match.capturedView(1).toLongLong(&ok);
    const auto fraction = match.captured(2).leftJustified(6, u'0').toLongLong();
    if (!ok || whole > (std::numeric_limits<qint64>::max() - fraction) / microsecondsPerSecond) {
        return {};
    }
    return whole * microsecondsPerSecond + fraction;
}

QVariantMap cueProperties(const core::Cue& cue, const std::optional<core::CueRange>& range)
{
    const auto start = range ? range->start.wholeUs : 0;
    const auto end = range ? core::detail::cueEndUs(range->end) : 0;
    return {{QStringLiteral("cueId"), QString::fromStdString(cue.id)},
            {QStringLiteral("startUs"), static_cast<qint64>(start)},
            {QStringLiteral("endUs"), static_cast<qint64>(end)},
            {QStringLiteral("text"), QString::fromStdString(cue.text)},
            {QStringLiteral("startSeconds"), range ? formatSeconds(start) : QString{}},
            {QStringLiteral("endSeconds"), range ? formatSeconds(end) : QString{}},
            {QStringLiteral("anchorClipId"), cue.anchor ? QString::fromStdString(cue.anchor->clipId) : QString{}},
            {QStringLiteral("visible"), range.has_value()}};
}

QVariantMap snapProperties(const TimelineScale::SnapTarget& target)
{
    using Kind = TimelineScale::SnapKind;
    const auto kind = target.kind == Kind::Cursor ? QStringLiteral("cursor")
        : target.kind == Kind::ClipStart ? QStringLiteral("clipStart") : QStringLiteral("clipEnd");
    return {{QStringLiteral("snapUs"), displayTime(target.time)},
            {QStringLiteral("snapKind"), kind},
            {QStringLiteral("snapClipId"), target.clipId}};
}

const core::Clip* lastVideoClip(const core::Project& project)
{
    const core::Clip* last = nullptr;
    for (const auto& clip : project.clips) {
        if (clip.track == core::TrackKind::Video && (!last || clipStart(*last) < clipStart(clip))) {
            last = &clip;
        }
    }
    return last;
}

QString localPath(const QUrl& url)
{
    if (!url.isValid() || !url.isLocalFile() || !url.host().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return {};
    }

    const QString path = QDir::fromNativeSeparators(url.toLocalFile());
    // Umowny format wejścia Probe to pełna ścieżka na dysku lokalnym.
    if (path.size() < 4 || path[1] != u':' || path[2] != u'/'
        || !((path[0] >= u'A' && path[0] <= u'Z') || (path[0] >= u'a' && path[0] <= u'z'))
        || path.indexOf(u':', 2) != -1 || path.contains(QChar(u'\0'))) {
        return {};
    }
    return QDir::cleanPath(path);
}

QString pathKey(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}

QString sourceKey(const core::Source& source)
{
    return QString::fromStdString(source.id) + u'|' + pathKey(QString::fromStdWString(source.path.native()));
}

bool unavailable(core::SourceAvailability availability)
{
    return availability == core::SourceAvailability::Missing
        || availability == core::SourceAvailability::Unreadable;
}

auto findSource(const core::Project& project, const QString& sourceId)
{
    const auto key = sourceId.toLower().toStdString();
    return std::ranges::find_if(project.sources, [&key](const core::Source& source) {
        // Identyfikatory tworzone i zachowywane przy imporcie są zapisane małymi literami.
        return source.id == key;
    });
}

// Starszy dokument może mieć zapisany stan niedostępności mimo powrotu pliku.
// Pole z dokumentu zachowujemy, a dostęp do pliku kontroluje stan sesji.
template <typename Operation>
auto editWithSource(const core::Project& project, const core::Source* source, Operation operation)
{
    if (!source || !unavailable(source->availability)) {
        return operation(project);
    }
    const auto index = static_cast<std::size_t>(source - project.sources.data());
    auto editable = project;
    editable.sources[index].availability = core::SourceAvailability::Available;
    auto result = operation(editable);
    if (result.project) {
        result.project->sources[index].availability = source->availability;
    }
    return result;
}

} // namespace

struct EditorController::ImportWork {
    struct Job {
        QPersistentModelIndex index;
        SourceModel::Row row;
        QString key;
    };
    struct SourceDetails {
        QString path;
        QSet<QString> keys;
        QString warning;
    };

    std::deque<Job> queue;
    QSet<QString> pending;
    QHash<QString, QString> imported;
    QHash<QString, SourceDetails> detailsById;
    QHash<QString, QPersistentModelIndex> failed;
    QThread thread;
    QObject* worker = nullptr;
    std::stop_source stop;
    std::stop_source sessionStop;
    bool active = false;
};

struct EditorController::ImportResult {
    std::optional<media::ProbeResult> probe;
    QString canonicalKey;
    QString error;
    std::optional<core::SourceFileStamp> stamp;
};

struct EditorController::RelinkState {
    struct Checked {
        std::size_t sourceIndex;
        QString key;
        storage::RelinkResult result;
        std::optional<core::SourceFileStamp> rejected;
    };

    QThread thread;
    QObject* worker = nullptr;
    QTimer timer;
    std::stop_source stop;
    quint64 generation = 0;
    bool scanning = false;
    bool full = false;
    bool replacing = false;
    QSet<QString> pending;
    QHash<QString, core::SourceFileStamp> baseline;
    QHash<QString, std::pair<core::SourceFileStamp, QString>> rejected;
    QHash<QString, QString> notices;
    QString error;
    std::shared_ptr<const core::Project> snapshot;

    QObject* ensureWorker()
    {
        if (!worker) {
            worker = new QObject;
            worker->moveToThread(&thread);
            QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
            thread.start();
        }
        return worker;
    }

    std::optional<core::SourceFileStamp> expected(const core::Source& source) const
    {
        if (source.fileStamp) {
            return source.fileStamp;
        }
        if (source.stillFileStamp) {
            return source.stillFileStamp;
        }
        const auto known = baseline.constFind(sourceKey(source));
        return known == baseline.cend() ? std::nullopt : std::optional{*known};
    }
};

struct EditorController::RangeState {
    struct Edge {
        qint64 index = -1;
        std::optional<core::SourceFramePoint> point;
        int timeBaseNum = 0;
        int timeBaseDen = 1;
        QImage thumbnail;
        QString error;
        bool attempted = false;
        bool marked = false;
    };

    struct Selection {
        Edge in;
        Edge out;
        std::optional<core::SourceFrameEnd> end;
        qint64 position = -1;
        qint64 count = -1;

        [[nodiscard]] std::optional<core::FrameRange> bounds(int stream) const
        {
            if (!in.point || !out.point || !end
                || in.timeBaseNum != out.timeBaseNum || in.timeBaseDen != out.timeBaseDen) {
                return {};
            }
            return core::FrameRange{stream, in.timeBaseNum, in.timeBaseDen, *in.point, *out.point, *end};
        }
    };

    QHash<QString, Selection> bySource;
    quint64 token = 0;
    std::optional<bool> waitingOut;
};

struct EditorController::TrimState {
    struct Edit {
        preview::TrimRequest::Action action = preview::TrimRequest::Inspect;
        int direction = 0;
        qint64 first = 0;
        qint64 last = 0;
        qint64 dragTimeUs = 0;
    };

    QString clipId;
    TrimSide edge = TrimStart;
    std::shared_ptr<const core::Project> original;
    std::shared_ptr<const core::Project> candidate;
    preview::TrimPreview display;
    std::deque<Edit> queue;
    Edit current;
    qint64 originalFirst = -1;
    qint64 originalLast = -1;
    QString error;
    bool loading = false;
    bool invalidNumbers = false;
    bool commitPending = false;
    bool dragCommit = false;
    bool audio = false;
};

EditorController::EditorController(QObject* parent)
    : QObject(parent), relink_(std::make_unique<RelinkState>()),
      sourceModel_(this), clipModel_(this), timelineMedia_(*this), work_(std::make_unique<ImportWork>()),
      ranges_(std::make_unique<RangeState>()),
      frameWorker_(std::make_unique<preview::FrameWorker>())
{
    setObjectName(QStringLiteral("editorController"));
    connect(this, &EditorController::selectedSourceChanged, this, &EditorController::selectProxySource);
    connect(this, &EditorController::relinkChanged, this, &EditorController::selectProxySource);
    connect(&timelineMedia_, &preview::TimelineMedia::diskCacheChanged, this, [this] {
        const auto options = timelineMedia_.diskCacheOptions();
        sourceResolver_.configure(options);
        playbackAutoResolver_.configure(options);
    });
    const auto refreshProxy = [this] {
        if (playing() && playbackProxy_ != resolvedPlaybackProxy()) {
            refreshPlaybackQuality();
        }
    };
    connect(&sourceResolver_, &preview::SourceResolver::changed, this, refreshProxy);
    connect(&sourceResolver_, &preview::SourceResolver::changed, this, &EditorController::proxyChanged);
    connect(&playbackAutoResolver_, &preview::SourceResolver::changed, this, refreshProxy);
    connect(this, &EditorController::trimChanged, &timelineMedia_, &preview::TimelineMedia::invalidate);
    connect(frameWorker_.get(), &preview::FrameWorker::resultReady, this, [this] {
        if (usesScenePlayback()) {
            previewView_->window()->update();
        } else {
            finishPreview();
        }
    });
    connect(frameWorker_.get(), &preview::FrameWorker::rangeEdgeReady,
            this, &EditorController::finishRangeEdge);
    connect(this, &EditorController::previewStatusChanged, this, &EditorController::canMarkSourceFrameChanged);
    connect(this, &EditorController::previewFrameChanged, this, &EditorController::canMarkSourceFrameChanged);
    connect(this, &EditorController::playingChanged, this, &EditorController::canMarkSourceFrameChanged);
    connect(this, &EditorController::previewModeChanged, this, &EditorController::canMarkSourceFrameChanged);
    connect(this, &EditorController::previewFrameChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::previewStatusChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::playingChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::previewModeChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::selectedClipChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::selectedVideoLayerClipChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::selectedVideoLayerClipChanged, this, &EditorController::selectedVideoClipChanged);
    connect(this, &EditorController::selectedClipChanged, this, &EditorController::selectedVideoClipChanged);
    connect(this, &EditorController::selectedVideoClipChanged, this, [this] {
        if (colorComparisonActive()) {
            setColorComparison(false);
        }
        if (verticalInput_ && (hasClipGroup() || !selectedVideoLayerClipId_.isEmpty()
            || selectedClipId_ != verticalInput_->selection)) {
            clearVertical(tr("Zaznaczenie ujęcia zmieniło się. Ponów analizę."));
        }
    });
    connect(this, &EditorController::selectedVideoLayerClipChanged, this, &EditorController::selectedVideoTransformChanged);
    connect(this, &EditorController::selectedVideoLayerClipChanged, this, &EditorController::canTrimSelectedClipChanged);
    connect(this, &EditorController::selectedClipChanged, this, &EditorController::canTrimSelectedClipChanged);
    connect(this, &EditorController::selectedClipChanged, this, &EditorController::selectedVideoTransformChanged);
    connect(this, &EditorController::projectChanged, this, &EditorController::selectedVideoTransformChanged);
    connect(this, &EditorController::trimChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::cursorTimeChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::moveChanged, this, &EditorController::canSplitSelectedClipChanged);
    connect(this, &EditorController::selectedCueChanged, this, &EditorController::canSplitSelectedCueChanged);
    connect(this, &EditorController::cursorTimeChanged, this, &EditorController::canSplitSelectedCueChanged);
    connect(this, &EditorController::trimChanged, this, &EditorController::canSplitSelectedCueChanged);
    connect(this, &EditorController::moveChanged, this, &EditorController::canSplitSelectedCueChanged);
    connect(this, &EditorController::selectedClipChanged, this, &EditorController::removeAvailabilityChanged);
    connect(this, &EditorController::trimChanged, this, &EditorController::removeAvailabilityChanged);
    connect(this, &EditorController::moveChanged, this, &EditorController::removeAvailabilityChanged);
    connect(this, &EditorController::relinkChanged, this, &EditorController::removeAvailabilityChanged);
    connect(this, &EditorController::previewRequestChanged, this, [this] { setSplitError({}); });
    connect(this, &EditorController::cursorTimeChanged, this, [this] { setClipClipboardError({}); });
    connect(this, &EditorController::selectedClipChanged, this, [this] { setClipClipboardError({}); });
    connect(frameWorker_.get(), &preview::FrameWorker::sourceIndexReady, this, [this] {
        const auto info = frameWorker_->takeSourceIndexInfo();
        if (info && previewMode_ == Source && info->revision == documentRevision_
            && info->generation == requestGeneration_) {
            setSourceFrameCount(info->count);
        }
    });
    playbackTimer_.setTimerType(Qt::PreciseTimer);
    playbackTimer_.setInterval(8);
    connect(&playbackTimer_, &QTimer::timeout, this, [this] {
        advancePlayback(preview::PlaybackClock::Clock::now());
    });
    relink_->timer.setInterval(750);
    connect(&relink_->timer, &QTimer::timeout, this, &EditorController::startSourceChecks);
}

EditorController::~EditorController()
{
    stopVerticalWorker();
    stopTrackingWorker();
    stopSceneWorker();
    stopSilenceWorker();
    stopTranscriptionWorker();
    if (stabilizationWorker_.joinable()) {
        stabilizationWorker_.request_stop();
        stabilizationWorker_.join();
    }
    if (srtWorker_.joinable()) {
        srtWorker_.request_stop();
        srtWorker_.join();
    }
    timelineMedia_.stop();
    stopSourceChecks();
    playbackTimer_.stop();
    audioOutput_.shutdown();
    work_->stop.request_stop();
    work_->sessionStop.request_stop();
    work_->thread.quit();
    frameWorker_->shutdown();
    work_->thread.wait();
}

bool EditorController::checkingSources() const noexcept
{
    return relink_->full || !relink_->pending.isEmpty();
}

bool EditorController::relinking() const noexcept
{
    return relink_->replacing;
}

QString EditorController::relinkError() const
{
    return relink_->error;
}

QHash<QString, storage::SourceFileStamp> EditorController::sourceFileStamps() const
{
    QHash<QString, storage::SourceFileStamp> result;
    for (const auto& source : project_.sources) {
        if (const auto stamp = relink_->expected(source)) {
            result.insert(QString::fromStdString(source.id), *stamp);
        }
    }
    return result;
}

bool EditorController::sourceUsable(const core::Source& source) const
{
    return !unavailable(availabilityOf(source))
        && !relink_->pending.contains(QString::fromStdString(source.id));
}

void EditorController::invalidateSourceChecks()
{
    ++relink_->generation;
    relink_->stop.request_stop();
    relink_->stop = {};
    relink_->replacing = false;
}

void EditorController::stopSourceChecks()
{
    relink_->timer.stop();
    invalidateSourceChecks();
    relink_->thread.quit();
    relink_->thread.wait();
}

void EditorController::scheduleSourceChecks(bool full)
{
    relink_->full |= full;
    if (full) {
        for (const auto& source : project_.sources) {
            relink_->pending.insert(QString::fromStdString(source.id));
        }
    }
    if (project_.sources.empty()) {
        relink_->timer.stop();
        relink_->full = false;
    } else {
        if (!relink_->timer.isActive()) {
            relink_->timer.start();
        }
        startSourceChecks();
    }
    emit relinkChanged();
}

void EditorController::startSourceChecks()
{
    if (project_.sources.empty() || relink_->scanning || relink_->replacing || importing()
        || work_->stop.stop_requested()) {
        return;
    }
    if (!relink_->snapshot) {
        relink_->snapshot = std::make_shared<const core::Project>(project_);
    }
    relink_->scanning = true;
    const auto generation = relink_->generation;
    const auto stop = relink_->stop.get_token();
    QMetaObject::invokeMethod(relink_->ensureWorker(),
        [this, snapshot = relink_->snapshot, baseline = relink_->baseline, rejected = relink_->rejected,
         full = relink_->full, generation, stop] {
        std::vector<RelinkState::Checked> checked;
        checked.reserve(snapshot->sources.size());
        for (std::size_t i = 0; i < snapshot->sources.size(); ++i) {
            if (stop.stop_requested()) {
                break;
            }
            const auto& source = snapshot->sources[i];
            const auto key = sourceKey(source);
            auto expected = source.fileStamp ? source.fileStamp : source.stillFileStamp;
            if (!expected && baseline.contains(key)) {
                expected = baseline.value(key);
            }
            auto state = storage::Relink::checkFile(source.path, expected);
            std::optional<core::SourceFileStamp> bad;
            const auto prior = rejected.constFind(key);
            if (!full && state.stamp && prior != rejected.cend() && prior->first == *state.stamp) {
                state = {core::SourceAvailability::Unreadable, {}, {}, prior->second};
            } else if (state.stamp && (full || !expected)) {
                const auto tested = *state.stamp;
                state = storage::Relink::inspect(*snapshot, source.id, source.path, stop,
                                               storage::Relink::Mode::Existing);
                if (state.stamp && *state.stamp != tested) {
                    state = {core::SourceAvailability::Unreadable, {}, {},
                        tr("Plik zmienił się podczas sprawdzania. Wskaż działającą kopię.")};
                }
                if (!state) {
                    bad = tested;
                }
            }
            checked.push_back({i, key, std::move(state), bad});
        }
        QMetaObject::invokeMethod(this, [this, generation, checked = std::move(checked)] {
            relink_->scanning = false;
            if (generation != relink_->generation) {
                startSourceChecks();
                return;
            }
            auto changed = std::move(relink_->pending);
            relink_->full = false;
            relink_->pending.clear();
            for (const auto& item : checked) {
                const auto& source = project_.sources[item.sourceIndex];
                const auto id = QString::fromStdString(source.id);
                const auto& result = item.result;
                if (availabilityOf(source) != result.availability
                    || relink_->notices.value(id) != result.error
                    || (result.stamp && relink_->expected(source) != result.stamp)) {
                    changed.insert(id);
                }
                loadedAvailability_.insert(id, result.availability);
                relink_->notices.insert(id, result.error);
                if (result.stamp && !relink_->expected(source)) {
                    relink_->baseline.insert(item.key, *result.stamp);
                }
                if (item.rejected) {
                    relink_->rejected.insert(item.key, {*item.rejected, result.error});
                } else if (result.stamp) {
                    relink_->rejected.remove(item.key);
                }
            }
            if (!changed.isEmpty()) {
                refreshSourceAvailability(changed);
                emit relinkChanged();
            }
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void EditorController::refreshSourceAvailability(const QSet<QString>& changed)
{
    if (transcriptionInput_ && changed.contains(transcriptionInput_->sourceId)
        && !transcriptionSourceMatches()) {
        clearTranscription(tr("Źródło dźwięku zmieniło się lub jest niedostępne. Ponów rozpoznawanie."));
    }
    if (silenceInput_ && changed.contains(silenceInput_->sourceId) && !silenceSourceMatches()) {
        clearSilence(tr("Źródło dźwięku zmieniło się lub jest niedostępne. Ponów analizę."));
    }
    for (const auto& id : changed) {
        ranges_->bySource.remove(id);
    }
    syncSources({});
    const bool activeSource = changed.contains(previewSourceId_);
    if (moveDraft_ && moveDraft_->fromLibrary && changed.contains(QString::fromStdString(moveDraft_->id))) {
        cancelMove();
    }
    const bool onTimeline = std::ranges::any_of(project_.clipLanes(), [&changed](auto lane) {
        return std::ranges::any_of(lane, [&changed](const auto& clip) {
            return changed.contains(QString::fromStdString(clip.sourceId).toLower());
        });
    });
    if (activeSource || onTimeline) {
        timelineMedia_.invalidate();
        cancelMove();
        if (trim_) {
            cancelTrim();
        }
        updatePreviewProject({}, activeSource, true, false);
        emit selectedClipChanged();
    }
    emit selectedSourceChanged();
    emit previewAvailabilityChanged();
}

bool EditorController::canRelinkSource(const QString& sourceId) const
{
    const auto source = findSource(project_, sourceId);
    return source != project_.sources.end() && !relinking() && !importing() && !trimActive()
        && !moveActive() && !work_->stop.stop_requested();
}

bool EditorController::relinkSource(const QString& sourceId, const QUrl& url)
{
    if (!canRelinkSource(sourceId)) {
        return false;
    }
    const auto path = storage::Relink::localPath(url);
    if (!path) {
        relink_->error = tr("Wskaż zwykły plik nagrania na lokalnym dysku.");
        emit relinkChanged();
        return false;
    }
    const auto id = findSource(project_, sourceId)->id;
    invalidateSourceChecks();
    relink_->replacing = true;
    timelineMedia_.invalidate();
    relink_->error.clear();
    const auto stop = relink_->stop.get_token();
    const auto generation = relink_->generation;
    QMetaObject::invokeMethod(relink_->ensureWorker(),
        [this, snapshot = project_, path = *path, id, generation, stop] {
        auto result = storage::Relink::inspect(snapshot, id, path, stop);
        if (stop.stop_requested()) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, id, generation, result = std::move(result)] {
            if (generation != relink_->generation) {
                return;
            }
            relink_->replacing = false;
            auto candidate = project_;
            const auto sourceId = QString::fromStdString(id);
            if (storage::Relink::replace(candidate, id, result, &relink_->error)) {
                auto source = std::ranges::find(candidate.sources, id, &core::Source::id);
                source->fileStamp = result.stamp;
                relink_->rejected.remove(sourceKey(*source));
                if (candidate == project_) {
                    loadedAvailability_.insert(sourceId, core::SourceAvailability::Available);
                    relink_->notices.remove(sourceId);
                    relink_->pending.remove(sourceId);
                    refreshSourceAvailability({sourceId});
                } else {
                    (void)apply(std::move(candidate), &relink_->error);
                }
            }
            timelineMedia_.invalidate();
            emit relinkChanged();
            startSourceChecks();
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    emit relinkChanged();
    return true;
}

void EditorController::cancelRelink()
{
    if (relinking()) {
        invalidateSourceChecks();
        timelineMedia_.invalidate();
        emit relinkChanged();
        startSourceChecks();
    }
}

void EditorController::importUrls(const QList<QUrl>& urls)
{
    if (urls.isEmpty() || relinking() || work_->stop.stop_requested()) {
        return;
    }

    if (!importing()) {
        importTotal_ = 0;
        importCompleted_ = 0;
    }

    bool invalid = false;
    bool full = false;
    for (const QUrl& url : urls) {
        const QString path = localPath(url);
        if (path.isEmpty()) {
            invalid = true;
            continue;
        }

        const QString key = pathKey(path);
        if (work_->pending.contains(key) || work_->imported.contains(key)) {
            continue;
        }
        if (importTotal_ - importCompleted_ >= maxPendingImports) {
            full = true;
            continue;
        }

        SourceModel::Row row;
        if (const auto failed = work_->failed.take(key); failed.isValid()) {
            row.sourceId = failed.data(SourceModel::SourceIdRole).toString();
            sourceModel_.remove(failed.row());
        } else {
            row.sourceId = QString::fromStdString(core::newId());
        }
        row.path = path;
        row.name = path.section(u'/', -1);
        work_->pending.insert(key);
        ++importTotal_;
        const int position = sourceModel_.append(row);
        work_->queue.push_back({sourceModel_.index(position), std::move(row), key});
    }

    QStringList notices;
    if (invalid) {
        notices.append(tr("Nie można dodać adresu. Wybierz plik z lokalnego dysku."));
    }
    if (full) {
        notices.append(tr("Kolejka importu jest pełna. Poczekaj i wybierz pozostałe pliki ponownie."));
    }
    importNotice_ = notices.join(u'\n');
    startNextImport();
    emit importProgressChanged();
}

bool EditorController::canImportUrls(const QList<QUrl>& urls) const
{
    return !work_->stop.stop_requested()
        && !relinking() && std::any_of(urls.cbegin(), urls.cend(), [](const QUrl& url) {
            return !localPath(url).isEmpty();
        });
}

bool EditorController::canAppendSelectedSource() const
{
    const auto source = findSource(project_, selectedSourceId_);
    if (work_->stop.stop_requested() || source == project_.sources.end()) {
        return false;
    }
    return sourceUsable(*source)
        && core::defaultStreamIndex(*source, core::TrackKind::Video).has_value();
}

QVariantMap EditorController::selectedClip() const
{
    return clipModel_.clipById(selectedClipId_);
}

QVariantMap EditorController::selectedVideoClip() const
{
    if (hasClipGroup()) {
        return {};
    }
    const auto& id = selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_;
    const auto* clip = core::trimVideoClip(project_, id.toStdString(), true);
    if (!clip) {
        return {};
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    const bool still = source != project_.sources.end() && source->isStill;
    const auto numerator = QString::number(clip->rateNum);
    const auto denominator = QString::number(clip->rateDen);
    const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
    const bool hasOutputFrame = core::frameIndexAtOrAfter(clipStart(*clip), fps)
        < core::frameIndexAtOrAfter(core::clipEndTime(*clip), fps);
    const auto& stabilization = clip->stabilization.curve;
    QString stabilizationWarning;
    if (stabilization && source != project_.sources.end()) {
        const auto stamp = relink_->expected(*source);
        if (stamp && *stamp != stabilization->stamp) {
            stabilizationWarning = clip->freezeFrame
                ? tr("Źródło zamrożenia się zmieniło. Przeanalizuj ujęcie źródłowe i utwórz zamrożenie ponownie.")
                : tr("Źródło się zmieniło. Uruchom ponownie stabilizację ujęcia.");
        } else if (!clip->freezeFrame) {
            const auto stream = std::ranges::find(source->streams, clip->streamIndex, &core::Stream::index);
            if (stream != source->streams.end()) {
                const auto timing = core::trimTimingForRate(*clip, *source, *stream);
                if (timing.sourceIn < stabilization->sourceIn || stabilization->sourceOut < timing.sourceOut) {
                    stabilizationWarning = tr("Ujęcie wykracza poza przeanalizowany zakres. Uruchom ponownie stabilizację.");
                }
            }
        }
    }
    return {{QStringLiteral("clipId"), QString::fromStdString(clip->id)},
            {QStringLiteral("rateNum"), static_cast<qint64>(clip->rateNum)},
            {QStringLiteral("rateDen"), static_cast<qint64>(clip->rateDen)},
            {QStringLiteral("rateText"), clip->rateDen == 1 ? numerator : numerator + u'/' + denominator},
            {QStringLiteral("isStill"), still},
            {QStringLiteral("isFreezeFrame"), clip->freezeFrame.has_value()},
            {QStringLiteral("freezeFrameDurationUs"), clip->freezeFrame
                ? static_cast<qint64>(clip->freezeFrame->duration.wholeUs) : qint64{0}},
            {QStringLiteral("stillDurationText"), still ? formatSeconds(clip->outUs - clip->inUs) : QString{}},
            {QStringLiteral("linked"), clip->linkId.has_value()},
            {QStringLiteral("reversed"), clip->reversed},
            {QStringLiteral("grayscaleIntensity"), clip->effects.effectiveGrayscaleIntensity()},
            {QStringLiteral("contrast"), clip->effects.contrast},
            {QStringLiteral("brightness"), clip->effects.brightness},
            {QStringLiteral("exposureEv"), clip->effects.exposureEv},
            {QStringLiteral("saturation"), clip->effects.saturation},
            {QStringLiteral("temperature"), clip->effects.temperature},
            {QStringLiteral("effectsBypassed"), clip->effects.bypass},
            {QStringLiteral("hasActiveEffects"), clip->effects.hasActiveEffects()},
            {QStringLiteral("hasLut"), bool(clip->effects.lut.data)},
            {QStringLiteral("lutName"), QString::fromStdString(clip->effects.lut.name)},
            {QStringLiteral("lutIntensity"), clip->effects.lut.intensity},
            {QStringLiteral("backgroundMode"), static_cast<int>(clip->backgroundRemoval.mode)},
            {QStringLiteral("backgroundColor"), QString::fromStdString(clip->backgroundRemoval.color)},
            {QStringLiteral("backgroundThreshold"), clip->backgroundRemoval.threshold},
            {QStringLiteral("backgroundSoftness"), clip->backgroundRemoval.softness},
            {QStringLiteral("hasOutputFrame"), hasOutputFrame},
            {QStringLiteral("hasStabilization"), bool(stabilization)},
            {QStringLiteral("stabilizationStrength"), stabilization ? stabilization->strength : 0.75},
            {QStringLiteral("stabilizationWarning"), stabilizationWarning},
            {QStringLiteral("transition"), videoTransition(QString::fromStdString(clip->id))}};
}

bool EditorController::setProjectProfile(int width, int height, int fpsNum, int fpsDen, bool cover)
{
    const auto report = [this](QString error) {
        if (profileError_ != error) {
            profileError_ = std::move(error);
            emit profileErrorChanged();
        }
        return profileError_.isEmpty();
    };
    if (trim_ || trimPlaybackProject_ || moveActive()) {
        return report(tr("Przed zmianą formatu zakończ bieżącą operację na klipie."));
    }

    auto candidate = project_;
    auto& profile = candidate.profile;
    const bool matchFirst = width == 0 && height == 0;
    const bool keepSize = width == -1 && height == -1;
    if (matchFirst) {
        const auto first = std::ranges::find_if(project_.sources, [](const core::Source& source) {
            return !source.isStill && core::defaultStreamIndex(source, core::TrackKind::Video).has_value();
        });
        if (first == project_.sources.end()) {
            return report(tr("Zaimportuj nagranie wideo lub wybierz gotowy format."));
        }
        const auto index = core::defaultStreamIndex(*first, core::TrackKind::Video);
        const auto stream = std::ranges::find(first->streams, *index, &core::Stream::index);
        try {
            core::setFirstVideoProfile(profile, *first, *stream);
        } catch (const std::exception& error) {
            return report(tr("Nie można dopasować formatu. %1").arg(QString::fromUtf8(error.what())));
        }
        // YUV 4:2:0 wymaga parzystej szerokości i wysokości.
        if (profile.width <= 16384 && profile.height <= 16384) {
            profile.width += profile.width % 2;
            profile.height += profile.height % 2;
        }
    } else if (!keepSize) {
        profile.width = width;
        profile.height = height;
    }
    if (!keepSize && (profile.width <= 0 || profile.height <= 0
        || profile.width % 2 || profile.height % 2 || profile.width > 16384 || profile.height > 16384
        || std::int64_t{profile.width} * profile.height > 33554432)) {
        return report(tr("Rozmiar płótna nie nadaje się do eksportu. Wybierz gotowy format."));
    }
    const bool changeFps = fpsNum != 0 || fpsDen != 0;
    if (changeFps) {
        if (fpsNum <= 0 || fpsDen <= 0) {
            return report(tr("Nieprawidłowy klatkaż. Wybierz wartość z listy."));
        }
        const core::Rate fps(fpsNum, fpsDen);
        profile.fpsNum = fps.numerator();
        profile.fpsDen = fps.denominator();
    }
    if (!keepSize || changeFps) {
        profile.automaticFormat = false;
    }
    profile.fit = cover ? core::Fit::Cover : core::Fit::Contain;
    if (profile == project_.profile) {
        return report({});
    }
    QString error;
    if (!apply(std::move(candidate), &error) && error.isEmpty()) {
        error = tr("Nie można zmienić formatu projektu.");
    }
    return report(std::move(error));
}

bool EditorController::setClipColorEffects(const QString& clipId, double grayscaleIntensity,
                                            double contrast, double brightness)
{
    const auto* clip = core::trimVideoClip(project_, clipId.toStdString(), true);
    auto effects = clip ? clip->effects : core::VideoEffects{};
    if (grayscaleIntensity != effects.effectiveGrayscaleIntensity()) {
        effects.grayscale = false;
        effects.grayscaleIntensity = grayscaleIntensity;
    }
    effects.contrast = contrast;
    effects.brightness = brightness;
    return applyClipEffects(clipId, effects);
}

bool EditorController::setClipColorCorrection(const QString& clipId, double exposureEv,
                                               double saturation, double temperature)
{
    const auto* clip = core::trimVideoClip(project_, clipId.toStdString(), true);
    auto effects = clip ? clip->effects : core::VideoEffects{};
    effects.exposureEv = exposureEv;
    effects.saturation = saturation;
    effects.temperature = temperature;
    return applyClipEffects(clipId, effects);
}

bool EditorController::setClipEffectsBypassed(const QString& clipId, bool bypass)
{
    const auto* clip = core::trimVideoClip(project_, clipId.toStdString(), true);
    auto effects = clip ? clip->effects : core::VideoEffects{};
    effects.bypass = bypass;
    return applyClipEffects(clipId, effects);
}

bool EditorController::resetClipEffects(const QString& clipId)
{
    return applyClipEffects(clipId, {});
}

bool EditorController::setBackgroundRemoval(const QString& clipId, int mode, const QString& color,
                                            double threshold, double softness)
{
    const auto report = [this](QString error, bool changed = false) {
        if (backgroundEditError_ != error) {
            backgroundEditError_ = std::move(error);
            emit backgroundEditErrorChanged();
        }
        return changed;
    };
    if (trimActive() || moveActive() || relinking() || trimPlaybackProject_) {
        return report(tr("Zakończ bieżącą operację na klipie przed zmianą usuwania tła."));
    }
    const auto id = clipId.toStdString();
    const auto* clip = core::trimVideoClip(project_, id, true);
    if (hasClipGroup() || !clip || !core::detail::sameId(clip->id, id)) {
        return report(tr("Wybierz pojedynczy klip obrazu, aby zmienić usuwanie tła."));
    }
    core::BackgroundRemoval settings;
    settings.mode = static_cast<core::BackgroundMode>(mode);
    settings.threshold = threshold;
    settings.softness = softness;
    if (settings.mode == core::BackgroundMode::Color || !color.isEmpty()) {
        settings.color = color.toStdString();
    }
    if (!settings.isValid()) {
        return report(tr("Wybierz tryb, podaj kolor w formacie #RRGGBB i ustaw próg oraz miękkość w zakresie 0–1."));
    }
    settings.color = QString::fromStdString(settings.color).toUpper().toStdString();
    if (settings == clip->backgroundRemoval) {
        return report({});
    }
    const auto layer = core::detail::videoLayerOf(project_, clip->id);
    const auto& clips = layer ? project_.videoLayers[*layer] : project_.clips;
    auto candidate = project_;
    auto& changedClips = layer ? candidate.videoLayers[*layer] : candidate.clips;
    changedClips[clip - clips.data()].backgroundRemoval = std::move(settings);
    QString error;
    const bool changed = apply(std::move(candidate), &error);
    return report(std::move(error), changed);
}

const core::Clip* EditorController::clipForLutEdit(const QString& clipId)
{
    if (trimActive() || moveActive() || relinking() || trimPlaybackProject_) {
        setEffectsEditError(tr("Przed zmianą LUT zakończ bieżącą operację na klipie."));
        return nullptr;
    }
    const auto id = clipId.toStdString();
    const auto* clip = core::trimVideoClip(project_, id, true);
    if (hasClipGroup() || !clip || !core::detail::sameId(clip->id, id)) {
        setEffectsEditError(tr("Wybierz pojedynczy klip obrazu, aby zmienić LUT."));
        return nullptr;
    }
    return clip;
}

bool EditorController::setClipLut(const QString& clipId, const QUrl& file, double intensity)
{
    const auto* clip = clipForLutEdit(clipId);
    if (!clip) {
        return false;
    }
    if (!core::ClipLut::validIntensity(intensity)) {
        setEffectsEditError(tr("Ustaw siłę LUT w zakresie 0–1."));
        return false;
    }
    auto imported = storage::loadCubeLut(file);
    if (!imported.error.isEmpty()) {
        setEffectsEditError(std::move(imported.error));
        return false;
    }
    // Ponowne użycie tablicy zachowuje jedną kopię danych w migawkach projektu.
    QSet<const core::Lut3D*> checked;
    for (const auto lane : project_.clipLanes()) {
        const auto existing = std::ranges::find_if(lane, [&](const auto& item) {
            const auto* data = item.effects.lut.data.get();
            if (!data || checked.contains(data)) {
                return false;
            }
            checked.insert(data);
            return *data == *imported.lut.data;
        });
        if (existing != lane.end()) {
            imported.lut.data = existing->effects.lut.data;
            break;
        }
    }
    auto effects = clip->effects;
    effects.lut = std::move(imported.lut);
    effects.lut.intensity = intensity;
    return applyClipEffects(clipId, effects, true);
}

bool EditorController::setClipLutIntensity(const QString& clipId, double intensity)
{
    const auto* clip = clipForLutEdit(clipId);
    if (!clip) {
        return false;
    }
    if (!clip->effects.lut.data) {
        setEffectsEditError(tr("Najpierw wczytaj plik LUT dla tego klipu."));
        return false;
    }
    if (!core::ClipLut::validIntensity(intensity)) {
        setEffectsEditError(tr("Ustaw siłę LUT w zakresie 0–1."));
        return false;
    }
    auto effects = clip->effects;
    effects.lut.intensity = intensity;
    return applyClipEffects(clipId, effects);
}

bool EditorController::clearClipLut(const QString& clipId)
{
    const auto* clip = clipForLutEdit(clipId);
    if (!clip) {
        return false;
    }
    auto effects = clip->effects;
    effects.lut = {};
    return applyClipEffects(clipId, effects);
}

bool EditorController::applyClipEffects(const QString& clipId, const core::VideoEffects& effects, bool checkProjectSize)
{
    if (hasClipGroup()) {
        return false;
    }
    if (trimActive() || moveActive() || relinking() || trimPlaybackProject_) {
        setEffectsEditError(tr("Przed zmianą filtrów zakończ bieżącą operację na klipie."));
        return false;
    }
    const auto* clip = core::trimVideoClip(project_, clipId.toStdString(), true);
    if (!clip) {
        setEffectsEditError(tr("Nie można zmienić filtrów. Wybierz klip obrazu."));
        return false;
    }
    if (!effects.isValid()) {
        setEffectsEditError(effects.isColorCorrectionValid()
            ? tr("Ustaw szarość 0–1, kontrast 0–2 i jasność od −1 do 1.")
            : tr("Ustaw ekspozycję od −4 do 4 EV, nasycenie od 0 do 2 i temperaturę od −1 do 1."));
        return false;
    }
    if (effects == clip->effects) {
        setEffectsEditError({});
        return false;
    }
    const auto layer = core::detail::videoLayerOf(project_, clip->id);
    const auto& clips = layer ? project_.videoLayers[*layer] : project_.clips;
    auto candidate = project_;
    auto& changedClips = layer ? candidate.videoLayers[*layer] : candidate.clips;
    changedClips[clip - clips.data()].effects = effects;
    QString error;
    if (checkProjectSize && !(error = checkEditSize(candidate)).isEmpty()) {
        setEffectsEditError(std::move(error));
        return false;
    }
    const bool changed = apply(std::move(candidate), &error);
    setEffectsEditError(std::move(error));
    return changed;
}

bool EditorController::setColorComparison(bool active)
{
    if (active == colorComparisonActive()) {
        return false;
    }
    if (!active) {
        clearColorComparison();
        return previewMode_ == Film && !playing() && submitPreview(requestedTimeUs_, true);
    }
    if (previewMode_ != Film || playing() || previewLoading_ || !confirmedFrame_
        || trimActive() || moveActive() || relinking() || stepper_.busy() || hasClipGroup()) {
        return false;
    }
    const auto& id = selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_;
    const auto* clip = core::trimVideoClip(project_, id.toStdString(), true);
    if (!clip || !clip->effects.hasActiveEffects()) {
        return false;
    }
    colorComparisonClipId_ = clip->id;
    if (!submitPreview(frameTimeUs_, true)) {
        colorComparisonClipId_.clear();
        return false;
    }
    emit colorComparisonChanged();
    return true;
}

void EditorController::clearColorComparison()
{
    if (colorComparisonActive()) {
        colorComparisonClipId_.clear();
        emit colorComparisonChanged();
    }
}

void EditorController::setEffectsEditError(QString error)
{
    if (effectsEditError_ != error) {
        effectsEditError_ = std::move(error);
        emit effectsEditErrorChanged();
    }
}

bool EditorController::setClipRate(const QString& clipId, qint64 numerator, qint64 denominator)
{
    if (hasClipGroup()) {
        return false;
    }
    if (trimActive() || moveActive() || relinking() || trimPlaybackProject_) {
        setRateEditError(tr("Przed zmianą tempa zakończ bieżącą operację na klipie."));
        return false;
    }
    const auto id = clipId.toStdString();
    auto result = core::changeRate(project_, id, numerator, denominator);
    if (!result.project) {
        setRateEditError(QString::fromStdString(result.error));
        return false;
    }
    QString error;
    const auto* video = core::trimVideoClip(project_, id, true);
    if (video && !video->transformKeyframes.empty() && !(error = checkEditSize(*result.project)).isEmpty()) {
        setRateEditError(std::move(error));
        return false;
    }
    const bool changed = apply(std::move(*result.project), &error);
    setRateEditError(std::move(error));
    return changed;
}

namespace {

std::optional<std::size_t> videoLayerIndex(const core::Project& project, const core::Id& id)
{
    for (std::size_t i = 0; i < project.videoLayers.size(); ++i) {
        if (std::ranges::find(project.videoLayers[i], id, &core::Clip::id) != project.videoLayers[i].end()) {
            return i;
        }
    }
    return std::nullopt;
}

template<typename Project>
auto* transformClip(Project& project, std::string_view id)
{
    const auto find = [id](auto& clips) -> decltype(clips.data()) {
        const auto clip = std::ranges::find_if(clips, [id](const core::Clip& item) {
            return item.track == core::TrackKind::Video && core::detail::sameId(item.id, id);
        });
        return clip == clips.end() ? nullptr : &*clip;
    };
    if (auto* clip = find(project.clips)) {
        return clip;
    }
    for (auto& lane : project.videoLayers) {
        if (auto* clip = find(lane)) {
            return clip;
        }
    }
    return static_cast<decltype(project.clips.data())>(nullptr);
}

QVariantMap transformValues(core::VideoTransform transform)
{
    return {{QStringLiteral("x"), transform.x}, {QStringLiteral("y"), transform.y},
            {QStringLiteral("scale"), transform.scale}, {QStringLiteral("rotation"), transform.rotation}};
}

} // namespace

bool EditorController::setClipReversed(const QString& clipId, bool reversed)
{
    if (hasClipGroup() || trimActive() || moveActive() || relinking() || trimPlaybackProject_) {
        setReverseEditError(tr("Zakończ bieżącą operację i wybierz pojedyncze ujęcie."));
        return false;
    }
    const auto* video = core::trimVideoClip(project_, clipId.toStdString(), true);
    if (!video) {
        setReverseEditError(tr("Wybierz ujęcie filmowe na osi czasu."));
        return false;
    }
    const auto source = findSource(project_, QString::fromStdString(video->sourceId));
    if (source == project_.sources.end() || source->isStill || video->freezeFrame) {
        setReverseEditError(tr("Odtwarzanie wstecz jest dostępne dla ujęć filmowych."));
        return false;
    }
    if (reversed && video->rateNum != video->rateDen && (video->linkId || !video->trimTiming)) {
        setReverseEditError(video->linkId
            ? tr("Aby odwrócić obraz i dźwięk filmu, ustaw tempo 1×.")
            : tr("Ten klip ma starsze granice źródła. Ustaw tempo 1× przed odwróceniem."));
        return false;
    }
    if (video->reversed == reversed) {
        setReverseEditError({});
        return true;
    }
    auto candidate = project_;
    transformClip(candidate, video->id)->reversed = reversed;
    if (video->linkId) {
        for (auto& clip : candidate.clips) {
            if (clip.track == core::TrackKind::Original && core::detail::belongsTo(clip, *video)) {
                clip.reversed = reversed;
            }
        }
    }
    QString error;
    const bool changed = apply(std::move(candidate), &error);
    setReverseEditError(std::move(error));
    return changed;
}

QVariantMap EditorController::selectedVideoTransform() const
{
    if (hasClipGroup()) {
        return {};
    }
    const auto id = (selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_).toStdString();
    const auto layer = videoLayerIndex(project_, id);
    const auto& clips = layer ? project_.videoLayers[*layer] : project_.clips;
    const auto clip = std::ranges::find(clips, id, &core::Clip::id);
    if (clip == clips.end() || clip->track != core::TrackKind::Video) {
        return {};
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    const auto end = core::clipEndTime(*clip);
    auto values = transformValues(clip->videoTransform);
    values.insert(QStringLiteral("clipId"), QString::fromStdString(clip->id));
    values.insert(QStringLiteral("layer"), layer ? static_cast<int>(*layer) + 2 : 1);
    values.insert(QStringLiteral("name"), source == project_.sources.end() ? QString{}
        : QString::fromStdWString(source->path.filename().native()));
    values.insert(QStringLiteral("startUs"), static_cast<qint64>(clip->startUs));
    values.insert(QStringLiteral("endUs"), static_cast<qint64>(end.wholeUs));
    values.insert(QStringLiteral("durationUs"), static_cast<qint64>(core::transformDurationUs(*clip, end)));
    values.insert(QStringLiteral("animated"), !clip->transformKeyframes.empty());
    values.insert(QStringLiteral("isStill"), source != project_.sources.end() && source->isStill);
    values.insert(QStringLiteral("isFreezeFrame"), clip->freezeFrame.has_value());
    values.insert(QStringLiteral("reversed"), clip->reversed);
    values.insert(QStringLiteral("linked"), clip->linkId.has_value());
    return values;
}

QVariantMap EditorController::videoTransitionKinds() const
{
    QVariantMap kinds;
    for (const auto& transition : project_.videoTransitions) {
        kinds.insert(QString::fromStdString(transition.fromId), transition.kind);
    }
    return kinds;
}

QVariantMap EditorController::videoTransition(const QString& clipId) const
{
    const auto requestedId = clipId.toStdString();
    const auto from = std::ranges::find_if(project_.clips, [&](const core::Clip& clip) {
        return core::detail::sameId(clip.id, requestedId);
    });
    if (from == project_.clips.end() || from->track != core::TrackKind::Video) {
        return {};
    }
    const auto cut = core::clipEndTime(*from);
    const auto to = std::ranges::find_if(project_.clips, [&](const core::Clip& clip) {
        return clip.track == core::TrackKind::Video && clipStart(clip) == cut;
    });
    if (to == project_.clips.end()) {
        return {};
    }
    const auto limit = core::videoTransitionLimit(*from, *to);
    const auto transition = std::ranges::find(project_.videoTransitions, from->id, &core::VideoTransition::fromId);
    return {{QStringLiteral("toId"), QString::fromStdString(to->id)},
            {QStringLiteral("maxDurationUs"), static_cast<qint64>(limit)},
            {QStringLiteral("kind"), transition == project_.videoTransitions.end() ? 0 : transition->kind},
            {QStringLiteral("durationUs"), transition == project_.videoTransitions.end() ? qint64{0}
                : static_cast<qint64>(transition->durationUs)},
            {QStringLiteral("fadeAudio"), transition != project_.videoTransitions.end() && transition->fadeAudio}};
}

bool EditorController::setVideoTransition(const QString& clipId, int kind, qint64 durationUs, bool fadeAudio)
{
    if (!canEditVideoLayers() || hasClipGroup() || kind < 0 || kind > 4) {
        return false;
    }
    const auto requestedId = clipId.toStdString();
    const auto clip = std::ranges::find_if(project_.clips, [&](const core::Clip& item) {
        return core::detail::sameId(item.id, requestedId);
    });
    if (clip == project_.clips.end() || clip->track != core::TrackKind::Video) {
        return false;
    }
    const auto& id = clip->id;
    auto candidate = project_;
    std::erase_if(candidate.videoTransitions,
        [&](const core::VideoTransition& transition) { return transition.fromId == id; });
    if (kind != 0) {
        const auto data = videoTransition(clipId);
        if (durationUs < core::minVideoTransitionUs
            || durationUs > data.value(QStringLiteral("maxDurationUs")).toLongLong()) {
            return false;
        }
        const core::VideoTransition updated{id, data.value(QStringLiteral("toId")).toString().toStdString(),
                                            kind, durationUs, fadeAudio || kind == 4};
        if (std::ranges::find(project_.videoTransitions, updated) != project_.videoTransitions.end()) {
            return true;
        }
        candidate.videoTransitions.push_back(updated);
    }
    return candidate.videoTransitions == project_.videoTransitions || apply(std::move(candidate));
}

bool EditorController::setVideoTransform(const QString& clipId, double x, double y, double scale, double rotation)
{
    const core::VideoTransform transform{x, y, scale, rotation};
    if (!canEditVideoLayers() || hasClipGroup() || !transform.isValid()) {
        return false;
    }
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip) {
        return false;
    }
    if (clip->videoTransform == transform) {
        return true;
    }
    auto candidate = project_;
    transformClip(candidate, clip->id)->videoTransform = transform;
    return apply(std::move(candidate));
}

bool EditorController::setStabilizationError(QString error)
{
    stabilizationError_ = std::move(error);
    emit stabilizationChanged();
    return false;
}

bool EditorController::stabilizeClip(const QString& clipId, double strength)
{
    if (stabilizing_) {
        return false;
    }
    if (!(strength >= 0 && strength <= 1)) {
        return setStabilizationError(tr("Ustaw siłę stabilizacji od 0 do 1."));
    }
    if (!canEditVideoLayers() || hasClipGroup()) {
        return setStabilizationError(tr("Zakończ bieżącą operację i wybierz pojedyncze ujęcie."));
    }
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip || clip->freezeFrame) {
        return setStabilizationError(tr("Wybierz ruchome ujęcie filmowe na ścieżce V1, V2 lub V3."));
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    if (source == project_.sources.end() || source->isStill || !sourceUsable(*source)) {
        return setStabilizationError(tr("Do stabilizacji potrzebne jest dostępne lokalne nagranie wideo."));
    }
    if (strength == 0) {
        return clearClipStabilization(clipId);
    }
    try {
        auto input = *source;
        input.fileStamp = relink_->expected(input);
        stabilizationWorker_ = std::jthread([this, snapshot = project_, id = clip->id, input = std::move(input),
                                              strength, revision = documentRevision_](std::stop_token stop) mutable {
            media::StabilizationResult result;
            QString error;
            try {
                auto* target = transformClip(snapshot, id);
                result = media::analyzeStabilization(*target, input, strength, stop, [this, stop](int percent) {
                    QMetaObject::invokeMethod(this, [this, stop, percent] {
                        if (!stop.stop_requested()) {
                            stabilizationProgress_ = percent;
                            emit stabilizationChanged();
                        }
                    }, Qt::QueuedConnection);
                });
                if (result.curve && !stop.stop_requested()) {
                    target->stabilization.curve = result.curve;
                    error = storage::ProjectJson::checkSize(snapshot);
                    if (!error.isEmpty()) {
                        error = tr("Nie można zastosować stabilizacji. %1").arg(error);
                    }
                }
            } catch (const std::exception& failure) {
                error = tr("Nie udało się ustabilizować obrazu. %1").arg(QString::fromUtf8(failure.what()));
            }
            QMetaObject::invokeMethod(this, [this, revision, stop, id = std::move(id), sourceId = input.id,
                                            path = input.path, result = std::move(result),
                                            error = std::move(error)]() mutable {
                stabilizationWorker_.join();
                stabilizing_ = false;
                if (work_->stop.stop_requested()) {
                    emit stabilizationChanged();
                    return;
                }
                if (revision != documentRevision_ || !canEditVideoLayers()) {
                    setStabilizationError(tr("Projekt zmienił się podczas analizy. Uruchom ponownie stabilizację."));
                    return;
                }
                if (stop.stop_requested()) {
                    setStabilizationError(tr("Anulowano stabilizację."));
                    return;
                }
                if (!error.isEmpty() || !result.curve) {
                    stabilizationProgress_ = 0;
                    setStabilizationError(std::move(error));
                    return;
                }
                const auto source = findSource(project_, QString::fromStdString(sourceId));
                if (source == project_.sources.end() || source->path != path || !sourceUsable(*source)) {
                    setStabilizationError(tr("Źródło analizy jest niedostępne. Uruchom ponownie stabilizację."));
                    return;
                }
                const auto stamp = relink_->expected(*source);
                if (stamp && *stamp != result.curve->stamp) {
                    setStabilizationError(tr("Źródło zmieniło się podczas analizy. Uruchom ponownie stabilizację."));
                    return;
                }
                auto candidate = project_;
                auto* target = transformClip(candidate, id);
                if (!target) {
                    setStabilizationError(tr("Ujęcie zmieniło się podczas analizy. Uruchom ponownie stabilizację."));
                    return;
                }
                if (!stamp) {
                    relink_->baseline.insert(sourceKey(*source), result.curve->stamp);
                }
                target->stabilization.curve = std::move(result.curve);
                (void)apply(std::move(candidate), &error);
                stabilizationProgress_ = error.isEmpty() ? 100 : 0;
                setStabilizationError(std::move(error));
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        return setStabilizationError(tr("Nie można uruchomić analizy ruchu. Ponów próbę."));
    }
    stabilizing_ = true;
    stabilizationProgress_ = 0;
    stabilizationError_.clear();
    emit stabilizationChanged();
    return true;
}

bool EditorController::clearClipStabilization(const QString& clipId)
{
    if (stabilizing_) {
        return false;
    }
    if (!canEditVideoLayers() || hasClipGroup()) {
        return setStabilizationError(tr("Zakończ bieżącą operację przed usunięciem stabilizacji."));
    }
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip) {
        return setStabilizationError(tr("Wybierz ujęcie na osi czasu."));
    }
    if (!clip->stabilization.curve) {
        setStabilizationError({});
        return true;
    }
    auto candidate = project_;
    transformClip(candidate, clip->id)->stabilization = {};
    QString error;
    const bool changed = apply(std::move(candidate), &error);
    stabilizationProgress_ = 0;
    setStabilizationError(std::move(error));
    return changed;
}

void EditorController::cancelStabilization()
{
    if (stabilizing_ && stabilizationWorker_.request_stop()) {
        setStabilizationError(tr("Anulowanie analizy ruchu…"));
    }
}

QVariantList EditorController::transformKeyframes(const QString& clipId) const
{
    QVariantList list;
    if (const auto* clip = transformClip(project_, clipId.toStdString())) {
        const auto points = clip->transformKeyframes.points();
        list.reserve(static_cast<qsizetype>(points.size()));
        for (const auto& point : points) {
            auto values = transformValues(point.transform);
            values.insert(QStringLiteral("offsetUs"), static_cast<qint64>(point.offsetUs));
            list.append(std::move(values));
        }
    }
    return list;
}

QVariantMap EditorController::transformAtOffset(const QString& clipId, qint64 offsetUs) const
{
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip || offsetUs < 0 || offsetUs > core::transformDurationUs(*clip, core::clipEndTime(*clip))) {
        return {};
    }
    return transformValues(core::evaluateTransform(*clip, offsetUs));
}

void EditorController::setTransformKeyframeError(QString error)
{
    if (transformKeyframeError_ != error) {
        transformKeyframeError_ = std::move(error);
        emit transformKeyframeErrorChanged();
    }
}

bool EditorController::applyTransformKeyframes(const core::Clip& clip, core::TransformKeyframes points,
                                               bool checkProjectSize)
{
    if (clip.transformKeyframes == points) {
        return true;
    }
    auto candidate = project_;
    transformClip(candidate, clip.id)->transformKeyframes = std::move(points);
    QString error;
    if (checkProjectSize && !(error = checkEditSize(candidate)).isEmpty()) {
        setTransformKeyframeError(tr("Nie można zastosować klatek kluczowych. %1").arg(error));
        return false;
    }
    const bool changed = apply(std::move(candidate), &error);
    setTransformKeyframeError(std::move(error));
    return changed;
}

bool EditorController::setTransformKeyframe(const QString& clipId, qint64 offsetUs,
                                            double x, double y, double scale, double rotation)
{
    setTransformKeyframeError({});
    const core::VideoTransform transform{x, y, scale, rotation};
    if (!canEditVideoLayers() || hasClipGroup() || !transform.isValid() || offsetUs < 0) {
        return false;
    }
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip || offsetUs > core::transformDurationUs(*clip, core::clipEndTime(*clip))) {
        return false;
    }
    const auto points = clip->transformKeyframes.points();
    const auto found = std::ranges::lower_bound(points, offsetUs, {}, &core::TransformKeyframe::offsetUs);
    const bool replacing = found != points.end() && found->offsetUs == offsetUs;
    if (replacing && found->transform == transform) {
        return true;
    }
    if (!replacing && points.size() >= core::maxTransformKeyframes) {
        return false;
    }
    std::vector<core::TransformKeyframe> updated;
    updated.reserve(points.size() + !replacing);
    updated.insert(updated.end(), points.begin(), found);
    updated.push_back({offsetUs, transform});
    updated.insert(updated.end(), replacing ? found + 1 : found, points.end());
    return applyTransformKeyframes(*clip, core::TransformKeyframes(std::move(updated)), true);
}

bool EditorController::removeTransformKeyframe(const QString& clipId, qint64 offsetUs)
{
    if (!canEditVideoLayers() || hasClipGroup() || offsetUs < 0) {
        return false;
    }
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip) {
        return false;
    }
    const auto points = clip->transformKeyframes.points();
    const auto found = std::ranges::lower_bound(points, offsetUs, {}, &core::TransformKeyframe::offsetUs);
    if (found == points.end() || found->offsetUs != offsetUs) {
        return false;
    }
    std::vector<core::TransformKeyframe> updated;
    updated.reserve(points.size() - 1);
    updated.insert(updated.end(), points.begin(), found);
    updated.insert(updated.end(), found + 1, points.end());
    return applyTransformKeyframes(*clip, core::TransformKeyframes(std::move(updated)), false);
}

bool EditorController::clearTransformKeyframes(const QString& clipId)
{
    const auto* clip = transformClip(project_, clipId.toStdString());
    return clip && canEditVideoLayers() && !hasClipGroup() && applyTransformKeyframes(*clip, {}, false);
}

bool EditorController::applyTransformZoom(const QString& clipId)
{
    setTransformKeyframeError({});
    const auto* clip = transformClip(project_, clipId.toStdString());
    if (!clip || !canEditVideoLayers() || hasClipGroup()) {
        return false;
    }
    auto first = clip->videoTransform;
    first.scale = 1.0;
    auto last = first;
    last.scale = 1.3;
    const auto duration = core::transformDurationUs(*clip, core::clipEndTime(*clip));
    return applyTransformKeyframes(*clip, core::TransformKeyframes({{0, first}, {duration, last}}), true);
}

bool EditorController::canEditVideoLayers() const
{
    return !work_->stop.stop_requested() && !trimActive() && !moveActive()
        && !relinking() && !trimPlaybackProject_;
}

QVariantList EditorController::videoLayerClips(int layer) const
{
    QVariantList result;
    if (layer != 2 && layer != 3) {
        return result;
    }
    for (const auto& clip : project_.videoLayers[layer - 2]) {
        const auto source = findSource(project_, QString::fromStdString(clip.sourceId));
        const bool still = source != project_.sources.end() && source->isStill;
        const auto end = core::clipEndTime(clip);
        result.append(QVariantMap{
            {QStringLiteral("clipId"), QString::fromStdString(clip.id)},
            {QStringLiteral("name"), source == project_.sources.end() ? QString{}
                : QString::fromStdWString(source->path.filename().native())},
            {QStringLiteral("startUs"), static_cast<qint64>(clip.startUs)},
            {QStringLiteral("endUs"), static_cast<qint64>(end.wholeUs)},
            {QStringLiteral("isStill"), still},
            {QStringLiteral("stillDurationText"), still ? formatSeconds(clip.outUs - clip.inUs) : QString{}},
        });
    }
    return result;
}

bool EditorController::selectVideoLayerClip(const QString& clipId)
{
    if (!clipId.isEmpty()) {
        if (!canEditVideoLayers() || !videoLayerIndex(project_, clipId.toStdString())) {
            return false;
        }
        setClipSelection({});
        selectCue({});
        setRemoveError({});
    }
    if (selectedVideoLayerClipId_ != clipId) {
        selectedVideoLayerClipId_ = clipId;
        setReverseEditError({});
        setEffectsEditError({});
        emit selectedVideoLayerClipChanged();
    }
    return true;
}

bool EditorController::addVideoLayerClip(const QString& sourceId, int layer, qint64 startUs)
{
    if (!canEditVideoLayers()) {
        return false;
    }
    setAppendWarning({});
    const auto source = findSource(project_, sourceId);
    if (source != project_.sources.end() && !sourceUsable(*source)) {
        setAppendError(tr("Nie można dodać obrazu. Sprawdź dostęp do jego pliku źródła."));
        return false;
    }
    auto result = editWithSource(project_, source == project_.sources.end() ? nullptr : &*source,
        [&](const core::Project& base) {
            return core::appendVideoLayerClip(base, sourceId.toStdString(), layer, startUs);
        });
    if (!result) {
        setAppendError(QString::fromStdString(result.error));
        return false;
    }
    QString error;
    const bool changed = apply(std::move(*result.project), &error, {}, startUs);
    setAppendError(std::move(error));
    if (changed) {
        selectVideoLayerClip(QString::fromStdString(result.videoClipId));
    }
    return changed;
}

bool EditorController::applyVideoLayerEdit(core::Project candidate)
{
    QString error;
    const bool changed = apply(std::move(candidate), &error);
    setRemoveError(std::move(error));
    return changed;
}

bool EditorController::moveVideoLayerClip(const QString& clipId, qint64 startUs)
{
    const auto id = clipId.toStdString();
    const auto layer = videoLayerIndex(project_, id);
    if (!canEditVideoLayers() || !layer) {
        return false;
    }
    auto candidate = project_;
    auto& clip = *std::ranges::find(candidate.videoLayers[*layer], id, &core::Clip::id);
    clip.startUs = startUs;
    clip.startFraction = {};
    return applyVideoLayerEdit(std::move(candidate));
}

bool EditorController::removeVideoLayerClip(const QString& clipId)
{
    const auto id = clipId.toStdString();
    const auto layer = videoLayerIndex(project_, id);
    if (!canEditVideoLayers() || !layer) {
        return false;
    }
    auto candidate = project_;
    std::erase_if(candidate.videoLayers[*layer], [&](const core::Clip& clip) { return clip.id == id; });
    return applyVideoLayerEdit(std::move(candidate));
}

bool EditorController::setStillDuration(const QString& clipId, qint64 durationUs)
{
    if (hasClipGroup() || trimActive() || moveActive() || relinking() || trimPlaybackProject_) {
        setRateEditError(tr("Przed zmianą długości zdjęcia zakończ bieżącą operację na klipie."));
        return false;
    }
    const auto id = clipId.toStdString();
    const auto layer = videoLayerIndex(project_, id);
    const auto& clips = layer ? project_.videoLayers[*layer] : project_.clips;
    const auto* current = layer ? &*std::ranges::find(clips, id, &core::Clip::id)
                                : core::rateEditableVideoClip(project_, id);
    const auto reportError = [&](QString error) {
        if (layer) {
            setRemoveError(std::move(error));
        } else {
            setRateEditError(std::move(error));
        }
    };
    if (!current) {
        reportError(tr("Wybierz zdjęcie na osi czasu."));
        return false;
    }
    const auto source = findSource(project_, QString::fromStdString(current->sourceId));
    if (source == project_.sources.end() || !source->isStill) {
        reportError(tr("Wybierz zdjęcie na osi czasu."));
        return false;
    }
    if (durationUs <= 0 || durationUs > std::numeric_limits<qint64>::max() - current->inUs) {
        reportError(tr("Wpisz dodatni czas zdjęcia w sekundach, maksymalnie sześć cyfr po przecinku."));
        return false;
    }
    try {
        auto candidate = project_;
        auto& changedClips = layer ? candidate.videoLayers[*layer] : candidate.clips;
        auto& changed = changedClips[current - clips.data()];
        changed.outUs = changed.inUs + durationUs;
        if (changed.outUs == current->outUs) {
            reportError({});
            return true;
        }
        changed.sourceAnchor.reset();
        const auto start = clipStart(changed);
        const auto newEnd = core::clipEndTime(changed);
        if (!changed.transformKeyframes.empty()) {
            core::trimTransformAnimation(changed, *current, 0, core::transformDurationUs(changed, newEnd));
        }
        const core::Rate fps(candidate.profile.fpsNum, candidate.profile.fpsDen);
        if (core::frameIndexAtOrAfter(start, fps) == core::frameIndexAtOrAfter(newEnd, fps)) {
            reportError(tr("Zdjęcie musi obejmować co najmniej jedną klatkę filmu."));
            return false;
        }
        if (layer) {
            return applyVideoLayerEdit(std::move(candidate));
        }
        const auto delta = core::subtractPreciseTime(newEnd, core::clipEndTime(*current));
        for (auto& clip : candidate.clips) {
            if (core::detail::isShotMember(clip) && start < clipStart(clip)) {
                core::detail::shiftClip(clip, delta);
            }
        }
        static_cast<void>(core::frameIndexAtOrAfter(core::projectEndTime(candidate), fps));
        QString error;
        const bool applied = apply(std::move(candidate), &error);
        reportError(std::move(error));
        return applied;
    } catch (const std::exception&) {
        reportError(tr("Długość zdjęcia przekracza zakres czasu projektu."));
        return false;
    }
}

bool EditorController::setStillDurationText(const QString& clipId, const QString& seconds)
{
    return setStillDuration(clipId, parseDecimalMillionths(seconds).value_or(0));
}

bool EditorController::setClipRateText(const QString& clipId, const QString& value)
{
    static const QRegularExpression fraction(QStringLiteral(R"(\A([0-9]+)\s*/\s*([0-9]+)\z)"));
    const auto text = value.trimmed();
    const auto match = fraction.match(text);
    if (match.hasMatch()) {
        bool numeratorOk = false;
        bool denominatorOk = false;
        const auto numerator = match.capturedView(1).toLongLong(&numeratorOk);
        const auto denominator = match.capturedView(2).toLongLong(&denominatorOk);
        if (numeratorOk && denominatorOk) {
            return setClipRate(clipId, numerator, denominator);
        }
    } else if (const auto decimal = parseDecimalMillionths(text)) {
        return setClipRate(clipId, *decimal, microsecondsPerSecond);
    }
    setRateEditError(tr("Wpisz ułamek lub liczbę od 0,25 do 4, maksymalnie sześć cyfr po przecinku."));
    return false;
}

QVariantMap EditorController::selectedAudioClip() const
{
    if (hasClipGroup()) {
        return {};
    }
    const auto* clip = clipAudio(project_, selectedClipId_);
    if (!clip) {
        return {};
    }
    const auto numerator = QString::number(clip->rateNum);
    const auto denominator = QString::number(clip->rateDen);
    return {{QStringLiteral("clipId"), QString::fromStdString(clip->id)},
            {QStringLiteral("rateNum"), static_cast<qint64>(clip->rateNum)},
            {QStringLiteral("rateDen"), static_cast<qint64>(clip->rateDen)},
            {QStringLiteral("rateText"), clip->rateDen == 1 ? numerator : numerator + u'/' + denominator},
            {QStringLiteral("linked"), clip->linkId.has_value()},
            {QStringLiteral("gainDb"), clip->audio.gainDb},
            {QStringLiteral("noiseReduction"), clip->audio.noiseReduction},
            {QStringLiteral("duckingDb"), clip->audio.duckingDb},
            {QStringLiteral("duckingAttackMs"), clip->audio.duckingAttackMs},
            {QStringLiteral("duckingReleaseMs"), clip->audio.duckingReleaseMs},
            {QStringLiteral("fadeInUs"), static_cast<qint64>(clip->audio.fadeInUs)},
            {QStringLiteral("fadeOutUs"), static_cast<qint64>(clip->audio.fadeOutUs)},
            {QStringLiteral("fadeInSeconds"), formatSeconds(clip->audio.fadeInUs)},
            {QStringLiteral("fadeOutSeconds"), formatSeconds(clip->audio.fadeOutUs)},
            {QStringLiteral("durationUs"), static_cast<qint64>(core::audioFadeLimitUs(*clip, core::clipEndTime(*clip)))},
            {QStringLiteral("track"), static_cast<int>(modelAudioTrack(clip->track))}};
}

bool EditorController::setClipAudioParameters(const QString& clipId, double gainDb,
                                               qint64 fadeInUs, qint64 fadeOutUs)
{
    if (hasClipGroup()) {
        return false;
    }
    if (trimActive() || moveActive()) {
        setAudioEditError(tr("Przed zmianą głośności zakończ przycinanie lub przesuwanie klipu."));
        return false;
    }
    auto result = core::setClipAudioParameters(project_, clipId.toStdString(), {gainDb, fadeInUs, fadeOutUs});
    if (!result.project) {
        setAudioEditError(QString::fromStdString(result.error));
        return false;
    }
    QString error;
    const bool changed = apply(std::move(*result.project), &error);
    setAudioEditError(std::move(error));
    return changed;
}

bool EditorController::setClipAudioParametersText(const QString& clipId, const QString& gainDb,
    const QString& fadeInSeconds, const QString& fadeOutSeconds)
{
    bool ok = false;
    const auto gain = gainDb.trimmed().replace(u',', u'.').replace(u'−', u'-').toDouble(&ok);
    const auto fadeIn = parseDecimalMillionths(fadeInSeconds);
    const auto fadeOut = parseDecimalMillionths(fadeOutSeconds);
    if (!ok || !fadeIn || !fadeOut) {
        setAudioEditError(tr("Wpisz głośność w dB oraz czasy w sekundach, do sześciu miejsc po przecinku."));
        return false;
    }
    return setClipAudioParameters(clipId, gain, *fadeIn, *fadeOut);
}

bool EditorController::setNoiseReduction(const QString& clipId, double strength)
{
    if (hasClipGroup()) {
        return false;
    }
    if (trimActive() || moveActive()) {
        setAudioEditError(tr("Przed zmianą redukcji szumów zakończ przycinanie lub przesuwanie klipu."));
        return false;
    }
    const auto* clip = clipAudio(project_, clipId);
    if (!clip) {
        setAudioEditError(tr("Wybierz klip dźwiękowy lub ujęcie V1 z powiązanym dźwiękiem."));
        return false;
    }
    auto result = core::setNoiseReduction(project_, clip->id, strength);
    if (!result.project) {
        setAudioEditError(QString::fromStdString(result.error));
        return false;
    }
    const bool resumeFilm = previewMode_ == Film && playing() && livePlayback_;
    QString error;
    const bool changed = apply(std::move(*result.project), &error);
    setAudioEditError(std::move(error));
    if (changed && resumeFilm) {
        play();
    }
    return changed;
}

bool EditorController::setMusicDucking(const QString& clipId, double amountDb, int attackMs, int releaseMs)
{
    if (hasClipGroup()) {
        return false;
    }
    if (trimActive() || moveActive()) {
        setAudioEditError(tr("Przed zmianą ściszania muzyki zakończ przycinanie lub przesuwanie klipu."));
        return false;
    }
    auto result = core::setMusicDucking(project_, clipId.toStdString(), amountDb, attackMs, releaseMs);
    if (!result.project) {
        setAudioEditError(QString::fromStdString(result.error));
        return false;
    }
    const bool resumeFilm = previewMode_ == Film && playing() && livePlayback_;
    QString error;
    const bool changed = apply(std::move(*result.project), &error);
    setAudioEditError(std::move(error));
    if (changed && resumeFilm) {
        play();
    }
    return changed;
}

bool EditorController::trackMuted(int track) const
{
    const auto kind = mixerTrack(track);
    if (!kind) {
        return false;
    }
    const auto found = std::ranges::find(project_.tracks, *kind, &core::Track::kind);
    return found != project_.tracks.end() && found->muted;
}

bool EditorController::setTrackMuted(int track, bool muted)
{
    if (trimActive() || moveActive()) {
        setAudioEditError(tr("Przed zmianą wyciszenia zakończ przycinanie lub przesuwanie klipu."));
        return false;
    }
    auto result = core::setTrackMuted(project_, mixerTrack(track).value_or(core::TrackKind::Video), muted);
    if (!result.project) {
        setAudioEditError(QString::fromStdString(result.error));
        return false;
    }
    QString error;
    const bool changed = apply(std::move(*result.project), &error);
    setAudioEditError(std::move(error));
    return changed;
}

void EditorController::selectProxySource()
{
    const auto source = findSource(project_, selectedSourceId_);
    const bool usable = !work_->stop.stop_requested() && source != project_.sources.end()
        && !source->isStill && sourceUsable(*source) && core::defaultStreamIndex(*source, core::TrackKind::Video);
    if (usable) {
        sourceResolver_.select(source->path, relink_->expected(*source));
    } else {
        sourceResolver_.select({});
    }
}

void EditorController::createProxy() { sourceResolver_.create(); }
void EditorController::cancelProxy() { sourceResolver_.cancel(); }
void EditorController::useProxy() { sourceResolver_.setChoice(preview::ProxyChoice::Proxy); }
void EditorController::useOriginal() { sourceResolver_.setChoice(preview::ProxyChoice::Original); }
void EditorController::useAutomaticProxy()
{
    sourceResolver_.setChoice(preview::ProxyChoice::Automatic);
    if (confirmedFrame_) {
        checkPlaybackProxy(confirmedFrame_->sourceId);
    }
}

std::shared_ptr<const preview::ProxySource> EditorController::resolvedPlaybackProxy() const
{
    if (!playing() || trimPlaybackProject_) {
        return {};
    }
    const bool overloaded = previewQuality_ == Auto
        && autoPreviewQuality_.level() != preview::PreviewQuality::Full;
    auto proxy = sourceResolver_.playbackProxy(overloaded);
    if (sourceResolver_.choice() == preview::ProxyChoice::Automatic) {
        if (auto active = playbackAutoResolver_.playbackProxy(overloaded)) {
            proxy = std::move(active);
        }
    }
    if (sourcePlaybackStart_) {
        const auto source = findSource(project_, previewSourceId_);
        if (!proxy || source == project_.sources.end() || proxy->original != source->path) {
            return {};
        }
    }
    return proxy;
}

void EditorController::checkPlaybackProxy(const QByteArray& sourceId)
{
    if (!playing() || trimPlaybackProject_ || previewQuality_ != Auto
        || autoPreviewQuality_.level() == preview::PreviewQuality::Full
        || sourceResolver_.choice() != preview::ProxyChoice::Automatic) {
        return;
    }
    const auto source = findSource(project_, sourcePlaybackStart_ ? previewSourceId_ : QString::fromUtf8(sourceId));
    if (source != project_.sources.end() && sourceUsable(*source)) {
        const auto selected = findSource(project_, selectedSourceId_);
        if (selected == source || source->isStill) {
            playbackAutoResolver_.select({});
        } else {
            playbackAutoResolver_.select(source->path, relink_->expected(*source));
        }
    }
}

void EditorController::confirmOriginalAfterPlayback()
{
    if (playing() || (!previewUsesProxy_ && !(confirmedFrame_ && confirmedFrame_->surface.texture))) {
        return;
    }
    if (previewMode_ == Source && sourcePosition_ >= 0) {
        submitSource(sourcePosition_);
    } else if (previewMode_ == Film && frameTimeUs_ >= 0) {
        submitPreview(frameTimeUs_, true);
    }
}

bool EditorController::selectSource(const QString& sourceId)
{
    QString nextId;
    if (!sourceId.isEmpty()) {
        const auto source = findSource(project_, sourceId);
        if (source == project_.sources.end()) {
            return false;
        }
        nextId = QString::fromStdString(source->id);
    }

    if (selectedSourceId_ != nextId) {
        selectedSourceId_ = std::move(nextId);
        setAppendError({});
        emit selectedSourceChanged();
    }
    return true;
}

bool EditorController::selectClip(const QString& clipId)
{
    const auto nextId = clipModel_.clipById(clipId).value(QStringLiteral("clipId")).toString();
    if (!clipId.isEmpty() && nextId.isEmpty()) {
        return false;
    }
    selectVideoLayerClip({});
    setClipSelection(nextId.isEmpty() ? std::vector<core::Id>{}
                                     : std::vector<core::Id>{nextId.toStdString()});
    return true;
}

bool EditorController::toggleClipSelection(const QString& clipId)
{
    if (trimActive() || moveActive() || relinking() || work_->stop.stop_requested()) {
        return false;
    }
    const auto* clicked = editableClip(project_, clipId.toStdString());
    if (!clicked) {
        return false;
    }
    auto selection = clipSelection_;
    const auto member = std::ranges::find_if(selection, [&](const core::Id& id) {
        const auto* clip = editableClip(project_, id);
        return clip && core::detail::belongsTo(*clip, *clicked);
    });
    if (member == selection.end()) {
        selection.push_back(clipModel_.clipById(clipId).value(QStringLiteral("clipId")).toString().toStdString());
    } else {
        selection.erase(member);
    }
    setClipSelection(std::move(selection));
    return true;
}

void EditorController::setClipSelection(std::vector<core::Id> selection)
{
    if (!selection.empty()) {
        selectVideoLayerClip({});
        selectCue({});
    }
    if (clipSelection_ == selection) {
        return;
    }
    cancelTrim();
    cancelMove();
    clipSelection_ = std::move(selection);
    refreshClipSelection();
    setAudioEditError({});
    setRateEditError({});
    setReverseEditError({});
    setFreezeFrameError({});
    setEffectsEditError({});
    setSplitError({});
    setRemoveError({});
    setLinkError({});
    emit selectedClipChanged();
}

void EditorController::refreshClipSelection()
{
    QSet<QString> links;
    // Undo and redo can change which clips belong to the same AV pair.
    for (auto index = clipSelection_.size(); index > 0; --index) {
        const auto& id = clipSelection_[index - 1];
        const auto clip = std::ranges::find(project_.clips, id, &core::Clip::id);
        if (clip == project_.clips.end()) {
            clipSelection_.erase(std::prev(clipSelection_.begin() + static_cast<std::ptrdiff_t>(index)));
        } else if (clip->linkId) {
            const auto link = QString::fromStdString(*clip->linkId).toLower();
            if (links.contains(link)) {
                clipSelection_.erase(std::prev(clipSelection_.begin() + static_cast<std::ptrdiff_t>(index)));
            } else {
                links.insert(link);
            }
        }
    }
    selectedClipIds_.clear();
    selectedClipId_.clear();
    if (!clipSelection_.empty()) {
        selectedClipId_ = QString::fromStdString(clipSelection_.back());
        const auto members = core::detail::selectionMembers(project_, clipSelection_);
        for (const auto& clip : project_.clips) {
            if (members.contains(clip.id)) {
                selectedClipIds_.append(QString::fromStdString(clip.id));
            }
        }
    }
}

QVariantMap EditorController::selectedCue() const
{
    const auto* cue = core::findCue(project_, selectedCueId_.toStdString());
    if (!cue) {
        return {};
    }
    const auto hexColor = [](std::uint32_t color) {
        return QStringLiteral("#%1").arg(color, 8, 16, QLatin1Char('0')).toUpper();
    };
    const auto& style = cue->style;
    auto properties = cueProperties(*cue, core::visibleCueRange(project_, *cue));
    properties.insert(QStringLiteral("style"), QVariantMap{
        {QStringLiteral("fontFamily"), QString::fromStdString(style.fontFamily)},
        {QStringLiteral("sizeRelative"), style.sizeRelative},
        {QStringLiteral("color"), hexColor(style.color)},
        {QStringLiteral("outlineColor"), hexColor(style.outlineColor)},
        {QStringLiteral("outlineRelative"), style.outlineRelative},
        {QStringLiteral("positionX"), style.positionX},
        {QStringLiteral("positionY"), style.positionY}});
    return properties;
}

QVariantList EditorController::visibleCues(double startUs, double endUs) const
{
    if (!std::isfinite(startUs) || !std::isfinite(endUs) || endUs <= startUs) {
        return {};
    }
    struct VisibleCue {
        const core::Cue* cue;
        core::CueRange range;
    };
    std::vector<VisibleCue> visible;
    for (const auto& cue : project_.cues) {
        const auto range = core::visibleCueRange(project_, cue);
        if (range && displayTime(range->end) > startUs && displayTime(range->start) < endUs) {
            visible.push_back({&cue, *range});
        }
    }
    std::stable_sort(visible.begin(), visible.end(), [](const VisibleCue& left, const VisibleCue& right) {
        return left.range.start < right.range.start;
    });
    QVariantList result;
    result.reserve(static_cast<qsizetype>(visible.size()));
    for (const auto& item : visible) {
        result.append(cueProperties(*item.cue, item.range));
    }
    return result;
}

bool EditorController::selectCue(const QString& cueId)
{
    QString next;
    if (!cueId.isEmpty()) {
        const auto* cue = core::findCue(project_, cueId.toStdString());
        if (!cue || trimActive() || moveActive()) {
            return false;
        }
        next = QString::fromStdString(cue->id);
        selectClip({});
    }
    if (!next.isEmpty() || next != selectedCueId_) {
        setCueError({});
    }
    if (next != selectedCueId_) {
        selectedCueId_ = std::move(next);
        emit selectedCueChanged();
    }
    return true;
}

QVariantList EditorController::cueAnchorClips() const
{
    std::vector<const core::Clip*> videos;
    for (const auto& clip : project_.clips) {
        if (clip.track == core::TrackKind::Video) {
            videos.push_back(&clip);
        }
    }
    std::ranges::sort(videos, [](const core::Clip* left, const core::Clip* right) {
        return clipStart(*left) < clipStart(*right);
    });
    QVariantList result;
    result.reserve(static_cast<qsizetype>(videos.size()));
    for (const auto* clip : videos) {
        const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
        const auto name = source == project_.sources.end() ? tr("Ujęcie")
            : QString::fromStdWString(source->path.filename().wstring());
        result.append(QVariantMap{
            {QStringLiteral("clipId"), QString::fromStdString(clip->id)},
            {QStringLiteral("label"), tr("%1–%2 s · %3").arg(formatSeconds(clip->startUs),
                formatSeconds(core::clipEndUs(*clip)), name)}});
    }
    return result;
}

bool EditorController::pinCue(const QString& cueId, const QString& clipId)
{
    return applyCueEdit(core::pinCue(project_, cueId.toStdString(), clipId.toStdString()), true);
}

bool EditorController::unpinCue(const QString& cueId)
{
    return applyCueEdit(core::unpinCue(project_, cueId.toStdString()), true);
}

bool EditorController::applyCueEdit(core::CueEditResult result, bool selectResult, bool checkProjectSize)
{
    if (trimActive() || moveActive()) {
        setCueError(tr("Przed edycją napisów zakończ bieżącą operację na klipie."));
        return false;
    }
    if (!result.project) {
        setCueError(QString::fromStdString(result.error));
        return false;
    }
    QString error;
    if (checkProjectSize && !(error = checkEditSize(*result.project)).isEmpty()) {
        setCueError(std::move(error));
        return false;
    }
    const bool changed = apply(std::move(*result.project), &error);
    setCueError(std::move(error));
    if (changed && selectResult) {
        selectCue(QString::fromStdString(result.cueId));
    }
    return changed;
}

bool EditorController::addCueAtCursor()
{
    return applyCueEdit(core::addCue(project_, std::max<qint64>(0, cursorTimeUs_)), true, true);
}

QVariantList EditorController::transcriptionDraft() const
{
    QVariantList draft;
    draft.reserve(static_cast<qsizetype>(transcriptionCues_.size()));
    for (const auto& cue : transcriptionCues_) {
        draft.push_back(QVariantMap{
            {QStringLiteral("text"), QString::fromStdString(cue.text)},
            {QStringLiteral("startUs"), static_cast<qint64>(cue.startUs)},
            {QStringLiteral("endUs"), static_cast<qint64>(cue.endUs)},
        });
    }
    return draft;
}

QVariantList EditorController::silenceRanges() const
{
    QVariantList ranges;
    ranges.reserve(static_cast<qsizetype>(silenceRanges_.size()));
    for (const auto& range : silenceRanges_) {
        ranges.push_back(QVariantMap{
            {QStringLiteral("startUs"), static_cast<qint64>(range.start.wholeUs)},
            {QStringLiteral("endUs"), static_cast<qint64>(range.end.wholeUs)}
        });
    }
    return ranges;
}

bool EditorController::setSilenceError(QString error)
{
    silenceError_ = std::move(error);
    emit silenceChanged();
    return false;
}

void EditorController::clearSilence(QString error)
{
    silenceWorker_.request_stop();
    silenceInput_.reset();
    silenceProgress_ = 0;
    const bool hadRanges = !silenceRanges_.empty();
    silenceRanges_.clear();
    if (hadRanges) {
        emit silenceRangesChanged();
    }
    setSilenceError(std::move(error));
}

void EditorController::stopSilenceWorker()
{
    if (silenceWorker_.joinable()) {
        silenceWorker_.request_stop();
        silenceWorker_.join();
    }
}

bool EditorController::silenceSourceMatches() const
{
    if (!silenceInput_ || silenceInput_->revision != documentRevision_) {
        return false;
    }
    const auto source = findSource(project_, silenceInput_->sourceId);
    if (source == project_.sources.end() || source->path != silenceInput_->path || !sourceUsable(*source)) {
        return false;
    }
    const auto expected = relink_->expected(*source);
    return !expected || !silenceInput_->stamp || expected == silenceInput_->stamp;
}

bool EditorController::detectSilence(const QString& clipId, double thresholdDb, int minimumMs, int paddingMs)
{
    if (detectingSilence_ || work_->stop.stop_requested()) {
        return false;
    }
    clearSilence();
    if (!std::isfinite(thresholdDb) || thresholdDb < -100 || thresholdDb > 0
        || minimumMs < 10 || minimumMs > 60'000 || paddingMs < 0 || paddingMs > 10'000) {
        return setSilenceError(tr("Ustaw próg od −100 do 0 dBFS, minimalny czas 10–60 000 ms i margines 0–10 000 ms."));
    }
    if (trimActive() || moveActive() || relinking() || srtBusy_ || trimPlaybackProject_) {
        return setSilenceError(tr("Przed wykrywaniem ciszy zakończ bieżącą operację."));
    }
    const auto target = core::silenceTarget(project_, clipId.toStdString());
    if (!target.audio || hasClipGroup()) {
        return setSilenceError(tr("Zaznacz ujęcie V1 z powiązanym dźwiękiem albo pojedynczy klip lektora lub muzyki."));
    }
    const auto sourceId = QString::fromStdString(target.audio->sourceId).toLower();
    const auto source = findSource(project_, sourceId);
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return setSilenceError(tr("Źródło dźwięku jest niedostępne lub trwa jego sprawdzanie."));
    }

    try {
        const auto duration = core::subtractPreciseTime(core::clipEndTime(*target.audio), clipStart(*target.audio));
        if (core::PreciseTimeUs{audio::maxSilenceDurationUs, {}} < duration) {
            return setSilenceError(tr("Wybierz klip z dźwiękiem o długości do 30 minut."));
        }
        auto input = *source;
        input.fileStamp = relink_->expected(input);
        silenceInput_ = ClipAnalysisInput{clipId.toStdString(), sourceId, input.path, input.fileStamp, documentRevision_};
        silenceWorker_ = std::jthread([this, profile = project_.profile, clip = *target.audio,
            input = std::move(input), paired = target.video != nullptr, thresholdDb, minimumMs, paddingMs]
            (std::stop_token stop) mutable {
            audio::SilenceAnalysisResult result;
            try {
                result = audio::analyzeSilence(profile, std::move(clip), std::move(input),
                    paired, thresholdDb, minimumMs, paddingMs, stop, [this, stop](int percent) {
                        QMetaObject::invokeMethod(this, [this, stop, percent] {
                            if (!stop.stop_requested() && detectingSilence_ && silenceInput_) {
                                silenceProgress_ = percent;
                                emit silenceChanged();
                            }
                        }, Qt::QueuedConnection);
                    });
            } catch (const std::exception& error) {
                result.error = QString::fromUtf8(error.what());
            }
            QMetaObject::invokeMethod(this, [this, stop, result = std::move(result)]() mutable {
                if (!silenceWorker_.joinable()) {
                    return;
                }
                silenceWorker_.join();
                detectingSilence_ = false;
                if (!silenceInput_ || work_->stop.stop_requested()) {
                    emit silenceChanged();
                    return;
                }
                if (stop.stop_requested()) {
                    clearSilence(tr("Anulowano wykrywanie ciszy."));
                    return;
                }
                if (!result.sourceStamp && !result.error.isEmpty()) {
                    clearSilence(std::move(result.error));
                    return;
                }
                silenceInput_->stamp = result.sourceStamp;
                if (!silenceSourceMatches() || !result.sourceStamp
                    || !media::checkSourceFile(silenceInput_->path, result.sourceStamp).stamp) {
                    clearSilence(tr("Projekt lub źródło dźwięku zmieniły się podczas analizy. Ponów analizę."));
                    return;
                }
                silenceProgress_ = 100;
                silenceError_ = std::move(result.error);
                silenceRanges_ = std::move(result.ranges);
                if (!silenceRanges_.empty()) {
                    emit silenceRangesChanged();
                }
                emit silenceChanged();
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        silenceInput_.reset();
        return setSilenceError(tr("Nie można uruchomić wykrywania ciszy. Ponów próbę."));
    }
    detectingSilence_ = true;
    pause();
    emit silenceChanged();
    return true;
}

void EditorController::cancelSilence()
{
    if (detectingSilence_) {
        silenceWorker_.request_stop();
    }
}

void EditorController::discardSilence()
{
    clearSilence();
}

bool EditorController::applySilenceCuts(const QVariantList& indices, bool closeGaps)
{
    if (detectingSilence_ || work_->stop.stop_requested() || silenceRanges_.empty()) {
        return false;
    }
    if (trimActive() || moveActive() || relinking() || srtBusy_ || trimPlaybackProject_) {
        return setSilenceError(tr("Zakończ bieżącą operację przed wycięciem ciszy."));
    }
    if (indices.isEmpty() || indices.size() > static_cast<qsizetype>(silenceRanges_.size())) {
        return setSilenceError(tr("Wybierz fragmenty ciszy do wycięcia."));
    }
    std::vector<bool> selected(silenceRanges_.size());
    for (const auto& item : indices) {
        switch (item.typeId()) {
        case QMetaType::Int:
        case QMetaType::UInt:
        case QMetaType::LongLong:
        case QMetaType::ULongLong:
        case QMetaType::Float:
        case QMetaType::Double:
            break;
        default:
            return setSilenceError(tr("Lista wybranych fragmentów jest nieprawidłowa."));
        }
        bool numeric = false;
        const auto index = item.toDouble(&numeric);
        if (!numeric || !std::isfinite(index) || index < 0 || index >= static_cast<double>(selected.size())
            || std::trunc(index) != index
            || selected[static_cast<std::size_t>(index)]) {
            return setSilenceError(tr("Lista wybranych fragmentów jest nieprawidłowa."));
        }
        selected[static_cast<std::size_t>(index)] = true;
    }
    std::vector<core::CueRange> ranges;
    for (std::size_t i = 0; i < selected.size(); ++i) {
        if (selected[i]) {
            ranges.push_back(silenceRanges_[i]);
        }
    }
    if (!silenceSourceMatches() || !silenceInput_->stamp) {
        clearSilence(tr("Projekt lub źródło dźwięku zmieniły się. Ponów analizę."));
        return false;
    }
    const auto file = media::checkSourceFile(silenceInput_->path, silenceInput_->stamp, true);
    if (!file.stamp) {
        clearSilence(tr("Źródło dźwięku zmieniło się lub jest niedostępne. Ponów analizę."));
        return false;
    }

    const auto target = core::silenceTarget(project_, silenceInput_->clipId);
    const auto source = findSource(project_, silenceInput_->sourceId);
    auto cut = core::cutSilence(project_, target, *source, ranges, closeGaps);
    if (!cut) {
        return setSilenceError(tr("Nie można wyciąć ciszy. %1").arg(QString::fromStdString(cut.error)));
    }
    const auto sizeError = checkEditSize(*cut.project);
    if (!sizeError.isEmpty()) {
        return setSilenceError(tr("Nie można wyciąć ciszy. %1").arg(sizeError));
    }
    const auto input = std::exchange(silenceInput_, std::nullopt);
    QString error;
    if (!apply(std::move(*cut.project), &error, core::Id{}, ranges.front().start.wholeUs)) {
        silenceInput_ = input;
        return setSilenceError(tr("Nie można wyciąć ciszy. %1").arg(error));
    }
    clearSilence();
    return true;
}

QVariantList EditorController::sceneCuts() const
{
    QVariantList cuts;
    cuts.reserve(static_cast<qsizetype>(sceneCuts_.size()));
    for (const auto& cut : sceneCuts_) {
        cuts.push_back(QVariantMap{
            {QStringLiteral("timeUs"), static_cast<qint64>(cut.time.wholeUs)},
            {QStringLiteral("score"), cut.score},
            {QStringLiteral("beforeImage"), cut.beforeImage},
            {QStringLiteral("afterImage"), cut.afterImage}
        });
    }
    return cuts;
}

bool EditorController::setSceneError(QString error)
{
    sceneError_ = std::move(error);
    emit sceneChanged();
    return false;
}

void EditorController::clearScenes(QString error)
{
    sceneWorker_.request_stop();
    sceneInput_.reset();
    sceneProgress_ = 0;
    const bool hadCuts = !sceneCuts_.empty();
    sceneCuts_.clear();
    if (hadCuts) {
        emit sceneCutsChanged();
    }
    setSceneError(std::move(error));
}

void EditorController::stopSceneWorker()
{
    if (sceneWorker_.joinable()) {
        sceneWorker_.request_stop();
        sceneWorker_.join();
    }
}

bool EditorController::sceneSourceMatches() const
{
    if (!sceneInput_ || sceneInput_->revision != documentRevision_) {
        return false;
    }
    const auto source = findSource(project_, sceneInput_->sourceId);
    if (source == project_.sources.end() || source->path != sceneInput_->path || !sourceUsable(*source)) {
        return false;
    }
    const auto expected = relink_->expected(*source);
    return !expected || !sceneInput_->stamp || expected == sceneInput_->stamp;
}

bool EditorController::detectScenes(const QString& clipId, int sensitivity, int minimumMs)
{
    if (detectingScenes_ || work_->stop.stop_requested()) {
        return false;
    }
    clearScenes();
    if (sensitivity < 1 || sensitivity > 100 || minimumMs < 1 || minimumMs > 60'000) {
        return setSceneError(tr("Ustaw czułość 1–100 i minimalny czas ujęcia 1–60 000 ms."));
    }
    if (trimActive() || moveActive() || relinking() || srtBusy_ || trimPlaybackProject_ || stabilizing_) {
        return setSceneError(tr("Zakończ bieżącą operację przed wykrywaniem scen."));
    }
    const auto id = clipId.toStdString();
    const auto clip = std::ranges::find_if(project_.clips, [&](const core::Clip& item) {
        return item.track == core::TrackKind::Video && core::detail::sameId(item.id, id);
    });
    if (clip == project_.clips.end() || clip->freezeFrame || hasClipGroup()) {
        return setSceneError(tr("Wybierz pojedyncze ujęcie filmowe na ścieżce V1."));
    }
    const auto sourceId = QString::fromStdString(clip->sourceId).toLower();
    const auto source = findSource(project_, sourceId);
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return setSceneError(tr("Źródło obrazu jest niedostępne lub trwa jego sprawdzanie."));
    }
    if (source->isStill) {
        return setSceneError(tr("Wybierz pojedyncze ujęcie filmowe na ścieżce V1."));
    }

    try {
        if (core::PreciseTimeUs{media::maxSceneDurationUs, {}}
            < core::subtractPreciseTime(core::clipEndTime(*clip), clipStart(*clip))) {
            return setSceneError(tr("Wybierz ujęcie o długości do 30 minut na osi projektu."));
        }
        auto sourceSnapshot = *source;
        sourceSnapshot.fileStamp = relink_->expected(*source);
        sceneInput_ = ClipAnalysisInput{clip->id, sourceId, sourceSnapshot.path,
            sourceSnapshot.fileStamp, documentRevision_};
        sceneWorker_ = std::jthread([this, clip = *clip, source = std::move(sourceSnapshot),
            fps = core::Rate(project_.profile.fpsNum, project_.profile.fpsDen), sensitivity, minimumMs]
            (std::stop_token stop) {
            media::SceneAnalysisResult result;
            QString error;
            try {
                result = media::analyzeScenes(clip, source, fps, sensitivity, minimumMs, stop, [this, stop](int percent) {
                    QMetaObject::invokeMethod(this, [this, stop, percent] {
                        if (!stop.stop_requested() && detectingScenes_ && sceneInput_) {
                            sceneProgress_ = percent;
                            emit sceneChanged();
                        }
                    }, Qt::QueuedConnection);
                });
            } catch (const std::exception& failure) {
                error = QString::fromUtf8(failure.what());
            }
            QMetaObject::invokeMethod(this, [this, stop, result = std::move(result), error = std::move(error)]() mutable {
                if (!sceneWorker_.joinable()) {
                    return;
                }
                sceneWorker_.join();
                detectingScenes_ = false;
                if (!sceneInput_ || work_->stop.stop_requested()) {
                    emit sceneChanged();
                    return;
                }
                if (stop.stop_requested()) {
                    clearScenes(tr("Anulowano wykrywanie scen."));
                    return;
                }
                if (!error.isEmpty()) {
                    clearScenes(std::move(error));
                    return;
                }
                sceneInput_->stamp = result.sourceStamp;
                if (!sceneSourceMatches() || !result.sourceStamp
                    || !media::checkSourceFile(sceneInput_->path, result.sourceStamp).stamp) {
                    clearScenes(tr("Projekt lub źródło obrazu zmieniły się podczas analizy. Ponów analizę."));
                    return;
                }
                sceneProgress_ = 100;
                sceneCuts_ = std::move(result.cuts);
                if (!sceneCuts_.empty()) {
                    emit sceneCutsChanged();
                }
                emit sceneChanged();
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        clearScenes(tr("Nie można uruchomić wykrywania scen. Ponów próbę."));
        return false;
    }
    detectingScenes_ = true;
    pause();
    emit sceneChanged();
    return true;
}

void EditorController::cancelScenes()
{
    if (detectingScenes_) {
        sceneWorker_.request_stop();
    }
}

void EditorController::discardScenes()
{
    clearScenes();
}

QString EditorController::trackingImage() const
{
    return trackingReference_ ? trackingReference_->image : QString{};
}

QVariantList EditorController::trackingPoints() const
{
    QVariantList list;
    list.reserve(static_cast<qsizetype>(trackingResult_.points.size()));
    for (const auto& point : trackingResult_.points) {
        list.append(QVariantMap{{QStringLiteral("timeUs"), qint64(point.timeUs)},
            {QStringLiteral("x"), point.x}, {QStringLiteral("y"), point.y},
            {QStringLiteral("confidence"), point.confidence}});
    }
    return list;
}

QVariantList EditorController::trackingPreview() const
{
    QVariantList list;
    list.reserve(static_cast<qsizetype>(trackingResult_.preview.size()));
    for (const auto& frame : trackingResult_.preview) {
        QVariantMap item{{QStringLiteral("timeUs"), qint64(frame.timeUs)},
            {QStringLiteral("image"), frame.image}, {QStringLiteral("matched"), frame.point.has_value()}};
        if (frame.point) {
            item.insert(QStringLiteral("x"), frame.point->x);
            item.insert(QStringLiteral("y"), frame.point->y);
            item.insert(QStringLiteral("confidence"), frame.point->confidence);
        }
        list.append(std::move(item));
    }
    return list;
}

bool EditorController::trackingTargetOverlaps(const core::Clip& clip) const
{
    if (trackingResult_.points.empty()) {
        return false;
    }
    const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
    const auto first = core::frameIndexAtOrAfter(clipStart(clip), fps);
    const auto pastLast = core::frameIndexAtOrAfter(core::clipEndTime(clip), fps);
    return first < pastLast && core::frameStartUs(first, fps) <= trackingResult_.points.back().timeUs
        && trackingResult_.points.front().timeUs <= core::frameStartUs(pastLast - 1, fps);
}

QString EditorController::trackingTargetIssue(const core::Clip& clip) const
{
    if (!clip.transformKeyframes.empty()) {
        return tr("Cel ma już klatki kluczowe transformacji. Wybierz inny cel.");
    }
    if (clip.stabilization.curve) {
        return tr("Cel ma aktywną stabilizację. Wybierz inny cel.");
    }
    const auto source = findSource(project_, QString::fromStdString(clip.sourceId));
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return tr("Plik celu jest niedostępny lub trwa jego sprawdzanie.");
    }
    if (!trackingTargetOverlaps(clip)) {
        return tr("Cel nie ma wspólnej klatki z potwierdzoną ścieżką obiektu.");
    }
    return {};
}

QVariantList EditorController::trackingTargets() const
{
    QVariantList list;
    if (!trackingInput_ || trackingResult_.points.empty()) {
        return list;
    }
    const auto append = [&](const core::Clip& clip, QString label) {
        list.append(QVariantMap{{QStringLiteral("clipId"), QString::fromStdString(clip.id)},
            {QStringLiteral("label"), std::move(label)}, {QStringLiteral("issue"), trackingTargetIssue(clip)}});
    };
    append(trackingInput_->clip, tr("V1 · Utrzymaj położenie obiektu"));
    for (std::size_t layer = 0; layer < project_.videoLayers.size(); ++layer) {
        for (const auto& clip : project_.videoLayers[layer]) {
            if (trackingTargetOverlaps(clip)) {
                const auto source = findSource(project_, QString::fromStdString(clip.sourceId));
                const auto name = source == project_.sources.end() ? QString{}
                    : QString::fromStdWString(source->path.filename().native());
                append(clip, tr("V%1 · Przypnij %2 (%3 s)").arg(int(layer) + 2).arg(name, formatSeconds(clip.startUs)));
            }
        }
    }
    return list;
}

bool EditorController::setTrackingError(QString error)
{
    trackingError_ = std::move(error);
    emit trackingChanged();
    return false;
}

void EditorController::clearTracking(QString error)
{
    trackingWorker_.request_stop();
    trackingInput_.reset();
    trackingReference_.reset();
    trackingResult_ = {};
    trackingProgress_ = 0;
    trackingError_ = std::move(error);
    emit trackingResultChanged();
    emit trackingChanged();
}

void EditorController::stopTrackingWorker()
{
    if (trackingWorker_.joinable()) {
        trackingWorker_.request_stop();
        trackingWorker_.join();
    }
}

bool EditorController::trackingSourceMatches() const
{
    if (!trackingInput_ || trackingRevision_ != documentRevision_) {
        return false;
    }
    const auto& input = trackingInput_->source;
    const auto source = findSource(project_, QString::fromStdString(input.id));
    if (source == project_.sources.end() || input.path != source->path || !sourceUsable(*source)) {
        return false;
    }
    const auto expected = relink_->expected(*source);
    const auto known = trackingReference_ ? std::optional{trackingReference_->stamp} : input.fileStamp;
    return !expected || !known || expected == known;
}

bool EditorController::prepareTracking(const QString& clipId)
{
    if (tracking_) {
        return setTrackingError(tr("Poczekaj na zakończenie bieżącej analizy."));
    }
    clearTracking();
    if (!canEditVideoLayers() || hasClipGroup() || srtBusy_ || stabilizing_) {
        return setTrackingError(tr("Zakończ bieżącą operację i wybierz pojedyncze ujęcie filmowe na ścieżce V1."));
    }
    const auto id = clipId.toStdString();
    const auto clip = std::ranges::find_if(project_.clips, [&](const core::Clip& item) {
        return item.track == core::TrackKind::Video && core::detail::sameId(item.id, id);
    });
    if (clip == project_.clips.end() || clip->freezeFrame) {
        return setTrackingError(tr("Wybierz pojedyncze ruchome ujęcie na ścieżce V1."));
    }
    if (const auto lane = std::ranges::find(project_.tracks, core::TrackKind::Video, &core::Track::kind);
        lane != project_.tracks.end() && lane->muted) {
        return setTrackingError(tr("Włącz widoczność ścieżki V1 przed rozpoczęciem śledzenia."));
    }
    if (clip->stabilization.curve || clip->backgroundRemoval.active()) {
        return setTrackingError(tr("Śledzenie V1 wymaga ujęcia bez stabilizacji i usuwania tła."));
    }
    if (std::ranges::any_of(project_.videoTransitions, [&](const core::VideoTransition& transition) {
        return core::detail::sameId(transition.fromId, id) || core::detail::sameId(transition.toId, id);
    })) {
        return setTrackingError(tr("Śledzenie nie obsługuje ujęć V1 połączonych przejściem."));
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return setTrackingError(tr("Źródło obrazu jest niedostępne lub trwa jego sprawdzanie."));
    }
    if (source->isStill) {
        return setTrackingError(tr("Śledzenie wymaga ruchomego ujęcia na ścieżce V1."));
    }
    auto snapshot = *source;
    snapshot.availability = availabilityOf(*source);
    snapshot.fileStamp = relink_->expected(*source);
    auto profile = project_.profile;
    profile.fit = clip->fitOverride.value_or(profile.fit);
    trackingInput_ = media::TrackingInput{*clip, std::move(snapshot), profile};
    trackingRevision_ = documentRevision_;
    return startTrackingWork({});
}

bool EditorController::trackObject(const QString& clipId, double x, double y, double width, double height)
{
    if (tracking_) {
        return setTrackingError(tr("Poczekaj na zakończenie bieżącej analizy."));
    }
    if (!trackingReference_ || !trackingSourceMatches()
        || !core::detail::sameId(trackingInput_->clip.id, clipId.toStdString())) {
        clearTracking(tr("Przygotuj aktualną pierwszą klatkę wybranego ujęcia."));
        return false;
    }
    if (!canEditVideoLayers() || hasClipGroup() || srtBusy_ || stabilizing_) {
        return setTrackingError(tr("Zakończ bieżącą operację przed analizą obiektu."));
    }
    const media::TrackingRegion region{x, y, width, height};
    if (!region.isValid()) {
        return setTrackingError(tr("Zaznacz prostokąt wewnątrz klatki."));
    }
    return startTrackingWork(region);
}

bool EditorController::startTrackingWork(std::optional<media::TrackingRegion> region)
{
    trackingResult_ = {};
    trackingProgress_ = 0;
    trackingError_.clear();
    try {
        auto input = *trackingInput_;
        auto reference = trackingReference_;
        if (reference) {
            input.source.fileStamp = reference->stamp;
        }
        trackingWorker_ = std::jthread([this, input = std::move(input), reference = std::move(reference), region]
                                     (std::stop_token stop) {
            std::optional<media::TrackingReference> prepared;
            media::TrackingResult result;
            QString error;
            try {
                if (region) {
                    result = media::analyzeObjectTracking(input, *reference, *region, stop, [this, stop](int percent) {
                        QMetaObject::invokeMethod(this, [this, stop, percent] {
                            if (!stop.stop_requested() && tracking_) {
                                trackingProgress_ = percent;
                                emit trackingChanged();
                            }
                        }, Qt::QueuedConnection);
                    });
                } else {
                    prepared = media::prepareTrackingReference(input, stop);
                }
            } catch (const std::exception& failure) {
                error = QString::fromUtf8(failure.what());
            }
            QMetaObject::invokeMethod(this, [this, stop, prepared = std::move(prepared), result = std::move(result),
                                           error = std::move(error)]() mutable {
                if (!trackingWorker_.joinable()) {
                    return;
                }
                trackingWorker_.join();
                tracking_ = false;
                if (!trackingInput_ || work_->stop.stop_requested()) {
                    emit trackingChanged();
                } else if (!trackingSourceMatches()) {
                    clearTracking(tr("Projekt lub źródło zmieniły się podczas śledzenia. Przygotuj analizę ponownie."));
                } else if (stop.stop_requested()) {
                    trackingProgress_ = 0;
                    setTrackingError(tr("Anulowano śledzenie."));
                } else if (!error.isEmpty()) {
                    trackingProgress_ = 0;
                    setTrackingError(std::move(error));
                } else {
                    if (prepared) {
                        prepared->sourceLease.reset();
                        trackingReference_ = std::move(prepared);
                        if (!trackingSourceMatches()) {
                            clearTracking(tr("Źródło zmieniło się podczas wczytywania klatki. Przygotuj analizę ponownie."));
                            return;
                        }
                    } else {
                        result.sourceLease.reset();
                        trackingProgress_ = 100;
                        trackingResult_ = std::move(result);
                    }
                    emit trackingResultChanged();
                    emit trackingChanged();
                }
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        emit trackingResultChanged();
        return setTrackingError(tr("Nie można uruchomić śledzenia. Ponów próbę."));
    }
    tracking_ = true;
    pause();
    emit trackingResultChanged();
    emit trackingChanged();
    return true;
}

void EditorController::cancelTracking()
{
    if (tracking_) {
        trackingWorker_.request_stop();
        setTrackingError(tr("Anulowanie śledzenia…"));
    }
}

void EditorController::discardTracking()
{
    clearTracking();
}

bool EditorController::applyTracking(const QString& targetClipId)
{
    if (tracking_ || trackingResult_.points.empty()) {
        return setTrackingError(tr("Zakończ analizę i przejrzyj ścieżkę obiektu."));
    }
    if (!canEditVideoLayers() || hasClipGroup() || srtBusy_ || stabilizing_) {
        return setTrackingError(tr("Zakończ bieżącą operację przed zastosowaniem śledzenia."));
    }
    if (!trackingReference_ || !trackingSourceMatches()) {
        clearTracking(tr("Projekt lub źródło zmieniły się. Przeprowadź śledzenie ponownie."));
        return false;
    }
    try {
        const auto id = targetClipId.toStdString();
        const auto* target = transformClip(project_, id);
        const bool self = core::detail::sameId(id, trackingInput_->clip.id);
        if (!target || (!self && !videoLayerIndex(project_, id))) {
            return setTrackingError(tr("Wybierz śledzone ujęcie V1 albo istniejącą nakładkę V2 lub V3."));
        }
        if (auto issue = trackingTargetIssue(*target); !issue.isEmpty()) {
            return setTrackingError(std::move(issue));
        }
        const auto file = media::checkSourceFile(trackingInput_->source.path, trackingReference_->stamp, true);
        if (!file.lease) {
            clearTracking(tr("Źródło obrazu zmieniło się lub jest niedostępne. Przeprowadź śledzenie ponownie."));
            return false;
        }
        media::SourceFile targetFile;
        if (!self) {
            const auto source = findSource(project_, QString::fromStdString(target->sourceId));
            targetFile = media::checkSourceFile(source->path, relink_->expected(*source), true);
            if (!targetFile.lease) {
                return setTrackingError(tr("Plik nakładki zmienił się lub jest niedostępny. Sprawdź źródło celu."));
            }
        }
        auto keys = render::makeTrackingKeyframes(trackingResult_, trackingInput_->profile,
            trackingInput_->clip, *target, self);
        const auto time = target->startUs + keys.points().front().offsetUs;
        auto candidate = project_;
        transformClip(candidate, id)->transformKeyframes = std::move(keys);
        if (auto error = checkEditSize(candidate); !error.isEmpty()) {
            return setTrackingError(std::move(error));
        }
        QString error;
        auto input = std::exchange(trackingInput_, std::nullopt);
        if (!apply(std::move(candidate), &error, {}, time)) {
            trackingInput_ = std::move(input);
            return setTrackingError(tr("Nie można zastosować śledzenia. %1").arg(error));
        }
        discardTracking();
        showFilm();
        return true;
    } catch (const std::exception& failure) {
        if (!trackingInput_) {
            clearTracking();
        }
        return setTrackingError(QString::fromUtf8(failure.what()));
    }
}

bool EditorController::setVerticalError(QString error)
{
    verticalError_ = std::move(error);
    emit verticalChanged();
    return false;
}

void EditorController::clearVertical(QString error)
{
    verticalWorker_.request_stop();
    verticalInput_.reset();
    verticalKeys_ = {};
    verticalPreview_.clear();
    verticalProgress_ = 0;
    verticalError_ = std::move(error);
    emit verticalPreviewChanged();
    emit verticalChanged();
}

void EditorController::stopVerticalWorker()
{
    if (verticalWorker_.joinable()) {
        verticalWorker_.request_stop();
        verticalWorker_.join();
    }
}

bool EditorController::verticalSourceMatches(const core::SourceFileStamp& stamp) const
{
    if (!verticalInput_ || verticalInput_->file.revision != documentRevision_) {
        return false;
    }
    const auto& input = verticalInput_->file;
    const auto source = findSource(project_, input.sourceId);
    if (source == project_.sources.end() || source->path != input.path || !sourceUsable(*source)) {
        return false;
    }
    const auto expected = relink_->expected(*source);
    return !expected || *expected == stamp;
}

bool EditorController::analyzeVertical(const QString& clipId, int width, bool automatic)
{
    if (analyzingVertical_) {
        return setVerticalError(tr("Poczekaj na zakończenie analizy kadru."));
    }
    clearVertical();
    if (width != 720 && width != 1080 && width != 2160) {
        return setVerticalError(tr("Wybierz rozmiar pionowego kadru 9:16."));
    }
    if (!canEditVideoLayers() || srtBusy_ || stabilizing_) {
        return setVerticalError(tr("Zakończ bieżącą operację przed analizą kadru."));
    }
    const auto id = clipId.toStdString();
    const auto clip = std::ranges::find_if(project_.clips, [&](const core::Clip& item) {
        return item.track == core::TrackKind::Video && core::detail::sameId(item.id, id);
    });
    if (clip == project_.clips.end() || clip->freezeFrame || hasClipGroup() || !selectedVideoLayerClipId_.isEmpty()
        || (!selectedClipId_.isEmpty() && !core::detail::sameId(selectedClipId_.toStdString(), id))) {
        return setVerticalError(tr("Wybierz pojedyncze ruchome ujęcie na ścieżce V1."));
    }
    if (const auto lane = std::ranges::find(project_.tracks, core::TrackKind::Video, &core::Track::kind);
        lane != project_.tracks.end() && lane->muted) {
        return setVerticalError(tr("Włącz widoczność ścieżki V1 przed analizą kadru."));
    }
    if (!clip->transformKeyframes.empty() || clip->videoTransform != core::VideoTransform{}) {
        return setVerticalError(tr("Ujęcie ma już transformację lub klucze. Wybierz ujęcie bez tych ustawień."));
    }
    if (clip->stabilization.curve || clip->backgroundRemoval.active()) {
        return setVerticalError(tr("Wybierz ujęcie bez stabilizacji i usuwania tła."));
    }
    if (std::ranges::any_of(project_.videoTransitions, [&](const core::VideoTransition& transition) {
        return core::detail::sameId(transition.fromId, id) || core::detail::sameId(transition.toId, id);
    })) {
        return setVerticalError(tr("Kadrowanie nie obsługuje ujęć V1 połączonych przejściem."));
    }
    const auto sourceId = QString::fromStdString(clip->sourceId);
    const auto source = findSource(project_, sourceId);
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return setVerticalError(tr("Źródło obrazu jest niedostępne lub trwa jego sprawdzanie."));
    }
    if (source->isStill) {
        return setVerticalError(tr("Wybierz ruchome ujęcie na ścieżce V1."));
    }

    try {
        auto snapshot = *source;
        snapshot.availability = availabilityOf(*source);
        snapshot.fileStamp = relink_->expected(*source);
        auto profile = project_.profile;
        profile.width = width;
        profile.height = width / 9 * 16;
        profile.automaticFormat = false;
        verticalInput_ = VerticalInput{{clip->id, sourceId, source->path, snapshot.fileStamp, documentRevision_},
                                       profile, selectedClipId_};
        verticalWorker_ = std::jthread([this, clip = *clip, source = std::move(snapshot), profile, automatic]
                                      (std::stop_token stop) {
            media::VerticalResult result;
            QString error;
            try {
                result = media::analyzeVerticalReframe(clip, source, profile, automatic, stop, [this, stop](int percent) {
                    QMetaObject::invokeMethod(this, [this, stop, percent] {
                        if (!stop.stop_requested() && analyzingVertical_ && verticalInput_) {
                            verticalProgress_ = percent;
                            emit verticalChanged();
                        }
                    }, Qt::QueuedConnection);
                });
            } catch (const std::exception& failure) {
                error = QString::fromUtf8(failure.what());
            }
            QMetaObject::invokeMethod(this, [this, stop, result = std::move(result), error = std::move(error)]() mutable {
                if (!verticalWorker_.joinable()) {
                    return;
                }
                verticalWorker_.join();
                analyzingVertical_ = false;
                if (!verticalInput_ || work_->stop.stop_requested()) {
                    emit verticalChanged();
                    return;
                }
                if (stop.stop_requested()) {
                    clearVertical(tr("Anulowano analizę kadru."));
                    return;
                }
                if (!error.isEmpty()) {
                    clearVertical(std::move(error));
                    return;
                }
                if (!result.stamp || !verticalSourceMatches(*result.stamp)
                    || !media::checkSourceFile(verticalInput_->file.path, result.stamp).stamp) {
                    clearVertical(tr("Projekt lub źródło zmieniły się podczas analizy. Ponów analizę."));
                    return;
                }
                verticalInput_->file.stamp = result.stamp;
                verticalKeys_ = std::move(result.keys);
                verticalPreview_.reserve(result.preview.size());
                for (auto& frame : result.preview) {
                    verticalPreview_.append(QVariantMap{
                        {QStringLiteral("timeUs"), QVariant::fromValue(static_cast<qint64>(frame.timeUs))},
                        {QStringLiteral("image"), std::move(frame.image)},
                        {QStringLiteral("x"), frame.x},
                        {QStringLiteral("y"), frame.y}});
                }
                verticalProgress_ = 100;
                emit verticalPreviewChanged();
                emit verticalChanged();
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        clearVertical(tr("Nie można uruchomić analizy kadru. Ponów próbę."));
        return false;
    }
    analyzingVertical_ = true;
    pause();
    emit verticalChanged();
    return true;
}

void EditorController::cancelVertical()
{
    if (analyzingVertical_ && verticalInput_) {
        verticalWorker_.request_stop();
        setVerticalError(tr("Anulowanie analizy kadru…"));
    }
}

void EditorController::discardVertical()
{
    clearVertical();
}

bool EditorController::applyVertical()
{
    if (analyzingVertical_ || !verticalInput_ || verticalKeys_.empty() || verticalPreview_.isEmpty()) {
        return setVerticalError(tr("Najpierw przeprowadź analizę i przejrzyj proponowany kadr."));
    }
    if (!canEditVideoLayers() || srtBusy_ || stabilizing_) {
        return setVerticalError(tr("Zakończ bieżącą operację przed zastosowaniem kadru."));
    }
    if (hasClipGroup() || !selectedVideoLayerClipId_.isEmpty() || selectedClipId_ != verticalInput_->selection) {
        clearVertical(tr("Zaznaczenie ujęcia zmieniło się. Ponów analizę."));
        return false;
    }
    const auto& input = verticalInput_->file;
    if (!input.stamp || !verticalSourceMatches(*input.stamp)) {
        clearVertical(tr("Projekt lub źródło obrazu zmieniły się. Ponów analizę."));
        return false;
    }
    try {
        const auto file = media::checkSourceFile(input.path, input.stamp, true);
        if (!file.lease) {
            clearVertical(tr("Źródło obrazu zmieniło się lub jest niedostępne. Ponów analizę."));
            return false;
        }
        auto candidate = project_;
        const auto clip = std::ranges::find_if(candidate.clips, [&](const core::Clip& item) {
            return item.track == core::TrackKind::Video && core::detail::sameId(item.id, input.clipId);
        });
        if (clip == candidate.clips.end() || !clip->transformKeyframes.empty()
            || clip->videoTransform != core::VideoTransform{}) {
            clearVertical(tr("Ujęcie zmieniło się. Ponów analizę kadru."));
            return false;
        }
        candidate.profile = verticalInput_->profile;
        clip->fitOverride = core::Fit::Contain;
        clip->transformKeyframes = verticalKeys_;
        if (auto error = checkEditSize(candidate); !error.isEmpty()) {
            return setVerticalError(std::move(error));
        }
        QString error;
        auto snapshot = std::exchange(verticalInput_, std::nullopt);
        if (!apply(std::move(candidate), &error)) {
            verticalInput_ = std::move(snapshot);
            return setVerticalError(tr("Nie można zastosować kadru. %1").arg(error));
        }
        discardVertical();
        return true;
    } catch (const std::exception& failure) {
        clearVertical(QString::fromUtf8(failure.what()));
        return false;
    }
}

bool EditorController::applySceneCuts(const QVariantList& indices)
{
    if (detectingScenes_ || work_->stop.stop_requested() || sceneCuts_.empty()) {
        return false;
    }
    if (trimActive() || moveActive() || relinking() || srtBusy_ || trimPlaybackProject_ || stabilizing_) {
        return setSceneError(tr("Zakończ bieżącą operację przed podziałem ujęcia."));
    }
    if (indices.isEmpty() || indices.size() > static_cast<qsizetype>(sceneCuts_.size())) {
        return setSceneError(tr("Wybierz granice scen do podziału."));
    }
    std::vector<bool> selected(sceneCuts_.size());
    for (const auto& value : indices) {
        switch (value.typeId()) {
        case QMetaType::Int:
        case QMetaType::UInt:
        case QMetaType::LongLong:
        case QMetaType::ULongLong:
        case QMetaType::Float:
        case QMetaType::Double:
            break;
        default:
            return setSceneError(tr("Lista wybranych granic scen jest nieprawidłowa."));
        }
        bool numeric = false;
        const auto index = value.toDouble(&numeric);
        if (!numeric || !std::isfinite(index) || index < 0 || index >= static_cast<double>(selected.size())
            || std::trunc(index) != index || selected[static_cast<std::size_t>(index)]) {
            return setSceneError(tr("Lista wybranych granic scen jest nieprawidłowa."));
        }
        selected[static_cast<std::size_t>(index)] = true;
    }
    std::vector<core::PreciseTimeUs> cuts;
    cuts.reserve(indices.size());
    for (std::size_t index = 0; index < selected.size(); ++index) {
        if (selected[index]) {
            cuts.push_back(sceneCuts_[index].time);
        }
    }
    if (!sceneSourceMatches() || !sceneInput_->stamp) {
        clearScenes(tr("Projekt lub źródło obrazu zmieniły się. Ponów analizę."));
        return false;
    }
    const auto file = media::checkSourceFile(sceneInput_->path, sceneInput_->stamp, true);
    if (!file.lease || !file.stamp) {
        clearScenes(tr("Źródło obrazu zmieniło się lub jest niedostępne. Ponów analizę."));
        return false;
    }

    try {
        auto split = core::splitClipAtTimes(project_, sceneInput_->clipId, cuts);
        if (!split.project) {
            return setSceneError(QString::fromStdString(split.error));
        }
        const auto sizeError = checkEditSize(*split.project);
        if (!sizeError.isEmpty()) {
            return setSceneError(sizeError);
        }
        const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
        const auto firstSceneFrame = core::frameIndexAtOrAfter(cuts.front(), fps);
        const auto frameTime = core::frameStartUs(firstSceneFrame, fps);
        auto input = std::exchange(sceneInput_, std::nullopt);
        QString error;
        if (!apply(std::move(*split.project), &error, split.rightVideoClipId, frameTime)) {
            sceneInput_ = std::move(input);
            return setSceneError(tr("Nie można podzielić ujęcia. %1").arg(error));
        }
        clearScenes();
        showFilm();
        return true;
    } catch (const std::exception& error) {
        auto message = tr("Nie można podzielić ujęcia. %1").arg(QString::fromUtf8(error.what()));
        if (sceneInput_) {
            return setSceneError(std::move(message));
        }
        clearScenes(std::move(message));
        return false;
    }
}

bool EditorController::setTranscriptionError(QString error)
{
    transcriptionError_ = std::move(error);
    emit transcriptionChanged();
    return false;
}

void EditorController::clearTranscription(QString error)
{
    transcriptionWorker_.request_stop();
    transcriptionInput_.reset();
    transcriptionCues_.clear();
    transcriptionProgress_ = 0;
    setTranscriptionError(std::move(error));
}

void EditorController::stopTranscriptionWorker()
{
    if (transcriptionWorker_.joinable()) {
        transcriptionWorker_.request_stop();
        transcriptionWorker_.join();
    }
}

bool EditorController::transcriptionSourceMatches() const
{
    if (!transcriptionInput_ || transcriptionInput_->revision != documentRevision_) {
        return false;
    }
    const auto source = findSource(project_, transcriptionInput_->sourceId);
    if (source == project_.sources.end() || source->path != transcriptionInput_->path || !sourceUsable(*source)) {
        return false;
    }
    const auto expected = relink_->expected(*source);
    return !expected || !transcriptionInput_->stamp || expected == transcriptionInput_->stamp;
}

bool EditorController::transcribeClip(const QString& clipId)
{
    if (transcribing_ || work_->stop.stop_requested()) {
        return false;
    }
    transcriptionInput_.reset();
    transcriptionCues_.clear();
    transcriptionProgress_ = 0;
    if (trimActive() || moveActive() || relinking() || srtBusy_ || trimPlaybackProject_) {
        return setTranscriptionError(tr("Przed rozpoznawaniem mowy zakończ bieżącą operację."));
    }
    if (hasClipGroup() || clipId.isEmpty()) {
        return setTranscriptionError(tr("Wybierz pojedynczy klip dźwiękowy lub ujęcie V1 z powiązanym dźwiękiem."));
    }
    const auto* clip = clipAudio(project_, clipId);
    if (!clip) {
        return setTranscriptionError(tr("Wybrany klip nie ma powiązanego dźwięku. Wybierz klip dźwiękowy na osi czasu."));
    }
    const auto sourceId = QString::fromStdString(clip->sourceId).toLower();
    const auto source = findSource(project_, sourceId);
    if (relink_->pending.contains(sourceId)) {
        return setTranscriptionError(tr("Trwa sprawdzanie źródła dźwięku. Spróbuj ponownie za chwilę."));
    }
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return setTranscriptionError(tr("Źródło dźwięku jest niedostępne. Sprawdź plik źródłowy."));
    }
    const auto inputDuration = core::subtractPreciseTime(core::clipEndTime(*clip), clipStart(*clip));
    if (core::PreciseTimeUs{audio::maxTranscriptionDurationUs, {}} < inputDuration) {
        return setTranscriptionError(tr("Wybierz klip z dźwiękiem o długości do 30 minut."));
    }

    try {
        auto input = *source;
        input.fileStamp = relink_->expected(input);
        const auto runtime = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("whisper"));
        transcriptionInput_ = TranscriptionInput{sourceId, input.path, input.fileStamp, documentRevision_};
        transcriptionWorker_ = std::jthread([this, profile = project_.profile, clip = *clip,
            input = std::move(input), runtime](std::stop_token stop) mutable {
            audio::TranscriptionResult result;
            try {
                result = audio::transcribeAudio(profile, std::move(clip), std::move(input), runtime, stop,
                    [this, stop](int percent) {
                        QMetaObject::invokeMethod(this, [this, stop, percent] {
                            if (!stop.stop_requested() && transcribing_ && transcriptionInput_) {
                                transcriptionProgress_ = percent;
                                emit transcriptionChanged();
                            }
                        }, Qt::QueuedConnection);
                    });
            } catch (const std::exception& failure) {
                result.error = QString::fromUtf8(failure.what());
            }
            QMetaObject::invokeMethod(this, [this, stop, result = std::move(result)]() mutable {
                if (!transcriptionWorker_.joinable()) {
                    return;
                }
                transcriptionWorker_.join();
                transcribing_ = false;
                if (!transcriptionInput_ || work_->stop.stop_requested()) {
                    emit transcriptionChanged();
                    return;
                }
                if (stop.stop_requested()) {
                    clearTranscription(tr("Anulowano rozpoznawanie mowy."));
                    return;
                }
                if (!result.error.isEmpty()) {
                    clearTranscription(std::move(result.error));
                    return;
                }
                transcriptionInput_->stamp = result.sourceStamp;
                if (!transcriptionSourceMatches() || !result.sourceStamp
                    || !media::checkSourceFile(transcriptionInput_->path, result.sourceStamp).stamp) {
                    clearTranscription(tr("Źródło dźwięku zmieniło się podczas analizy. Ponów rozpoznawanie."));
                    return;
                }
                transcriptionCues_ = std::move(result.cues);
                transcriptionProgress_ = 100;
                emit transcriptionChanged();
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        transcriptionInput_.reset();
        return setTranscriptionError(tr("Nie można uruchomić rozpoznawania mowy. Ponów próbę."));
    }
    transcribing_ = true;
    transcriptionError_.clear();
    pause();
    emit transcriptionChanged();
    return true;
}

void EditorController::cancelTranscription()
{
    if (transcribing_) {
        transcriptionWorker_.request_stop();
    }
}

void EditorController::discardTranscription()
{
    if (transcriptionInput_ || !transcriptionError_.isEmpty()) {
        clearTranscription();
    }
}

bool EditorController::acceptTranscription()
{
    if (transcribing_ || transcriptionCues_.empty() || work_->stop.stop_requested()) {
        return false;
    }
    if (trimActive() || moveActive() || relinking() || srtBusy_) {
        return setTranscriptionError(tr("Zakończ bieżącą operację przed dodaniem napisów."));
    }
    if (!transcriptionSourceMatches() || !transcriptionInput_->stamp) {
        clearTranscription(tr("Projekt lub źródło dźwięku zmieniły się. Ponów rozpoznawanie."));
        return false;
    }
    const auto source = media::checkSourceFile(transcriptionInput_->path, transcriptionInput_->stamp, true);
    if (!source.stamp) {
        clearTranscription(tr("Źródło dźwięku zmieniło się lub jest niedostępne. Ponów rozpoznawanie."));
        return false;
    }

    // Wynik jest uporządkowany i rozłączny. Porównuj z widoczną częścią każdego
    // istniejącego Cue, uwzględniając kotwice i ułamkowe granice.
    for (const auto& existing : project_.cues) {
        if (const auto range = core::visibleCueRange(project_, existing)) {
            const auto next = std::ranges::upper_bound(transcriptionCues_, range->start,
                std::less<core::PreciseTimeUs>{},
                [](const core::Cue& cue) { return core::PreciseTimeUs{cue.endUs, {}}; });
            if (next != transcriptionCues_.end() && core::PreciseTimeUs{next->startUs, {}} < range->end) {
                return setTranscriptionError(tr("Rozpoznane napisy nakładają się na istniejący napis od %1 s. "
                    "Odrzuć wynik lub zmień zakres istniejącego napisu i ponów rozpoznawanie.")
                    .arg(formatSeconds(range->start.wholeUs)));
            }
        }
    }

    auto candidate = project_;
    candidate.cues.insert(candidate.cues.end(), transcriptionCues_.begin(), transcriptionCues_.end());
    if (const auto error = checkEditSize(candidate); !error.isEmpty()) {
        return setTranscriptionError(tr("Nie można dodać rozpoznanych napisów. %1").arg(error));
    }
    const auto id = QString::fromStdString(transcriptionCues_.front().id);
    auto pending = std::exchange(transcriptionInput_, std::nullopt);
    auto draft = std::move(transcriptionCues_);
    QString error;
    if (!apply(std::move(candidate), &error)) {
        transcriptionInput_ = std::move(pending);
        transcriptionCues_ = std::move(draft);
        return setTranscriptionError(tr("Nie można dodać rozpoznanych napisów. %1").arg(error));
    }
    clearTranscription();
    selectCue(id);
    return true;
}

bool EditorController::importSrt(const QUrl& file)
{
    if (srtBusy_ || work_->stop.stop_requested()) {
        return false;
    }
    const auto path = media::localSourcePath(file);
    if (!path) {
        setSrtStatus(false, tr("Wybierz lokalny plik SRT do importu."));
        return false;
    }
    if (trimActive() || moveActive()) {
        setSrtStatus(false, tr("Zakończ bieżącą operację na klipie przed importem SRT."));
        return false;
    }
    try {
        srtWorker_ = std::jthread([this, path = *path, revision = documentRevision_](std::stop_token stop) {
            storage::SrtReadResult result;
            try {
                result = storage::Srt::read(path, stop);
            } catch (const std::exception& error) {
                result.error = tr("Nie można wczytać pliku SRT. %1").arg(QString::fromUtf8(error.what()));
            }
            QMetaObject::invokeMethod(this, [this, revision, stop, result = std::move(result)]() mutable {
                srtWorker_.join();
                if (stop.stop_requested()) {
                    setSrtStatus(false, tr("Anulowano import SRT."));
                    return;
                }
                if (!result) {
                    setSrtStatus(false, tr("Import SRT: %1").arg(result.error));
                    return;
                }
                if (revision != documentRevision_ || trimActive() || moveActive()) {
                    setSrtStatus(false, tr("Projekt zmienił się podczas odczytu. Ponów import SRT."));
                    return;
                }
                if (result.cues.empty()) {
                    setSrtStatus(false, tr("Plik SRT nie zawiera napisów."));
                    return;
                }
                const auto count = static_cast<qsizetype>(result.cues.size());
                const auto firstId = result.cues.front().id;
                auto candidate = project_;
                candidate.cues.insert(candidate.cues.end(), std::make_move_iterator(result.cues.begin()),
                                      std::make_move_iterator(result.cues.end()));
                if (applyCueEdit({std::move(candidate), firstId, {}}, true, true)) {
                    setSrtStatus(false, tr("Zaimportowano napisy z SRT (%1).").arg(count));
                } else {
                    setSrtStatus(false, tr("Nie można dodać napisów z SRT. %1").arg(cueError_));
                }
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        setSrtStatus(false, tr("Nie można uruchomić importu SRT. Ponów próbę."));
        return false;
    }
    setSrtStatus(true, tr("Wczytywanie pliku SRT…"));
    return true;
}

bool EditorController::saveSrt(const QUrl& file, const QUrl& projectFile, const QUrl& recoveryFile)
{
    if (srtBusy_ || work_->stop.stop_requested()) {
        return false;
    }
    const auto path = media::localSourcePath(file);
    if (!path || !file.fileName().endsWith(QStringLiteral(".srt"), Qt::CaseInsensitive)) {
        setSrtStatus(false, tr("Wybierz nową nazwę pliku z rozszerzeniem .srt na lokalnym dysku."));
        return false;
    }
    const auto projectPath = media::localSourcePath(projectFile);
    const auto recoveryPath = media::localSourcePath(recoveryFile);
    if ((!projectFile.isEmpty() && !projectPath) || (!recoveryFile.isEmpty() && !recoveryPath)) {
        setSrtStatus(false, tr("Nie można zabezpieczyć ścieżki projektu lub pliku odzyskiwania."));
        return false;
    }
    try {
        srtWorker_ = std::jthread([this, snapshot = project_, path = *path,
                                  projectPath, recoveryPath](std::stop_token stop) {
            QString message;
            try {
                std::vector<std::filesystem::path> paths;
                if (projectPath) {
                    paths.push_back(*projectPath);
                }
                if (recoveryPath
                    && QFileInfo::exists(QString::fromStdWString(recoveryPath->parent_path().native()))) {
                    paths.push_back(*recoveryPath);
                }
                storage::Srt::save(snapshot, path, paths, {}, stop);
                message = tr("Zapisano napisy w pliku „%1”.").arg(QString::fromStdWString(path.filename().native()));
            } catch (const exporting::OutputError& error) {
                message = tr("Nie można zapisać SRT. %1").arg(QString::fromUtf8(error.what()));
            } catch (const std::exception& error) {
                message = stop.stop_requested() ? tr("Anulowano zapis SRT.")
                    : tr("Nie można zapisać SRT. %1").arg(QString::fromUtf8(error.what()));
            }
            QMetaObject::invokeMethod(this, [this, message = std::move(message)]() mutable {
                srtWorker_.join();
                setSrtStatus(false, std::move(message));
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        setSrtStatus(false, tr("Nie można uruchomić zapisu SRT. Ponów próbę."));
        return false;
    }
    setSrtStatus(true, tr("Zapisywanie pliku SRT…"));
    return true;
}

void EditorController::cancelSrt()
{
    if (srtBusy_ && srtWorker_.request_stop()) {
        setSrtStatus(true, tr("Anulowanie operacji SRT…"));
    }
}

void EditorController::setSrtStatus(bool busy, QString message)
{
    srtBusy_ = busy;
    srtMessage_ = std::move(message);
    emit srtChanged();
}

QVariantMap EditorController::cueDraftAtCursor() const
{
    const auto start = std::max<qint64>(0, cursorTimeUs_);
    const auto duration = std::min<qint64>(core::defaultCueDurationUs,
                                          std::numeric_limits<qint64>::max() - start);
    return {{QStringLiteral("startSeconds"), formatSeconds(start)},
            {QStringLiteral("endSeconds"), formatSeconds(start + duration)}};
}

bool EditorController::addCue(const QString& text, const QString& startSeconds, const QString& endSeconds)
{
    return saveCue(std::nullopt, text, startSeconds, endSeconds);
}

bool EditorController::setCueText(const QString& cueId, const QString& text)
{
    if (!text.isValidUtf16()) {
        setCueError(tr("Tekst napisu zawiera nieprawidłowe znaki Unicode. Popraw tekst i spróbuj ponownie."));
        return false;
    }
    return applyCueEdit(core::setCueText(project_, cueId.toStdString(), text.toStdString()), false, true);
}

bool EditorController::setCueStyle(const QString& cueId, const QVariantMap& fields)
{
    const auto id = cueId.toStdString();
    const auto* cue = core::findCue(project_, id);
    if (!cue) {
        setCueError(tr("Nie znaleziono napisu. Zaznacz napis na osi czasu."));
        return false;
    }
    auto style = cue->style;
    const auto family = fields.constFind(QStringLiteral("fontFamily"));
    if (family != fields.cend()) {
        const auto text = family->toString().trimmed();
        if (!text.isValidUtf16()) {
            setCueError(tr("Nazwa kroju pisma zawiera nieprawidłowe znaki Unicode. Popraw nazwę."));
            return false;
        }
        style.fontFamily = text.toStdString();
    }
    const auto readRelative = [&](const QString& name, double& target) {
        const auto value = fields.constFind(name);
        if (value == fields.cend()) {
            return true;
        }
        bool ok = false;
        target = value->toDouble(&ok);
        return ok && target >= 0.0 && target <= 1.0;
    };
    if (!readRelative(QStringLiteral("sizeRelative"), style.sizeRelative)
        || style.sizeRelative <= 0.0
        || !readRelative(QStringLiteral("outlineRelative"), style.outlineRelative)
        || !readRelative(QStringLiteral("positionX"), style.positionX)
        || !readRelative(QStringLiteral("positionY"), style.positionY)) {
        setCueError(tr("Podaj wartości od 0 do 100% oraz rozmiar większy od 0%."));
        return false;
    }

    const auto readColor = [&](const QString& name, std::uint32_t& target) {
        const auto value = fields.constFind(name);
        if (value == fields.cend()) {
            return true;
        }
        const auto text = value->toString().trimmed();
        static const QRegularExpression argb(QStringLiteral("^#[0-9A-Fa-f]{8}$"));
        if (!argb.match(text).hasMatch()) {
            return false;
        }
        target = QStringView(text).sliced(1).toUInt(nullptr, 16);
        return true;
    };
    if (!readColor(QStringLiteral("color"), style.color)
        || !readColor(QStringLiteral("outlineColor"), style.outlineColor)) {
        setCueError(tr("Wpisz kolory w formacie #AARRGGBB, np. #FFFFFFFF dla pełnej bieli."));
        return false;
    }
    return applyCueEdit(core::setCueStyle(project_, id, std::move(style)));
}

bool EditorController::moveCue(const QString& cueId, qint64 startUs)
{
    return applyCueEdit(core::moveCue(project_, cueId.toStdString(), startUs));
}

bool EditorController::trimCue(const QString& cueId, TrimSide edge, qint64 timeUs)
{
    return applyCueEdit(core::trimCue(project_, cueId.toStdString(),
        edge == TrimStart ? core::TrimEdge::Start : core::TrimEdge::End, timeUs));
}

bool EditorController::setCueRange(const QString& cueId, qint64 startUs, qint64 endUs)
{
    return applyCueEdit(core::setCueRange(project_, cueId.toStdString(), startUs, endUs));
}

bool EditorController::editCue(const QString& cueId, const QString& text,
                               const QString& startSeconds, const QString& endSeconds)
{
    return saveCue(cueId, text, startSeconds, endSeconds);
}

bool EditorController::saveCue(const std::optional<QString>& cueId, const QString& text,
                               const QString& startSeconds, const QString& endSeconds)
{
    const auto start = parseDecimalMillionths(startSeconds);
    const auto end = parseDecimalMillionths(endSeconds);
    if (!start || !end) {
        setCueError(tr("Wpisz początek i koniec w sekundach, do sześciu cyfr po przecinku."));
        return false;
    }
    if (!text.isValidUtf16()) {
        setCueError(tr("Tekst napisu zawiera nieprawidłowe znaki Unicode. Popraw tekst i spróbuj ponownie."));
        return false;
    }
    if (cueId) {
        return applyCueEdit(core::editCue(project_, cueId->toStdString(), *start, *end, text.toStdString()), false, true);
    }
    return applyCueEdit(core::addCue(project_, *start, text.toStdString(), *end - *start), true, true);
}

bool EditorController::canSplitSelectedCue() const
{
    if (selectedCueId_.isEmpty() || moveActive() || trimActive()) {
        return false;
    }
    const auto* cue = core::findCue(project_, selectedCueId_.toStdString());
    if (!cue) {
        return false;
    }
    try {
        const auto range = core::visibleCueRange(project_, *cue);
        const auto cut = core::detail::cueSplitTime(project_, *cue, cursorTimeUs_);
        return range && range->start < cut && cut < range->end;
    } catch (const std::exception&) {
        return false;
    }
}

bool EditorController::splitSelectedCue()
{
    return applyCueEdit(core::splitCue(project_, selectedCueId_.toStdString(), cursorTimeUs_), true, true);
}

bool EditorController::removeSelectedCue()
{
    return applyCueEdit(core::removeCue(project_, selectedCueId_.toStdString()));
}

bool EditorController::canTrimSelectedClip() const
{
    if (hasClipGroup()) {
        return false;
    }
    const auto& id = selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_;
    const auto* clip = editableClip(project_, id.toStdString(), true);
    if (!clip || work_->stop.stop_requested()) {
        return false;
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    return source != project_.sources.end() && !source->isStill && !clip->freezeFrame && sourceUsable(*source);
}

bool EditorController::trimActive() const
{
    return static_cast<bool>(trim_);
}

QVariantMap EditorController::trimState() const
{
    const bool canReplay = lastTrimRevision_ == documentRevision_ && !lastTrimClipId_.isEmpty();
    if (!trim_) {
        return {{QStringLiteral("canPlay"), canReplay}};
    }
    const auto& state = *trim_;
    const auto& snapshot = state.candidate ? *state.candidate : *state.original;
    const auto* clip = editableClip(snapshot, state.clipId.toStdString(), true);
    const auto end = core::clipEndTime(*clip);
    if (state.audio) {
        return {
            {QStringLiteral("audio"), true},
            {QStringLiteral("track"), static_cast<int>(modelAudioTrack(clip->track))},
            {QStringLiteral("clipId"), state.clipId},
            {QStringLiteral("edge"), static_cast<int>(state.edge)},
            {QStringLiteral("error"), state.error},
            {QStringLiteral("startUs"), static_cast<qint64>(clip->startUs)},
            {QStringLiteral("endUs"), static_cast<qint64>(end.wholeUs)},
            {QStringLiteral("exactStartUs"), displayTime(clipStart(*clip))},
            {QStringLiteral("exactEndUs"), displayTime(end)},
            {QStringLiteral("cutUs"), static_cast<qint64>(state.edge == TrimStart ? clip->startUs : end.wholeUs)},
            {QStringLiteral("canCommit"), state.candidate && state.error.isEmpty()},
            {QStringLiteral("canPlay"), state.error.isEmpty()},
        };
    }
    const auto linkId = clip->linkId ? QString::fromStdString(*clip->linkId) : QString{};
    const auto cut = state.edge == TrimStart ? clip->startUs : end.wholeUs;
    const auto* original = core::trimVideoClip(*state.original, state.clipId.toStdString(), true);
    const auto originalCut = state.edge == TrimStart ? original->startUs : core::clipEndUs(*original);
    const core::Rate fps(snapshot.profile.fpsNum, snapshot.profile.fpsDen);
    const bool noFilmFrame = core::frameIndexAtOrAfter({clip->startUs, clip->startFraction}, fps)
        == core::frameIndexAtOrAfter(end, fps);
    return {
        {QStringLiteral("clipId"), state.clipId},
        {QStringLiteral("linkId"), linkId},
        {QStringLiteral("originalClipId"), clipModel_.originalsByLinkId_.value(linkId.toLower())},
        {QStringLiteral("edge"), static_cast<int>(state.edge)},
        {QStringLiteral("loading"), state.loading},
        {QStringLiteral("error"), state.error},
        {QStringLiteral("warning"), noFilmFrame ? tr("Zakres nie zawiera żadnej klatki filmu.") : QString{}},
        {QStringLiteral("startUs"), static_cast<qint64>(clip->startUs)},
        {QStringLiteral("endUs"), static_cast<qint64>(end.wholeUs)},
        {QStringLiteral("exactStartUs"), displayTime(clipStart(*clip))},
        {QStringLiteral("exactEndUs"), displayTime(end)},
        {QStringLiteral("cutUs"), static_cast<qint64>(cut)},
        {QStringLiteral("deltaUs"), static_cast<qint64>(cut - originalCut)},
        {QStringLiteral("firstFrame"), static_cast<qint64>(state.display.first + 1)},
        {QStringLiteral("lastFrame"), static_cast<qint64>(state.display.last + 1)},
        {QStringLiteral("frameCount"), static_cast<qint64>(state.display.first >= 0
            ? state.display.last - state.display.first + 1 : 0)},
        {QStringLiteral("frameDelta"), static_cast<qint64>(state.display.first >= 0
            && state.originalFirst >= 0
            ? (state.display.last - state.display.first) - (state.originalLast - state.originalFirst) : 0)},
        {QStringLiteral("sourceFrameCount"), static_cast<qint64>(state.display.sourceCount)},
        {QStringLiteral("beforeLabel"), state.loading ? QString{} : state.display.beforeLabel},
        {QStringLiteral("afterLabel"), state.loading ? QString{} : state.display.afterLabel},
        {QStringLiteral("canCommit"), !state.loading && !state.invalidNumbers && state.display.first >= 0},
        {QStringLiteral("canPlay"), !state.loading && !state.invalidNumbers && state.display.first >= 0},
    };
}

QImage EditorController::trimBeforeImage() const
{
    return trim_ && !trim_->loading ? trim_->display.before : QImage{};
}

QImage EditorController::trimAfterImage() const
{
    return trim_ && !trim_->loading ? trim_->display.after : QImage{};
}

bool EditorController::beginTrim(const QString& clipId, TrimSide edge)
{
    if (hasClipGroup() || moveActive() || relinking() || (edge != TrimStart && edge != TrimEnd) || work_->stop.stop_requested()) {
        return false;
    }
    const auto* clip = editableClip(project_, clipId.toStdString(), true);
    if (!clip) {
        return false;
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        setAppendError(tr("Nie można przyciąć ujęcia. Przywróć lub wskaż plik źródła."));
        return false;
    }
    if (clip->freezeFrame) {
        setAppendError(tr("Długość zamrożenia zmienisz w jego właściwościach."));
        return false;
    }
    if (source->isStill) {
        setAppendError(tr("Długość zdjęcia zmienisz w jego właściwościach."));
        return false;
    }
    const auto videoId = QString::fromStdString(clip->id);
    if (trim_ && trim_->clipId == videoId && trim_->edge == edge) {
        return true;
    }
    cancelTrim();
    showFilm();
    pause();
    if (videoLayerIndex(project_, clip->id)) {
        selectVideoLayerClip(videoId);
    } else {
        selectClip(clipId);
    }
    stepper_.reset();
    stepsAfterSeek_ = false;
    resumeAfterSteps_ = false;
    frameWorker_->cancelRangeEdge();
    ranges_->waitingOut.reset();
    trim_ = std::make_unique<TrimState>();
    trim_->clipId = videoId;
    trim_->edge = edge;
    trim_->original = std::make_shared<const core::Project>(project_);
    trim_->audio = core::independentAudioClip(project_, clip->id) != nullptr;
    if (trim_->audio) {
        setAppendError({});
        emit trimChanged();
        return true;
    }
    trim_->queue.push_back({});
    submitTrim();
    return true;
}

bool EditorController::stepTrim(int direction)
{
    if (!trim_ || trim_->commitPending || (direction != -1 && direction != 1)) {
        return false;
    }
    if (playing()) {
        pause();
    }
    if (trim_->audio) {
        const auto cut = trimState().value(QStringLiteral("cutUs")).toDouble();
        return dragTrim(cut + direction * 10'000);
    }
    trim_->queue.push_back({preview::TrimRequest::Step, direction});
    submitTrim();
    return true;
}

bool EditorController::setTrimFrames(const QString& first, const QString& last)
{
    if (!trim_ || trim_->audio || trim_->commitPending) {
        return false;
    }
    if (playing()) {
        pause();
    }
    const auto parse = [](const QString& input) -> qint64 {
        const auto text = input.trimmed();
        if (text.isEmpty() || !std::ranges::all_of(text, [](QChar digit) {
                return digit >= u'0' && digit <= u'9';
            })) {
            return 0;
        }
        bool ok = false;
        const auto number = text.toLongLong(&ok);
        return ok ? number : 0;
    };
    const auto from = parse(first);
    const auto through = parse(last);
    if (from <= 0 || through < from
        || (trim_->display.sourceCount > 0 && through > trim_->display.sourceCount)) {
        trim_->invalidNumbers = true;
        trim_->error = tr("Wpisz numery klatek źródła od 1. Koniec nie może być przed początkiem ani poza plikiem.");
        emit trimChanged();
        return false;
    }
    trim_->queue.push_back({preview::TrimRequest::Frames, 0, from - 1, through - 1});
    submitTrim();
    return true;
}

bool EditorController::dragTrim(qreal filmTimeUs)
{
    if (!trim_ || trim_->commitPending || !std::isfinite(filmTimeUs) || filmTimeUs >= 0x1p63) {
        return false;
    }
    if (playing()) {
        pause();
    }
    if (trim_->audio) {
        const auto edge = trim_->edge == TrimStart ? core::TrimEdge::Start : core::TrimEdge::End;
        auto result = core::trimAudioClip(*trim_->original, trim_->clipId.toStdString(), edge,
                                         std::llround(std::max<qreal>(0, filmTimeUs)));
        trim_->error = QString::fromStdString(result.error);
        // Zachowaj ostatni poprawny zakres do rysowania po odrzuconym ruchu.
        if (result.project) {
            trim_->candidate = std::make_shared<const core::Project>(std::move(*result.project));
        }
        emit trimChanged();
        return trim_->error.isEmpty();
    }
    if (trim_->loading && trim_->current.action == preview::TrimRequest::Drag) {
        frameWorker_->cancelRangeEdge();
        trim_->loading = false;
    }
    trim_->queue.clear();
    trim_->queue.push_back({.action = preview::TrimRequest::Drag,
        .dragTimeUs = static_cast<qint64>(std::max<qreal>(0, filmTimeUs))});
    submitTrim();
    return true;
}

QVariantMap EditorController::trimSnapTarget(qreal timeUs, qreal pixelsPerSecond) const
{
    const auto radius = TimelineScale::snapDistanceUs(pixelsPerSecond);
    if (!trim_ || !std::isfinite(timeUs) || radius <= 0) {
        return {};
    }
    const auto* video = editableClip(project_, trim_->clipId.toStdString(), true);
    if (!video) {
        return {};
    }
    std::vector<TimelineScale::SnapTarget> targets;
    if (cursorTimeUs_ >= 0) {
        targets.push_back({{cursorTimeUs_, {}}, TimelineScale::SnapKind::Cursor, {}});
    }
    clipModel_.appendSnapTargets(targets, timeUs, radius, QString::fromStdString(video->id),
                                video->linkId ? QString::fromStdString(*video->linkId) : QString{});
    const auto match = TimelineScale::nearestSnap(timeUs, {}, pixelsPerSecond, targets);
    return match ? snapProperties(match->target) : QVariantMap{};
}

void EditorController::finishTrimDrag()
{
    if (trim_) {
        if (trim_->audio && !trim_->error.isEmpty()) {
            const auto error = trim_->error;
            cancelTrim();
            setAppendError(error);
            return;
        }
        trim_->dragCommit = true;
        commitTrim();
    }
}

void EditorController::submitTrim()
{
    if (!trim_ || trim_->loading || trim_->queue.empty()) {
        return;
    }
    auto& state = *trim_;
    state.current = state.queue.front();
    state.queue.pop_front();
    const auto& edit = state.current;
    state.loading = true;
    state.invalidNumbers = false;
    state.error.clear();
    const auto project = state.candidate && edit.action != preview::TrimRequest::Drag
        ? state.candidate : state.original;
    const auto id = state.clipId.toStdString();
    const auto* original = core::trimVideoClip(*state.original, id, true);
    frameWorker_->requestRangeEdge({.token = ++ranges_->token, .trim = preview::TrimRequest{
        std::make_shared<const core::Project>(mediaSnapshot(*project)),
        id, state.edge == TrimStart ? core::TrimEdge::Start : core::TrimEdge::End,
        edit.action, edit.direction, edit.first, edit.last, edit.dragTimeUs,
        std::shared_ptr<const core::Clip>(state.original, original)}});
    emit trimChanged();
}

void EditorController::finishTrimPreview(preview::SourceRangeResult result)
{
    auto& state = *trim_;
    state.loading = false;
    const bool drag = state.current.action == preview::TrimRequest::Drag;
    if (result.trim) {
        state.error = result.trim->notice;
        if (state.current.action == preview::TrimRequest::Inspect) {
            state.originalFirst = result.trim->first;
            state.originalLast = result.trim->last;
        }
        if (result.trim->candidate) {
            for (auto& source : result.trim->candidate->sources) {
                const auto original = std::ranges::find(state.original->sources, source.id, &core::Source::id);
                source.availability = original->availability;
                source.fileStamp = original->fileStamp;
            }
            const auto id = state.clipId.toStdString();
            const auto* original = core::trimVideoClip(*state.original, id, true);
            const auto* edited = core::trimVideoClip(*result.trim->candidate, id, true);
            const bool restored = state.originalFirst == result.trim->first
                && state.originalLast == result.trim->last && original->startUs == edited->startUs
                && original->startFraction == edited->startFraction && original->inUs == edited->inUs
                && original->outUs == edited->outUs && core::clipEndTime(*original) == core::clipEndTime(*edited);
            state.candidate = restored ? nullptr
                : std::make_shared<const core::Project>(std::move(*result.trim->candidate));
            result.trim->candidate.reset();
        } else if (drag && state.error.isEmpty()) {
            state.candidate.reset();
        }
        if (!drag || state.error.isEmpty() || state.display.first < 0) {
            state.display = std::move(*result.trim);
        }
    } else {
        state.error = std::move(result.error);
    }
    state.invalidNumbers = state.current.action == preview::TrimRequest::Frames && !state.error.isEmpty();
    if (!state.queue.empty()) {
        submitTrim();
    } else if (state.commitPending) {
        state.commitPending = false;
        commitTrim();
    } else {
        emit trimChanged();
    }
}

bool EditorController::commitTrim()
{
    if (!trim_) {
        return false;
    }
    if (trim_->audio) {
        if (!trim_->error.isEmpty()) {
            return false;
        }
        if (!trim_->candidate) {
            cancelTrim();
            return false;
        }
        const auto candidate = trim_->candidate;
        const auto id = trim_->clipId;
        const auto side = trim_->edge;
        const auto cut = trimState().value(QStringLiteral("cutUs")).toLongLong();
        QString error;
        const bool changed = apply(*candidate, &error, id.toStdString(), cut);
        if (changed) {
            lastTrimClipId_ = id;
            lastTrimSide_ = side;
            lastTrimRevision_ = documentRevision_;
            emit trimChanged();
        } else {
            cancelTrim();
            setAppendError(std::move(error));
        }
        return changed;
    }
    if (trim_->loading || !trim_->queue.empty()) {
        trim_->commitPending = true;
        return false;
    }
    if ((trim_->invalidNumbers || trim_->display.first < 0) && !trim_->dragCommit) {
        emit trimChanged();
        return false;
    }
    if (!trim_->candidate) {
        cancelTrim();
        return false;
    }
    auto candidate = *trim_->candidate;
    const auto id = trim_->clipId;
    const auto side = trim_->edge;
    const auto cut = trimState().value(QStringLiteral("cutUs")).toLongLong();
    const auto* video = transformClip(project_, id.toStdString());
    auto error = video && !video->transformKeyframes.empty() ? checkEditSize(candidate) : QString{};
    const auto selection = selectedVideoLayerClipId_.isEmpty()
        ? std::optional{selectedClipId_.toStdString()} : std::nullopt;
    if (!error.isEmpty() || !apply(std::move(candidate), &error, selection, cut)) {
        if (error.isEmpty()) {
            cancelTrim();
        } else {
            trim_->error = std::move(error);
            emit trimChanged();
        }
        return false;
    }
    lastTrimClipId_ = id;
    lastTrimSide_ = side;
    lastTrimRevision_ = documentRevision_;
    emit trimChanged();
    return true;
}

void EditorController::cancelTrim()
{
    if (!trim_) {
        return;
    }
    if (trimPlaybackProject_) {
        pause();
    }
    frameWorker_->cancelRangeEdge();
    ++ranges_->token;
    trim_.reset();
    emit trimChanged();
}

bool EditorController::playAroundTrim()
{
    if (playing() && trimPlaybackProject_) {
        pause();
        return true;
    }
    if (!trimState().value(QStringLiteral("canPlay")).toBool()) {
        return false;
    }
    pause();
    showFilm();
    const auto snapshot = trim_ ? (trim_->candidate ? trim_->candidate : trim_->original)
        : std::make_shared<const core::Project>(project_);
    const auto id = trim_ ? trim_->clipId : lastTrimClipId_;
    const auto edge = trim_ ? trim_->edge : lastTrimSide_;
    const auto* clip = editableClip(*snapshot, id.toStdString(), true);
    const auto cut = edge == TrimStart ? core::PreciseTimeUs{clip->startUs, clip->startFraction}
                                       : core::clipEndTime(*clip);
    const auto end = core::projectEndTime(*snapshot);
    const core::PreciseTimeUs oneSecond{1'000'000, {}};
    const auto from = std::max(core::PreciseTimeUs{}, core::subtractPreciseTime(cut, oneSecond));
    const auto to = core::addPreciseTime(cut, std::min(oneSecond, core::subtractPreciseTime(end, cut)));
    if (from.wholeUs >= to.wholeUs) {
        return false;
    }
    stepper_.reset();
    stepsAfterSeek_ = false;
    resumeAfterSteps_ = false;
    trimPlaybackProject_ = std::make_shared<const core::Project>(mediaSnapshot(*snapshot));
    trimPlaybackFrom_ = from;
    trimPlaybackTo_ = to;
    trimPlaybackRestoreUs_ = cursorTimeUs_;
    if (play()) {
        return true;
    }
    restoreTrimPlayback();
    return false;
}

void EditorController::restoreTrimPlayback()
{
    if (!trimPlaybackProject_) {
        return;
    }
    trimPlaybackProject_.reset();
    trimPlaybackFrom_.reset();
    trimPlaybackTo_.reset();
    const auto restore = std::exchange(trimPlaybackRestoreUs_, std::nullopt);
    audioOutput_.stop();
    updateAudioMeter();
    clearPreviewFrame();
    if (restore && lastFilmTimeUs_ >= 0) {
        submitPreview(std::clamp<qint64>(*restore, 0, lastFilmTimeUs_), false);
    }
}

QVariantMap EditorController::moveState() const
{
    if (!moveDraft_) {
        return {};
    }
    const auto& draft = *moveDraft_;
    const auto track = draft.audioTrack ? modelAudioTrack(*draft.audioTrack) : ClipModel::Video;
    QVariantMap state{{QStringLiteral("clipId"), draft.fromLibrary ? QString{} : QString::fromStdString(draft.id)},
            {QStringLiteral("libraryVideo"), draft.libraryVideo},
            {QStringLiteral("track"), static_cast<int>(track)},
            {QStringLiteral("valid"), draft.candidate.has_value()},
            {QStringLiteral("insertion"), draft.insertion},
            {QStringLiteral("linked"), draft.linked},
            {QStringLiteral("startUs"), draft.startUs},
            {QStringLiteral("endUs"), draft.endUs},
            {QStringLiteral("markerUs"), draft.markerUs},
            {QStringLiteral("error"), moveError_}};
    if (!draft.group.empty()) {
        QVariantList clips;
        if (draft.candidate) {
            const QSet<QString> selectedIds(selectedClipIds_.cbegin(), selectedClipIds_.cend());
            for (const auto& clip : draft.candidate->clips) {
                if (selectedIds.contains(QString::fromStdString(clip.id))) {
                    clips.append(QVariantMap{
                        {QStringLiteral("track"), static_cast<int>(modelAudioTrack(clip.track))},
                        {QStringLiteral("startUs"), displayTime(clipStart(clip))},
                        {QStringLiteral("endUs"), displayTime(core::clipEndTime(clip))}});
                }
            }
        }
        state.insert(QStringLiteral("group"), true);
        state.insert(QStringLiteral("groupClips"), clips);
    }
    if (draft.candidate && draft.snap) {
        state.insert(snapProperties(*draft.snap));
    }
    return state;
}

bool EditorController::beginMove(const QString& id, bool fromLibrary)
{
    if (moveActive() || trimActive() || relinking() || work_->stop.stop_requested()) {
        return false;
    }
    core::Id key;
    if (fromLibrary) {
        const auto source = findSource(project_, id);
        if (source == project_.sources.end()
            || !core::defaultStreamIndex(*source, core::TrackKind::Video)) {
            return rejectMove(tr("Wybierz w bibliotece nagranie zawierające obraz."));
        }
        if (!sourceUsable(*source)) {
            return rejectMove(tr("Nie można wstawić nagrania. Sprawdź dostęp do jego pliku źródła."));
        }
        key = source->id;
    } else {
        const auto* clip = editableClip(project_, id.toStdString());
        if (!clip) {
            return rejectMove(tr("Wybierz ujęcie lub klip dźwięku na osi."));
        }
        key = clipModel_.clipById(id).value(QStringLiteral("clipId")).toString().toStdString();
    }
    if (!fromLibrary && hasClipGroup() && !selectedClipIds_.contains(QString::fromStdString(key))) {
        selectClip(QString::fromStdString(key));
    }
    moveDraft_.emplace();
    if (!fromLibrary && hasClipGroup()) {
        moveDraft_->group = clipSelection_;
    }
    moveDraft_->id = std::move(key);
    moveDraft_->fromLibrary = fromLibrary;
    moveDraft_->libraryVideo = fromLibrary;
    if (!fromLibrary) {
        if (const auto* clip = core::independentAudioClip(project_, moveDraft_->id)) {
            moveDraft_->audioTrack = clip->track;
        }
    }
    moveError_.clear();
    emit moveChanged();
    return true;
}

bool EditorController::canAddAudioSource(const QString& sourceId) const
{
    const auto source = findSource(project_, sourceId);
    return !work_->stop.stop_requested() && source != project_.sources.end()
        && sourceUsable(*source) && core::defaultStreamIndex(*source, core::TrackKind::Music).has_value();
}

bool EditorController::addAudioSource(const QString& sourceId, int track, qreal startUs)
{
    if (!beginAudioDrop(sourceId, track)) {
        return false;
    }
    updateAudioDrop(track, startUs);
    return commitMove();
}

bool EditorController::beginAudioDrop(const QString& sourceId, int track)
{
    if (moveActive() || trimActive() || relinking()) {
        return false;
    }
    const auto kind = audioTrack(track);
    if (!kind || !canAddAudioSource(sourceId)) {
        return rejectMove(tr("Wybierz dostępne nagranie z dźwiękiem i ścieżkę Muzyka lub Lektor."));
    }
    const auto source = findSource(project_, sourceId);
    moveDraft_.emplace();
    moveDraft_->id = source->id;
    moveDraft_->fromLibrary = true;
    moveDraft_->libraryVideo = core::defaultStreamIndex(*source, core::TrackKind::Video).has_value();
    moveDraft_->audioTrack = kind;
    moveError_.clear();
    emit moveChanged();
    return true;
}

bool EditorController::updateAudioDrop(int track, qreal startUs)
{
    if (!moveDraft_ || !moveDraft_->fromLibrary) {
        return false;
    }
    const auto kind = audioTrack(track);
    if (!kind || !std::isfinite(startUs) || startUs < 0 || startUs >= 0x1p63) {
        return rejectMove(tr("Wskaż pozycję na ścieżce Muzyka lub Lektor."));
    }
    if (moveDraft_->audioTrack != kind) {
        moveDraft_->candidate.reset();
        moveDraft_->audioTrack = kind;
    }
    return updateMoveDraft(core::PreciseTimeUs{std::llround(startUs), {}}, false, {});
}

QVariantMap EditorController::moveInsertionTarget(qreal filmTimeUs) const
{
    if (!std::isfinite(filmTimeUs)) {
        return {};
    }
    return clipModel_.insertionTarget(filmTimeUs);
}

bool EditorController::rejectMove(QString error)
{
    if (moveDraft_) {
        moveDraft_->candidate.reset();
    }
    moveError_ = std::move(error);
    emit moveChanged();
    return false;
}

bool EditorController::updateMove(qreal startUs, bool insertion, const QString& beforeVideoId)
{
    if (!moveDraft_) {
        return false;
    }
    if (!moveDraft_->group.empty()) {
        return rejectMove(tr("Przesuwaj grupę względem jej bieżącego położenia."));
    }
    if (moveDraft_->fromLibrary && moveDraft_->libraryVideo && moveDraft_->audioTrack) {
        moveDraft_->candidate.reset();
        moveDraft_->audioTrack.reset();
    }
    if (insertion && moveDraft_->audioTrack) {
        return rejectMove(tr("Wskaż wolne miejsce w ścieżce dźwięku."));
    }
    if (insertion) {
        return updateMoveDraft({}, true, beforeVideoId);
    }
    if (!std::isfinite(startUs) || startUs < 0 || startUs >= 0x1p63) {
        return rejectMove(tr("Wskaż pozycję przesunięcia w zakresie osi czasu."));
    }
    qreal whole = 0;
    constexpr int resolution = 1000000;
    const auto fraction = std::llround(std::modf(startUs, &whole) * resolution);
    return updateMoveDraft(core::PreciseTimeUs{static_cast<core::TimeUs>(whole) + fraction / resolution,
        core::Submicrosecond(fraction % resolution, resolution)}, false, {});
}

bool EditorController::moveSelectedClips(qint64 deltaUs)
{
    if (deltaUs == 0 || !canRemoveSelectedClip() || trimPlaybackProject_
        || !beginMove(selectedClipId_)) {
        return false;
    }
    if (updateGroupMove(deltaUs)) {
        return commitMove();
    }
    moveDraft_.reset();
    emit moveChanged();
    return false;
}

bool EditorController::updateGroupMove(qint64 deltaUs)
{
    if (!moveDraft_) {
        return false;
    }
    auto& draft = *moveDraft_;
    auto result = core::moveClips(project_, draft.group.empty() ? clipSelection_ : draft.group,
                                  {deltaUs, {}});
    if (!result) {
        return rejectMove(QString::fromStdString(result.error));
    }
    draft.candidate = std::move(result.project);
    draft.resultId = draft.id;
    moveError_.clear();
    emit moveChanged();
    return true;
}

bool EditorController::updateMoveBy(qreal deltaUs)
{
    return updateMoveWithSnap(deltaUs, 0);
}

bool EditorController::updateMoveWithSnap(qreal deltaUs, qreal pixelsPerSecond)
{
    if (!moveDraft_ || moveDraft_->fromLibrary) {
        return false;
    }
    const auto* video = editableClip(project_, moveDraft_->id);
    if (!video || !std::isfinite(deltaUs) || deltaUs < -0x1p63 || deltaUs >= 0x1p63) {
        return rejectMove(tr("Wskaż pozycję przesunięcia w zakresie osi czasu."));
    }
    if (!moveDraft_->group.empty()) {
        return updateGroupMove(static_cast<qint64>(std::round(deltaUs)));
    }
    try {
        const auto originalStart = clipStart(*video);
        const auto delta = static_cast<core::TimeUs>(std::round(deltaUs));
        const auto start = delta < -video->startUs ? core::PreciseTimeUs{}
            : core::addSignedPreciseTime(originalStart, {delta, {}});
        const auto radius = TimelineScale::snapDistanceUs(pixelsPerSecond);
        if (radius > 0) {
            const auto originalEnd = core::clipEndTime(*video);
            const auto duration = core::subtractPreciseTime(originalEnd, originalStart);
            const auto proposedStartUs = displayTime(originalStart, deltaUs);
            const auto startUs = std::max(qreal{0}, proposedStartUs);
            const auto endUs = proposedStartUs < 0 ? displayTime(duration)
                                                   : displayTime(originalEnd, deltaUs);
            const auto clipId = QString::fromStdString(video->id);
            const auto linkId = video->linkId ? QString::fromStdString(*video->linkId) : QString{};
            std::vector<TimelineScale::SnapTarget> targets;
            if (cursorTimeUs_ >= 0) {
                targets.push_back({{cursorTimeUs_, {}}, TimelineScale::SnapKind::Cursor, {}});
            }
            clipModel_.appendSnapTargets(targets, startUs, radius, clipId, linkId);
            clipModel_.appendSnapTargets(targets, endUs, radius, clipId, linkId);
            const auto match = TimelineScale::nearestSnap(startUs, endUs, pixelsPerSecond, targets, duration);
            if (match) {
                const auto snappedStart = match->movingEnd
                    ? core::subtractPreciseTime(match->target.time, duration) : match->target.time;
                return updateMoveDraft(snappedStart, false, {}, match->target);
            }
        }
        return updateMoveDraft(start, false, {});
    } catch (const std::overflow_error&) {
        return rejectMove(tr("Wynik wykracza poza zakres dokładnego czasu. Wybierz inne miejsce."));
    }
}

bool EditorController::updateMoveDraft(std::optional<core::PreciseTimeUs> start, bool insertion,
                                       const QString& beforeVideoId,
                                       std::optional<TimelineScale::SnapTarget> snap)
{
    auto& draft = *moveDraft_;
    if (draft.candidate && draft.insertion == insertion && draft.start == start
        && draft.beforeVideoId == beforeVideoId) {
        if (draft.snap != snap) {
            draft.snap = std::move(snap);
            emit moveChanged();
        }
        return true;
    }
    draft.insertion = insertion;
    draft.start = start;
    draft.beforeVideoId = beforeVideoId;
    draft.snap = std::move(snap);
    if (draft.fromLibrary && !insertion && !draft.audioTrack) {
        return rejectMove(tr("Wskaż znacznik wstawienia nagrania na osi obrazu."));
    }
    if (insertion) {
        const auto* target = beforeVideoId.isEmpty() ? lastVideoClip(project_)
            : core::moveVideoClip(project_, beforeVideoId.toStdString());
        draft.markerUs = target ? displayTime(beforeVideoId.isEmpty() ? core::clipEndTime(*target)
                                                                     : clipStart(*target)) : 0;
    }
    const auto editedSource = draft.fromLibrary ? findSource(project_, QString::fromStdString(draft.id))
                                                : project_.sources.end();
    if (draft.fromLibrary && (editedSource == project_.sources.end() || !sourceUsable(*editedSource))) {
        return rejectMove(tr("Nie można wstawić nagrania. Przywróć lub wskaż plik źródła."));
    }
    core::MoveResult result;
    if (draft.fromLibrary && draft.audioTrack) {
        auto added = editWithSource(project_, &*editedSource, [&](const core::Project& base) {
            return core::addAudioClip(base, draft.id, *draft.audioTrack, start->wholeUs);
        });
        result = {std::move(added.project), std::move(added.clipId), std::move(added.error)};
    } else {
        result = !insertion ? core::moveClip(project_, draft.id, *start)
        : draft.fromLibrary ? editWithSource(project_, &*editedSource, [&](const core::Project& base) {
            return core::insertSource(base, draft.id, beforeVideoId.toStdString());
        }) : core::reorderClip(project_, draft.id, beforeVideoId.toStdString());
    }
    if (!result) {
        return rejectMove(QString::fromStdString(result.error));
    }
    const auto* video = editableClip(*result.project, result.videoClipId);
    draft.linked = video->linkId.has_value();
    draft.startUs = displayTime(clipStart(*video));
    draft.endUs = displayTime(core::clipEndTime(*video));
    draft.resultId = std::move(result.videoClipId);
    draft.candidate = std::move(result.project);
    moveError_.clear();
    emit moveChanged();
    return true;
}

bool EditorController::commitMove()
{
    if (!moveDraft_) {
        return false;
    }
    auto draft = std::move(*moveDraft_);
    moveDraft_.reset();
    if (!draft.candidate) {
        emit moveChanged();
        return false;
    }
    if (draft.fromLibrary) {
        const auto source = findSource(project_, QString::fromStdString(draft.id));
        if (source == project_.sources.end() || !sourceUsable(*source)) {
            return rejectMove(tr("Nie można wstawić nagrania. Przywróć lub wskaż plik źródła."));
        }
    }
    const auto* video = editableClip(*draft.candidate, draft.resultId);
    qint64 filmTime = video->startUs;
    try {
        const core::Rate fps(draft.candidate->profile.fpsNum, draft.candidate->profile.fpsDen);
        const auto firstFrame = core::frameIndexAtOrAfter(clipStart(*video), fps);
        if (firstFrame < core::frameIndexAtOrAfter(core::clipEndTime(*video), fps)) {
            filmTime = core::frameStartUs(firstFrame, fps);
        }
        const auto frameCount = core::frameIndexAtOrAfter(core::projectEndTime(*draft.candidate), fps);
        if (frameCount > 0) {
            (void)core::frameStartUs(frameCount - 1, fps);
        }
    } catch (const std::overflow_error&) {
        return rejectMove(tr("Wynik wykracza poza zakres czasu podglądu. Wybierz inne miejsce."));
    }
    std::optional<core::Id> selection;
    if (draft.group.empty()) {
        selection = draft.fromLibrary ? std::move(draft.resultId) : std::move(draft.id);
    }
    const bool changed = apply(std::move(*draft.candidate), &moveError_, std::move(selection), filmTime);
    if (changed) {
        showFilm();
    }
    emit moveChanged();
    return changed;
}

void EditorController::cancelMove()
{
    if (moveDraft_ || !moveError_.isEmpty()) {
        moveDraft_.reset();
        moveError_.clear();
        emit moveChanged();
    }
}

bool EditorController::canRemoveSelectedClip() const
{
    return !selectedClipId_.isEmpty() && !trimActive() && !moveActive() && !relinking()
        && !work_->stop.stop_requested();
}

bool EditorController::removeSelectedClip(bool closeGap)
{
    if (!canRemoveSelectedClip()) {
        return false;
    }

    auto result = core::removeClips(project_, clipSelection_, closeGap);
    if (!result) {
        setRemoveError(QString::fromStdString(result.error));
        return false;
    }

    QString error;
    const bool changed = apply(std::move(*result.project), &error);
    setRemoveError(std::move(error));
    return changed;
}

bool EditorController::copySelectedClip()
{
    if (hasClipGroup() || (selectedVideoLayerClipId_.isEmpty() ? !canRemoveSelectedClip() : !canEditVideoLayers())
        || trimPlaybackProject_) {
        return false;
    }
    const auto& id = selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_;
    auto snapshot = core::snapshotClip(project_, id.toStdString());
    if (snapshot.clips.empty()) {
        return false;
    }
    clipClipboard_ = std::move(snapshot);
    setClipClipboardError({});
    emit clipClipboardChanged();
    return true;
}

bool EditorController::pasteClip()
{
    return pasteClipAt(cursorTimeUs_);
}

bool EditorController::pasteClipAt(qint64 timeUs)
{
    if (previewMode_ != Film) {
        setClipClipboardError(tr("Przełącz podgląd na Film, aby wkleić klip na osi czasu."));
        return false;
    }
    return insertClipSnapshot(clipClipboard_, core::PreciseTimeUs{std::max<qint64>(0, timeUs), {}});
}

bool EditorController::duplicateSelectedClip()
{
    if (hasClipGroup() || (selectedVideoLayerClipId_.isEmpty() ? !canRemoveSelectedClip() : !canEditVideoLayers())
        || trimPlaybackProject_) {
        return false;
    }
    const auto& id = selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_;
    return insertClipSnapshot(core::snapshotClip(project_, id.toStdString()), std::nullopt);
}

bool EditorController::insertClipSnapshot(const core::ClipClipboard& snapshot,
                                          std::optional<core::PreciseTimeUs> cursor)
{
    if (trimActive() || trimPlaybackProject_ || moveActive() || work_->stop.stop_requested()) {
        return false;
    }
    auto result = core::insertClipSnapshot(project_, snapshot, cursor);
    if (!result.project) {
        setClipClipboardError(QString::fromStdString(result.error));
        return false;
    }

    auto error = checkEditSize(*result.project);
    if (!error.isEmpty()) {
        setClipClipboardError(tr("Nie można wstawić klipu. %1").arg(error));
        return false;
    }
    const bool changed = snapshot.videoLayer ? apply(std::move(*result.project), &error)
        : apply(std::move(*result.project), &error, result.selectedClipId);
    if (changed && snapshot.videoLayer) {
        selectVideoLayerClip(QString::fromStdString(result.selectedClipId));
    }
    setClipClipboardError(std::move(error));
    return changed;
}

void EditorController::setClipClipboardError(QString error)
{
    if (clipClipboardError_ != error) {
        clipClipboardError_ = std::move(error);
        emit clipClipboardErrorChanged();
    }
}

QVariantList EditorController::linkCandidates(const QString& clipId) const
{
    const auto id = clipModel_.clipById(clipId).value(QStringLiteral("clipId")).toString().toStdString();
    const auto clip = std::ranges::find(project_.clips, id, &core::Clip::id);
    if (clip == project_.clips.end() || clip->linkId
        || (clip->track != core::TrackKind::Video && clip->track != core::TrackKind::Original)) {
        return {};
    }
    const auto opposite = clip->track == core::TrackKind::Video ? core::TrackKind::Original : core::TrackKind::Video;
    std::vector<const core::Clip*> candidates;
    for (const auto& other : project_.clips) {
        if (other.track == opposite) {
            candidates.push_back(&other);
        }
    }
    std::ranges::sort(candidates, [](const core::Clip* left, const core::Clip* right) {
        return clipStart(*left) < clipStart(*right);
    });

    QVariantList result;
    result.reserve(static_cast<qsizetype>(candidates.size()));
    const QLocale locale(QLocale::Polish, QLocale::Poland);
    for (const auto* other : candidates) {
        const auto otherId = QString::fromStdString(other->id);
        const auto name = clipModel_.clipById(otherId).value(QStringLiteral("name")).toString();
        const auto error = QString::fromStdString(core::linkClipsError(*clip, *other));
        QVariantMap entry{{QStringLiteral("id"), otherId},
                          {QStringLiteral("label"), tr("%1 · %2 s").arg(name,
                              locale.toString(displayTime(clipStart(*other)) / 1'000'000, 'f', 6))},
                          {QStringLiteral("error"), error}};
        if (error.isEmpty()) {
            result.prepend(std::move(entry));
        } else {
            result.append(std::move(entry));
        }
    }
    return result;
}

bool EditorController::unlinkClip(const QString& clipId)
{
    if (hasClipGroup()) {
        return false;
    }
    if (moveActive() || trimActive() || relinking()) {
        setLinkError(tr("Przed rozłączeniem zakończ bieżącą edycję."));
        return false;
    }
    auto result = core::unlinkClips(project_, clipId.toStdString());
    QString error = QString::fromStdString(result.error);
    const bool changed = result.project && apply(std::move(*result.project), &error);
    setLinkError(std::move(error));
    return changed;
}

bool EditorController::linkClips(const QString& firstClipId, const QString& secondClipId)
{
    if (hasClipGroup()) {
        return false;
    }
    if (moveActive() || trimActive() || relinking()) {
        setLinkError(tr("Przed połączeniem zakończ bieżącą edycję."));
        return false;
    }
    auto result = core::linkClips(project_, firstClipId.toStdString(), secondClipId.toStdString());
    QString error = QString::fromStdString(result.error);
    const bool changed = result.project && apply(std::move(*result.project), &error);
    setLinkError(std::move(error));
    return changed;
}

bool EditorController::appendSource(const QString& sourceId)
{
    if (work_->stop.stop_requested() || relinking()) {
        return false;
    }

    setAppendWarning({});
    const auto source = findSource(project_, sourceId);
    if (source != project_.sources.end() && !sourceUsable(*source)) {
        setAppendError(tr("Nie można dodać nagrania. Sprawdź dostęp do jego pliku źródła."));
        return false;
    }
    auto result = editWithSource(project_, source == project_.sources.end() ? nullptr : &*source,
        [&](const core::Project& base) { return core::appendSource(base, sourceId.toStdString()); });
    if (!result) {
        setAppendError(QString::fromStdString(result.error));
        return false;
    }

    QString error;
    const bool changed = apply(std::move(*result.project), &error, std::move(result.videoClipId));
    setAppendError(std::move(error));
    return changed;
}

bool EditorController::canUndo() const noexcept
{
    return !work_->stop.stop_requested() && history_.canUndo();
}

bool EditorController::canRedo() const noexcept
{
    return !work_->stop.stop_requested() && history_.canRedo();
}

bool EditorController::undo()
{
    if (moveActive() || !canUndo()) {
        return false;
    }
    installDocument(std::move(*history_.undo()));
    return true;
}

bool EditorController::redo()
{
    if (moveActive() || !canRedo()) {
        return false;
    }
    installDocument(std::move(*history_.redo()));
    return true;
}

QString EditorController::checkEditSize(core::Project& candidate) const
{
    core::pruneVideoTransitions(candidate);
    return storage::ProjectJson::checkEditSize(project_, candidate);
}

bool EditorController::apply(core::Project candidate, QString* error,
                             std::optional<core::Id> clipId, std::optional<qint64> filmTimeUs)
{
    if (work_->stop.stop_requested()) {
        if (error) {
            *error = tr("Edytor jest zamykany.");
        }
        return false;
    }
    core::pruneVideoTransitions(candidate);
    const auto result = history_.apply(candidate);
    if (error) {
        *error = QString::fromStdString(result.validation.error);
    }
    if (result.changed) {
        installDocument(std::move(candidate), clipId, filmTimeUs);
    }
    return result.changed;
}

bool EditorController::replaceDocument(core::Project project,
                                       std::vector<core::SourceAvailability> availability)
{
    if (work_->stop.stop_requested() || !core::validateProject(project)
        || (!availability.empty() && availability.size() != project.sources.size())) {
        return false;
    }
    try {
        const core::Rate fps(project.profile.fpsNum, project.profile.fpsDen);
        (void)core::frameIndexAtOrAfter(core::projectEndTime(project), fps);
    } catch (const std::exception&) {
        return false;
    }
    QHash<QString, core::SourceAvailability> states;
    for (std::size_t i = 0; i < availability.size(); ++i) {
        states.insert(QString::fromStdString(project.sources[i].id), availability[i]);
    }
    core::pruneVideoTransitions(project);
    history_.reset(project);
    relink_->baseline.clear();
    relink_->rejected.clear();
    relink_->pending.clear();
    relink_->notices.clear();
    relink_->error.clear();
    relink_->full = false;
    ++importSession_;
    work_->sessionStop.request_stop();
    work_->sessionStop = std::stop_source{};
    work_->queue.clear();
    work_->pending.clear();
    work_->imported.clear();
    work_->detailsById.clear();
    work_->failed.clear();
    work_->active = false;
    importCompleted_ = 0;
    importTotal_ = 0;
    importNotice_.clear();
    loadedAvailability_ = std::move(states);

    sourceModel_.clear();
    selectedSourceId_.clear();
    selectedClipId_.clear();
    ranges_->bySource.clear();
    previewSourceId_.clear();
    lastTrimClipId_.clear();
    if (!moveError_.isEmpty()) {
        moveError_.clear();
        emit moveChanged();
    }
    installDocument(std::move(project), {}, 0, true);
    emit importProgressChanged();
    return true;
}

core::Project EditorController::exportSnapshot() const
{
    auto snapshot = project_;
    for (auto& source : snapshot.sources) {
        source.availability = availabilityOf(source);
        source.fileStamp = relink_->expected(source);
    }
    return snapshot;
}

core::Project EditorController::mediaSnapshot(const core::Project& project) const
{
    auto snapshot = project;
    for (auto& source : snapshot.sources) {
        source.availability = sourceUsable(source) ? availabilityOf(source)
            : core::SourceAvailability::Unreadable;
        source.fileStamp = relink_->expected(source);
    }
    return snapshot;
}

core::SourceAvailability EditorController::availabilityOf(const core::Source& source) const
{
    return loadedAvailability_.value(QString::fromStdString(source.id), source.availability);
}

std::vector<preview::TimelineMediaClip> EditorController::timelineMediaClips(
    double startUs, double endUs, double minimumDurationUs, std::size_t perTrackLimit) const
{
    const auto* draft = trim_ && trim_->candidate ? trim_->candidate.get() : nullptr;
    const auto editedId = draft ? trim_->clipId.toLower() : QString{};
    const auto editedRow = clipModel_.rowsById_.value(editedId, -1);
    const auto pairedId = editedRow >= 0
        ? clipModel_.originalsByLinkId_.value(clipModel_.rows_[editedRow].linkId.toLower()).toLower()
        : QString{};
    const auto pairedRow = clipModel_.rowsById_.value(pairedId, -1);

    std::vector<preview::TimelineMediaClip> visible;
    const auto append = [&](int row) {
        const auto& committed = project_.clips[row];
        const core::Clip* clip = &committed;
        if (draft && (row == editedRow || row == pairedRow)) {
            const auto updated = std::ranges::find(draft->clips, committed.id, &core::Clip::id);
            if (updated != draft->clips.end()) {
                clip = &*updated;
            }
        }
        const auto end = core::clipEndTime(*clip);
        const auto firstUs = std::max(startUs, displayTime(clipStart(*clip)));
        const auto lastUs = std::min(endUs, displayTime(end));
        if (lastUs - firstUs < minimumDurationUs) {
            return false;
        }
        const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
        if (source == project_.sources.end() || !sourceUsable(*source)) {
            return false;
        }
        const auto video = std::ranges::find(source->streams,
            clip->frameRange ? clip->frameRange->streamIndex : clip->streamIndex, &core::Stream::index);
        const auto originPts = video != source->streams.end()
            ? (video->startUs ? video->startPts : std::optional<std::int64_t>{0}) : std::nullopt;
        preview::TimelineMediaClip item{
            clipModel_.rows_[row].clipId,
            {*clip, source->path, end, originPts, availabilityOf(*source), relink_->expected(*source)},
            {}, {}};
        if (clip->track == core::TrackKind::Video) {
            if (video == source->streams.end()) {
                return false;
            }
            if (!clip->freezeFrame) {
                try {
                    item.videoTiming = clip->reversed ? core::trimTimingForRate(*clip, *source, *video)
                                                      : core::trimTiming(*clip, *source, *video);
                } catch (const std::exception&) {
                    return false;
                }
            }
            item.videoStream = *video;
            item.isStill = source->isStill;
        }
        visible.push_back(std::move(item));
        return true;
    };

    for (const auto& track : clipModel_.rowsByTrack_) {
        std::size_t count = 0;
        const auto first = std::lower_bound(track.cbegin(), track.cend(), startUs, [&](int row, double time) {
            const auto& clip = clipModel_.rows_[row];
            return displayTime({clip.endUs, clip.endFraction}) <= time;
        });
        for (auto it = first; it != track.cend() && count < perTrackLimit; ++it) {
            const auto& clip = clipModel_.rows_[*it];
            if (displayTime({clip.startUs, clip.startFraction}) >= endUs) {
                break;
            }
            if (*it != editedRow && *it != pairedRow && append(*it)) {
                ++count;
            }
        }
    }
    if (editedRow >= 0) {
        append(editedRow);
    }
    if (pairedRow >= 0 && pairedRow != editedRow) {
        append(pairedRow);
    }
    return visible;
}

void EditorController::installDocument(core::Project project, const std::optional<core::Id>& clipId,
                                       std::optional<qint64> filmTimeUs, bool replacing)
{
    if (stabilizing_) {
        stabilizationWorker_.request_stop();
    } else if (replacing) {
        stabilizationProgress_ = 0;
        setStabilizationError({});
    }
    clearColorComparison();
    timelineMedia_.invalidate();
    cancelMove();
    trim_.reset();
    trimPlaybackProject_.reset();
    trimPlaybackFrom_.reset();
    trimPlaybackTo_.reset();
    trimPlaybackRestoreUs_.reset();
    const auto end = core::projectEndTime(project);
    const core::Rate fps(project.profile.fpsNum, project.profile.fpsDen);
    const bool sourcesChanged = replacing || project.sources != project_.sources;
    // Każda zmiana dokumentu unieważnia ocenę opartą na dawnych zakresach.
    invalidateSourceChecks();
    if (replacing || sourcesChanged) {
        QHash<QString, const core::Source*> before;
        if (!replacing) {
            for (const auto& source : project_.sources) {
                before.insert(QString::fromStdString(source.id), &source);
            }
        }
        QSet<QString> pending;
        for (const auto& source : project.sources) {
            const auto id = QString::fromStdString(source.id);
            const auto old = before.value(id);
            const bool pathChanged = !old
                || old->path != source.path || old->fileStamp != source.fileStamp
                || old->stillFileStamp != source.stillFileStamp;
            if (!replacing && pathChanged) {
                loadedAvailability_.remove(id);
                relink_->notices.remove(id);
            }
            if (replacing || (!relink_->expected(source) && pathChanged)
                || (!pathChanged && relink_->pending.contains(id))) {
                pending.insert(id);
            }
        }
        relink_->pending = std::move(pending);
    }
    bool previewSourceChanged = replacing;
    if (sourcesChanged && !previewSourceId_.isEmpty()) {
        const auto before = findSource(project_, previewSourceId_);
        const auto after = findSource(project, previewSourceId_);
        previewSourceChanged = after == project.sources.end()
            || before == project_.sources.end() || *before != *after;
    }
    auto previousSources = sourcesChanged ? std::move(project_.sources) : std::vector<core::Source>{};
    project_ = std::move(project);
    if (replacing || clipId || (!selectedVideoLayerClipId_.isEmpty()
        && !videoLayerIndex(project_, selectedVideoLayerClipId_.toStdString()))) {
        selectVideoLayerClip({});
    }
    if (replacing && hasCopiedClip()) {
        clipClipboard_ = {};
        emit clipClipboardChanged();
    }
    relink_->snapshot.reset();

    timelineDurationUs_ = end.wholeUs;
    lastFilmFrame_ = core::frameIndexAtOrAfter(end, fps) - 1;
    lastFilmTimeUs_ = lastFilmFrame_ >= 0
        ? std::max<qint64>(timelineDurationUs_ - 1, core::frameStartUs(lastFilmFrame_, fps)) : -1;

    if (replacing || clipId) {
        clipSelection_.clear();
        if (clipId && !clipId->empty()) {
            clipSelection_.push_back(*clipId);
        }
    }
    if (replacing || clipId || (!selectedCueId_.isEmpty()
        && !core::findCue(project_, selectedCueId_.toStdString()))) {
        selectedCueId_.clear();
    }
    refreshClipSelection();
    const bool sourceSelectionChanged = replacing || (sourcesChanged && !selectedSourceId_.isEmpty());
    if (sourceSelectionChanged && findSource(project_, selectedSourceId_) == project_.sources.end()) {
        selectedSourceId_.clear();
    }

    updatePreviewProject(filmTimeUs, previewSourceChanged, sourcesChanged);
    if (transcriptionInput_) {
        clearTranscription(tr("Projekt zmienił się. Ponów rozpoznawanie mowy."));
    }
    if (silenceInput_) {
        clearSilence(tr("Projekt zmienił się. Ponów wykrywanie ciszy."));
    }
    if (sceneInput_) {
        clearScenes(tr("Projekt zmienił się. Ponów wykrywanie scen."));
    }
    if (trackingInput_) {
        clearTracking(tr("Projekt zmienił się. Przeprowadź śledzenie ponownie."));
    }
    if (verticalInput_) {
        clearVertical(tr("Projekt zmienił się. Ponów analizę kadru."));
    }
    clipModel_.setProject(project_);
    if (sourcesChanged) {
        syncSources(replacing ? std::vector<core::Source>{} : std::move(previousSources));
    }
    setAppendError({});
    setAppendWarning({});
    setSplitError({});
    setRemoveError({});
    setLinkError({});
    if (sourceSelectionChanged) {
        emit selectedSourceChanged();
    }
    setAudioEditError({});
    setRateEditError({});
    setReverseEditError({});
    setFreezeFrameError({});
    setEffectsEditError({});
    setCueError({});
    emit selectedClipChanged();
    emit selectedCueChanged();
    emit timelineChanged();
    emit previewAvailabilityChanged();
    emit projectChanged();
    emit historyChanged();
    emit trimChanged();
    scheduleSourceChecks(replacing && !project_.sources.empty());
}

std::optional<qint64> EditorController::confirmedSplitTime(bool requireFrame) const
{
    if (hasClipGroup() || moveActive() || trim_ || trimPlaybackProject_
        || work_->stop.stop_requested() || previewMode_ != Film) {
        return std::nullopt;
    }
    if (!requireFrame && core::independentAudioClip(project_, selectedClipId_.toStdString())) {
        return cursorTimeUs_ >= 0 ? std::optional{cursorTimeUs_} : std::nullopt;
    }
    if (previewLoading_ || !previewError_.isEmpty() || !confirmedFrame_
        || (previewImage_.isNull() && !confirmedFrame_->surface.texture)
        || confirmedFrame_->revision != documentRevision_
        || !confirmedFrame_->projectIndex) {
        return std::nullopt;
    }
    if (playing() ? confirmedFrame_->generation != requestGeneration_
                  : confirmedFrame_->timeUs != requestedTimeUs_) {
        return std::nullopt;
    }

    // Swobodny seek zachowuje czas żądania. Cięcie zawsze trafia w siatkę Filmu.
    const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
    return core::frameStartUs(*confirmedFrame_->projectIndex, fps);
}

bool EditorController::canSplitSelectedClip() const
{
    const auto time = confirmedSplitTime();
    return time && splitTimeInsideSelectedClip(*time, false);
}

bool EditorController::splitTimeInsideSelectedClip(qint64 time, bool requireFrame) const
{
    const auto id = (selectedVideoLayerClipId_.isEmpty() ? selectedClipId_ : selectedVideoLayerClipId_).toStdString();
    const auto layer = videoLayerIndex(project_, id);
    const auto& clips = layer ? project_.videoLayers[*layer] : project_.clips;
    const auto clip = std::ranges::find(clips, id, &core::Clip::id);
    if (clip == clips.end()
        || (clip->track != core::TrackKind::Video
            && !(clip->track == core::TrackKind::Original && clip->linkId)
            && !core::independentAudioClip(project_, id))) {
        return false;
    }
    if ((clip->trimTiming || clip->reversed || clip->freezeFrame)
        && (requireFrame || clip->track == core::TrackKind::Video || clip->linkId)) {
        const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
        const auto cut = core::preciseFrameStart(*confirmedFrame_->projectIndex, fps);
        return clipStart(*clip) < cut && cut < core::clipEndTime(*clip);
    }
    return clip->startUs < time && time < core::clipEndUs(*clip);
}

bool EditorController::splitSelectedClip()
{
    const auto time = confirmedSplitTime();
    if (!time) {
        setSplitError(core::independentAudioClip(project_, selectedClipId_.toStdString())
            ? tr("Ustaw kursor wewnątrz klipu dźwięku w trybie Film.")
            : tr("Przejdź do trybu Film i poczekaj na wyświetlenie klatki."));
        return false;
    }
    const bool layer = !selectedVideoLayerClipId_.isEmpty();
    const auto& id = layer ? selectedVideoLayerClipId_ : selectedClipId_;
    auto result = core::splitClip(project_, id.toStdString(), *time);
    setSplitError(QString::fromStdString(result.error));
    if (!result.project) {
        return false;
    }

    auto error = checkEditSize(*result.project);
    if (!error.isEmpty()) {
        setSplitError(tr("Nie można podzielić klipu. %1").arg(error));
        return false;
    }
    const bool changed = layer ? apply(std::move(*result.project), &error, std::nullopt, *time)
        : apply(std::move(*result.project), &error, result.rightVideoClipId, *time);
    if (changed && layer) {
        selectVideoLayerClip(QString::fromStdString(result.rightVideoClipId));
    }
    setSplitError(std::move(error));
    return changed;
}

bool EditorController::insertFreezeFrame(const QString& clipId, qint64 durationUs)
{
    const auto fail = [this](QString reason) {
        setFreezeFrameError(std::move(reason));
        return false;
    };
    if (durationUs < core::minFreezeFrameDurationUs || durationUs > core::maxFreezeFrameDurationUs) {
        return fail(tr("Podaj długość zamrożenia od 0,1 do 60 s."));
    }
    const auto id = clipId.toStdString();
    const auto clip = std::ranges::find(project_.clips, id, &core::Clip::id);
    if (clipId != selectedClipId_ || !selectedVideoLayerClipId_.isEmpty() || clip == project_.clips.end()
        || clip->track != core::TrackKind::Video || clip->freezeFrame) {
        return fail(tr("Zaznacz nagranie wideo na ścieżce V1."));
    }
    const auto source = findSource(project_, QString::fromStdString(clip->sourceId));
    if (source == project_.sources.end() || source->isStill || !sourceUsable(*source)) {
        return fail(tr("Wybierz dostępne nagranie wideo na ścieżce V1."));
    }
    try {
        if (!canEditVideoLayers() || playing() || !confirmedSplitTime(true)
            || confirmedFrame_->timeUs != cursorTimeUs_) {
            return fail(tr("Zatrzymaj film w zaznaczonym ujęciu i poczekaj na wyświetlenie klatki."));
        }
        const auto& confirmed = *confirmedFrame_;
        const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
        const auto frameIndex = *confirmed.projectIndex;
        const bool onGrid = core::frameStartUs(frameIndex, fps) == confirmed.timeUs;
        const auto cut = onGrid ? core::preciseFrameStart(frameIndex, fps)
                                : core::PreciseTimeUs{confirmed.timeUs, {}};
        const core::ProjectEvaluator evaluator(project_);
        const auto plan = onGrid ? evaluator.evaluateFrame(frameIndex) : evaluator.evaluate(cut.wholeUs);
        if (plan && plan->transition) {
            return fail(tr("Wybierz klatkę poza przejściem między ujęciami."));
        }
        if (confirmed.clipId != clipId.toUtf8() || confirmed.sourceId != QByteArray::fromStdString(source->id)
            || confirmed.sourceStreamIndex != clip->streamIndex || !confirmed.sourceIndex
            || *confirmed.sourceIndex < 0 || !confirmed.sourcePresentationPts || !confirmed.sourceTimeUs) {
            return fail(tr("Ustaw kursor na klatce źródła zaznaczonego ujęcia na V1."));
        }
        const auto file = media::checkSourceFile(source->path, relink_->expected(*source), true);
        if (!file.lease) {
            return fail(file.error);
        }
        const core::FrozenFrame frame{
            {static_cast<std::uint64_t>(*confirmed.sourceIndex), confirmed.sourcePts,
             confirmed.sourcePresentationPts, *confirmed.sourceTimeUs},
            confirmed.sourceTimeBaseNum, confirmed.sourceTimeBaseDen};
        auto edit = core::insertFreezeFrame(project_, id, cut, frame, durationUs);
        if (!edit.project) {
            return fail(QString::fromStdString(edit.error));
        }
        if (auto error = checkEditSize(*edit.project); !error.isEmpty()) {
            return fail(std::move(error));
        }
        QString error;
        const bool changed = apply(std::move(*edit.project), &error, std::move(edit.clipId), cut.wholeUs);
        setFreezeFrameError(std::move(error));
        return changed;
    } catch (const std::exception& error) {
        return fail(QString::fromUtf8(error.what()));
    }
}

bool EditorController::setFreezeFrameDuration(const QString& clipId, qint64 durationUs)
{
    if (!canEditVideoLayers() || hasClipGroup()) {
        setFreezeFrameError(tr("Zakończ bieżącą operację na osi przed zmianą długości zamrożenia."));
        return false;
    }
    auto edit = core::resizeFreezeFrame(project_, clipId.toStdString(), durationUs);
    if (!edit.project) {
        setFreezeFrameError(QString::fromStdString(edit.error));
        return false;
    }
    if (*edit.project == project_) {
        setFreezeFrameError({});
        return true;
    }
    QString error;
    const bool changed = apply(std::move(*edit.project), &error, std::move(edit.clipId));
    setFreezeFrameError(std::move(error));
    return changed;
}

bool EditorController::canRippleTrimToPlayhead() const
{
    if (!selectedVideoLayerClipId_.isEmpty()) {
        return false;
    }
    const auto time = confirmedSplitTime(true);
    return time && splitTimeInsideSelectedClip(*time, true);
}

bool EditorController::rippleTrimToPlayhead(bool trimStart)
{
    if (!selectedVideoLayerClipId_.isEmpty()) {
        return false;
    }
    const auto time = confirmedSplitTime(true);
    if (!time || !splitTimeInsideSelectedClip(*time, true)) {
        return false;
    }

    // Podział i domknięcie przygotowują kopie. Historia otrzymuje dopiero wspólny wynik.
    const auto id = selectedClipId_.toStdString();
    const auto split = core::splitClip(project_, id, *time);
    if (!split.project) {
        setSplitError(QString::fromStdString(split.error));
        return false;
    }

    auto removed = core::removeClip(*split.project, trimStart ? id : split.rightVideoClipId, true);
    if (!removed) {
        setSplitError(QString::fromStdString(removed.error));
        return false;
    }

    QString error;
    const bool changed = apply(std::move(*removed.project), &error, core::Id{}, *time);
    setSplitError(std::move(error));
    return changed;
}

bool EditorController::appendSelectedSource()
{
    return appendSource(selectedSourceId_);
}

bool EditorController::requestPreview(qint64 timeUs)
{
    const auto started = diagnostics::MetricsClock::now();
    if (timeUs < 0 || timeUs > lastFilmTimeUs_ || work_->stop.stop_requested()) {
        return false;
    }
    cancelTrim();
    if (trimPlaybackProject_) {
        pause();
    }
    switchPreviewMode(Film);
    stepper_.reset();
    stepsAfterSeek_ = false;
    resumeAfterSteps_ = false;
    return submitPreview(timeUs, false, 1, started);
}

QString EditorController::previewSourceName() const
{
    const auto source = findSource(project_, previewSourceId_);
    return source == project_.sources.end() ? QString{}
        : QString::fromStdWString(source->path.filename().wstring());
}

bool EditorController::canPreview() const noexcept
{
    if (previewMode_ == Film) {
        return timelineDurationUs_ > 0;
    }
    const auto source = findSource(project_, previewSourceId_);
    return previewSourceStream_ && source != project_.sources.end() && sourceUsable(*source);
}

qint64 EditorController::projectFrameIndex() const noexcept
{
    return confirmedFrame_ ? confirmedFrame_->projectIndex.value_or(-1) : -1;
}

qint64 EditorController::sourceFrameIndex() const noexcept
{
    return confirmedFrame_ ? confirmedFrame_->sourceIndex.value_or(-1) : -1;
}

QVariant EditorController::sourcePts() const
{
    return confirmedFrame_ && confirmedFrame_->sourcePts
        ? QVariant::fromValue(static_cast<qint64>(*confirmedFrame_->sourcePts)) : QVariant{};
}

QVariant EditorController::sourcePresentationPts() const
{
    return confirmedFrame_ && confirmedFrame_->sourcePresentationPts
        ? QVariant::fromValue(static_cast<qint64>(*confirmedFrame_->sourcePresentationPts)) : QVariant{};
}

QVariant EditorController::sourceTimeUs() const
{
    return confirmedFrame_ && confirmedFrame_->sourceTimeUs
        ? QVariant::fromValue(static_cast<qint64>(*confirmedFrame_->sourceTimeUs)) : QVariant{};
}

int EditorController::sourceTimeBaseNum() const noexcept
{
    return confirmedFrame_ ? confirmedFrame_->sourceTimeBaseNum : 0;
}

int EditorController::sourceTimeBaseDen() const noexcept
{
    return confirmedFrame_ ? confirmedFrame_->sourceTimeBaseDen : 1;
}

QString EditorController::frameSourceName() const
{
    return confirmedFrame_ ? confirmedFrame_->sourceName : QString{};
}

QVariantMap EditorController::sourceRange() const
{
    QVariantMap display;
    const auto active = ranges_->bySource.constFind(previewSourceId_);
    if (active == ranges_->bySource.cend() || !previewSourceStream_) {
        return display;
    }

    display.insert(QStringLiteral("inIndex"), active->in.index);
    display.insert(QStringLiteral("outIndex"), active->out.index);
    if (active->in.point) {
        display.insert(QStringLiteral("inTimeUs"), static_cast<qint64>(active->in.point->timeUs));
    }
    if (active->out.point) {
        display.insert(QStringLiteral("outTimeUs"), static_cast<qint64>(active->out.point->timeUs));
    }

    QString message;
    bool valid = false;
    const auto first = active->in.index;
    const auto last = active->out.index;
    const auto bounds = active->bounds(previewSourceStream_->index);
    if (first >= 0 && last >= 0 && last < first) {
        message = tr("O jest przed I. Ustaw ponownie początek lub koniec zakresu.");
    } else if (!active->in.error.isEmpty() || !active->out.error.isEmpty()) {
        message = tr("Nie można ustalić granic zakresu. %1")
            .arg(active->in.error.isEmpty() ? active->out.error : active->in.error);
    } else if (bounds) {
        message = QString::fromStdString(core::validateFrameRange(*bounds));
        if (message.isEmpty()) {
            valid = true;
            display.insert(QStringLiteral("durationUs"), static_cast<qint64>(bounds->durationUs()));
            display.insert(QStringLiteral("endTimeUs"), static_cast<qint64>(bounds->end.timeUs));
        }
    } else if (active->in.point && active->out.point && active->end) {
        message = tr("Granice mają różne podstawy czasu. Wyczyść zakres i ustaw je ponownie.");
    } else {
        message = tr("Ustalanie granic zakresu…");
    }
    if (first >= 0 && last >= first) {
        display.insert(QStringLiteral("frameCount"), static_cast<quint64>(last - first) + 1);
    }
    display.insert(QStringLiteral("valid"), valid);
    display.insert(QStringLiteral("message"), message);
    return display;
}

QImage EditorController::sourceInThumbnail() const
{
    const auto active = ranges_->bySource.constFind(previewSourceId_);
    return active == ranges_->bySource.cend() ? QImage{} : active->in.thumbnail;
}

QImage EditorController::sourceOutThumbnail() const
{
    const auto active = ranges_->bySource.constFind(previewSourceId_);
    return active == ranges_->bySource.cend() ? QImage{} : active->out.thumbnail;
}

bool EditorController::canMarkSourceFrame() const
{
    const auto source = findSource(project_, previewSourceId_);
    return source != project_.sources.end() && !source->isStill && previewMode_ == Source && previewSourceStream_ && !work_->stop.stop_requested()
        && !playing() && !previewLoading_ && previewError_.isEmpty() && confirmedFrame_
        && confirmedFrame_->revision == documentRevision_
        && confirmedFrame_->sourceIndex && !previewImage_.isNull();
}

bool EditorController::markSourceEdge(bool out)
{
    if (!canMarkSourceFrame()) {
        return false;
    }
    setAppendError({});
    setAppendWarning({});
    frameWorker_->cancelRangeEdge();
    ranges_->waitingOut.reset();
    auto& active = ranges_->bySource[previewSourceId_];
    auto& edge = out ? active.out : active.in;
    edge = {};
    edge.index = *confirmedFrame_->sourceIndex;
    edge.timeBaseNum = confirmedFrame_->sourceTimeBaseNum;
    edge.timeBaseDen = confirmedFrame_->sourceTimeBaseDen;
    edge.thumbnail = previewImage_.scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    edge.marked = true;
    if (confirmedFrame_->sourceTimeUs) {
        edge.point = core::SourceFramePoint{static_cast<std::uint64_t>(edge.index),
            confirmedFrame_->sourcePts, confirmedFrame_->sourcePresentationPts, *confirmedFrame_->sourceTimeUs};
    } else {
        edge.error = tr("Brak wiarygodnego czasu prezentacji oznaczonej klatki.");
    }
    edge.attempted = !out || !edge.point;
    if (out) {
        active.end.reset();
    }
    emit sourceRangeChanged();
    requestRangeEdges();
    return true;
}

bool EditorController::markSourceIn()
{
    return markSourceEdge(false);
}

bool EditorController::markSourceOut()
{
    return markSourceEdge(true);
}

bool EditorController::goToSourceEdge(bool out)
{
    const auto active = ranges_->bySource.constFind(previewSourceId_);
    if (previewMode_ != Source || active == ranges_->bySource.cend()) {
        return false;
    }
    return requestSourceFrame(out ? active->out.index : active->in.index);
}

bool EditorController::goToSourceIn()
{
    return goToSourceEdge(false);
}

bool EditorController::goToSourceOut()
{
    return goToSourceEdge(true);
}

void EditorController::clearSourceRange()
{
    if (previewMode_ != Source || !previewSourceStream_ || work_->stop.stop_requested()) {
        return;
    }
    setAppendError({});
    setAppendWarning({});
    frameWorker_->cancelRangeEdge();
    ranges_->waitingOut.reset();
    auto& active = ranges_->bySource[previewSourceId_];
    active.in = {};
    active.out = {};
    active.end.reset();
    emit sourceRangeChanged();
    requestRangeEdges();
}

void EditorController::requestRangeEdges()
{
    if (previewMode_ != Source || !previewSourceStream_ || ranges_->waitingOut
        || work_->stop.stop_requested()) {
        return;
    }
    const auto source = findSource(project_, previewSourceId_);
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return;
    }
    const auto& active = ranges_->bySource[previewSourceId_];
    if (active.in.attempted && active.out.attempted) {
        return;
    }
    const bool out = active.in.attempted;
    const auto& edge = out ? active.out : active.in;
    ranges_->waitingOut = out;
    frameWorker_->requestRangeEdge({++ranges_->token,
        {source->path, *previewSourceStream_, std::max<qint64>(edge.index, 0),
         availabilityOf(*source), relink_->expected(*source)},
        out && !edge.marked, out, edge.thumbnail.isNull()});
}

void EditorController::finishRangeEdge()
{
    auto ready = frameWorker_->takeRangeEdge();
    if (ready && trim_ && ready->token == ranges_->token) {
        finishTrimPreview(std::move(*ready));
        return;
    }
    if (!ready || !ranges_->waitingOut || ready->token != ranges_->token
        || previewMode_ != Source || work_->stop.stop_requested()) {
        return;
    }
    const bool out = *ranges_->waitingOut;
    ranges_->waitingOut.reset();
    auto& active = ranges_->bySource[previewSourceId_];
    auto& edge = out ? active.out : active.in;
    edge.attempted = true;
    edge.index = ready->index.value_or(edge.index);
    edge.error = std::move(ready->error);
    if (edge.marked && edge.point && ready->point
        && (*edge.point != *ready->point || edge.timeBaseNum != ready->timeBaseNum
            || edge.timeBaseDen != ready->timeBaseDen)) {
        edge.error = tr("Klatka w pliku różni się od oznaczonej. Ustaw znacznik ponownie.");
    }
    if (!edge.marked) {
        edge.point = ready->point;
        edge.timeBaseNum = ready->timeBaseNum;
        edge.timeBaseDen = ready->timeBaseDen;
    }
    if (!ready->thumbnail.isNull()) {
        edge.thumbnail = std::move(ready->thumbnail);
    }
    if (out) {
        active.end = ready->end;
    }
    if (ready->count) {
        setSourceFrameCount(*ready->count);
    }
    emit sourceRangeChanged();
    requestRangeEdges();
}

bool EditorController::appendSourceRange()
{
    if (previewMode_ != Source || !previewSourceStream_ || relinking() || work_->stop.stop_requested()) {
        return false;
    }
    const auto source = findSource(project_, previewSourceId_);
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        setAppendError(tr("Nie można dodać zakresu. Przywróć lub wskaż plik źródła."));
        return false;
    }
    const auto display = sourceRange();
    if (!display.value(QStringLiteral("valid")).toBool()) {
        setAppendError(tr("Nie udało się dodać zakresu. %1")
                       .arg(display.value(QStringLiteral("message")).toString()));
        return false;
    }
    const auto bounds = ranges_->bySource.constFind(previewSourceId_)->bounds(previewSourceStream_->index);
    auto result = editWithSource(project_, &*source, [&](const core::Project& base) {
        return core::appendFrameRange(base, source->id, *bounds);
    });
    if (!result) {
        setAppendError(QString::fromStdString(result.error));
        return false;
    }

    const auto start = core::projectEndTime(project_);
    const core::Rate fps(result.project->profile.fpsNum, result.project->profile.fpsDen);
    const bool hasOutputFrame = result.warning.empty();
    const auto firstTime = hasOutputFrame ? core::frameStartUs(core::frameIndexAtOrAfter(start, fps), fps) : -1;
    QString error;
    const bool changed = apply(std::move(*result.project), &error, std::move(result.videoClipId),
                               hasOutputFrame ? std::optional<qint64>{firstTime} : std::nullopt);
    setAppendError(std::move(error));
    if (changed) {
        setAppendWarning(QString::fromStdString(result.warning));
    }
    return changed;
}

bool EditorController::previewWindowInteractionBlocked() const
{
    return QGuiApplication::modalWindow() || QGuiApplication::mouseButtons() != Qt::NoButton;
}

bool EditorController::isTextEditing(QObject* focusItem) const
{
    for (auto* item = focusItem; item; item = item->parent()) {
        if (item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit")
            || (item->inherits("QQuickSpinBox") && item->property("editable").toBool())) {
            return true;
        }
    }
    return false;
}

bool EditorController::openSource(const QString& sourceId)
{
    const auto source = findSource(project_, sourceId);
    if (source == project_.sources.end() || work_->stop.stop_requested()) {
        return false;
    }
    const auto id = QString::fromStdString(source->id);
    selectSource(id);
    if (!sourceUsable(*source)) {
        setAppendError(tr("Nie można otworzyć źródła. Poczekaj na sprawdzenie lub wskaż działającą kopię."));
        return false;
    }
    if (id == previewSourceId_) {
        showSource();
        return true;
    }
    const auto index = core::defaultStreamIndex(*source, core::TrackKind::Video);
    const auto stream = index ? std::ranges::find(source->streams, *index, &core::Stream::index)
                              : source->streams.end();

    const bool alreadySource = previewMode_ == Source;
    if (alreadySource) {
        pause();
        setAudioNotice({});
        frameWorker_->cancel();
        stepper_.reset();
        stepsAfterSeek_ = false;
        resumeAfterSteps_ = false;
        clearPreviewFrame();
    }
    frameWorker_->cancelRangeEdge();
    ranges_->waitingOut.reset();
    if (auto old = ranges_->bySource.find(previewSourceId_); old != ranges_->bySource.end()) {
        // Zachowaj granice i pozycję. Miniatury tylko dla aktywnego źródła.
        old->in.thumbnail = {};
        old->out.thumbnail = {};
        old->in.attempted = false;
        old->out.attempted = false;
    }
    previewSourceId_ = id;
    previewSourceStream_ = stream != source->streams.end() ? std::optional{*stream} : std::nullopt;
    const auto& active = ranges_->bySource[id];
    sourcePosition_ = active.position;
    sourceRequestedIndex_ = active.position;
    setSourceFrameCount(active.count);
    setAppendWarning({});
    if (alreadySource) {
        emit previewModeChanged();
        emit previewAvailabilityChanged();
    } else {
        switchPreviewMode(Source);
    }
    emit sourceRangeChanged();
    if (previewSourceStream_) {
        const bool submitted = submitSource(std::max<qint64>(sourcePosition_, 0));
        requestRangeEdges();
        return submitted;
    }
    ++requestGeneration_;
    requestedTimeUs_ = -1;
    previewLoading_ = false;
    previewError_ = tr("Ten plik nie zawiera obrazu. Wybierz nagranie wideo.");
    emit previewRequestChanged();
    emit previewStatusChanged();
    return true;
}

void EditorController::showSource()
{
    if (previewMode_ == Source || work_->stop.stop_requested()) {
        return;
    }
    switchPreviewMode(Source);
    const auto source = findSource(project_, previewSourceId_);
    if (source != project_.sources.end() && !sourceUsable(*source)) {
        previewError_ = tr("Nie można odczytać źródła. Przywróć lub wskaż plik.");
        emit previewStatusChanged();
        return;
    }
    if (previewSourceStream_) {
        submitSource(std::max<qint64>(sourcePosition_, 0));
        requestRangeEdges();
    } else if (!previewSourceId_.isEmpty()) {
        previewError_ = tr("Ten plik nie zawiera obrazu. Wybierz nagranie wideo.");
        emit previewStatusChanged();
    }
}

void EditorController::showFilm()
{
    if (previewMode_ == Film || work_->stop.stop_requested()) {
        return;
    }
    switchPreviewMode(Film);
    if (timelineDurationUs_ > 0) {
        submitPreview(std::clamp<qint64>(filmPositionUs_, 0, lastFilmTimeUs_), false);
    }
}

void EditorController::switchPreviewMode(PreviewMode mode)
{
    if (mode == previewMode_) {
        return;
    }
    clearColorComparison();
    cancelTrim();
    pause();
    setAudioNotice({});
    frameWorker_->cancel();
    frameWorker_->cancelRangeEdge();
    ranges_->waitingOut.reset();
    stepper_.reset();
    stepsAfterSeek_ = false;
    resumeAfterSteps_ = false;
    previewMode_ = mode;
    ++requestGeneration_;
    requestedTimeUs_ = -1;
    previewLoading_ = false;
    previewError_.clear();
    clearPreviewFrame();
    emit previewModeChanged();
    emit previewAvailabilityChanged();
    emit previewRequestChanged();
    emit previewStatusChanged();
}

void EditorController::clearPreviewFrame()
{
    closePlaybackMetrics();
    pausedReadback_.reset();
    confirmedFrame_.reset();
    framePlaybackSlot_.reset();
    frameRequestedAt_.reset();
    previewImage_ = {};
    previewUsesProxy_ = false;
    frameTimeUs_ = -1;
    frameGeneration_ = 0;
    frameRevision_ = 0;
    emit previewFrameChanged();
}

void EditorController::setSourceFrameCount(qint64 count)
{
    if (!previewSourceId_.isEmpty()) {
        ranges_->bySource[previewSourceId_].count = count;
    }
    if (count != sourceFrameCount_) {
        sourceFrameCount_ = count;
        emit sourceFrameCountChanged();
    }
}

bool EditorController::requestSourceFrame(qint64 index)
{
    const auto started = diagnostics::MetricsClock::now();
    if (index < 0 || work_->stop.stop_requested()) {
        return false;
    }
    showSource();
    pause();
    stepper_.reset();
    stepsAfterSeek_ = false;
    resumeAfterSteps_ = false;
    return submitSource(index, 1, started);
}

bool EditorController::submitSource(qint64 index, int direction, diagnostics::MetricsClock::time_point started)
{
    const auto source = findSource(project_, previewSourceId_);
    if (!previewSourceStream_ || source == project_.sources.end() || !sourceUsable(*source)
        || sourceFrameCount_ == 0) {
        return false;
    }
    if (sourceFrameCount_ > 0) {
        index = std::min(index, sourceFrameCount_ - 1);
    }
    sourceRequestedIndex_ = index;
    requestedTimeUs_ = -1; // PTS celu jest znany dopiero po odczycie indeksu.
    ++requestGeneration_;
    stampPreviewRequest(index, started);
    previewLoading_ = !playing() || !confirmedFrame_;
    previewError_.clear();
    playbackProxy_ = resolvedPlaybackProxy();
    frameWorker_->requestFrame({{}, -1, documentRevision_, requestGeneration_, true,
        preview::SourceFrameTarget{source->path, *previewSourceStream_, index,
            availabilityOf(*source), relink_->expected(*source)}, {}, {}, direction, requestQuality(), playbackProxy_,
        livePlayback_ && sourcePlaybackStart_ ? previewVideoDevice_ : nullptr});
    emit previewRequestChanged();
    emit previewStatusChanged();
    return true;
}

bool EditorController::submitPreview(qint64 timeUs, bool frameStep, int direction,
                                     diagnostics::MetricsClock::time_point started)
{
    if (timeUs < 0 || timeUs > lastFilmTimeUs_ || work_->stop.stop_requested()) {
        return false;
    }

    const bool wasPlaying = playing();
    if (wasPlaying) {
        stopPlayback();
    } else {
        audioOutput_.stop();
        updateAudioMeter();
        closePlaybackMetrics();
    }
    setAudioNotice({});
    requestedTimeUs_ = timeUs;
    ++requestGeneration_;
    previewLoading_ = true;
    previewError_.clear();
    if (!previewProject_) {
        previewProject_ = std::make_shared<const core::Project>(mediaSnapshot(project_));
    }
    const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
    const auto index = std::min<qint64>(lastFilmFrame_, preview::PlaybackClock::frameIndexAt(timeUs, fps));
    stampPreviewRequest(index, started);
    preview::FrameRequest request{previewProject_, timeUs, documentRevision_, requestGeneration_, true,
                                  {}, index, lastFilmFrame_, direction, requestQuality()};
    request.videoDevice = previewVideoDevice_;
    request.bypassEffectsClipId = colorComparisonClipId_;
    frameWorker_->requestFrame(std::move(request));
    if (!frameStep) {
        setCursorTime(timeUs);
    }
    if (wasPlaying) {
        emit playingChanged();
    }
    emit previewRequestChanged();
    emit previewStatusChanged();
    return true;
}

bool EditorController::play()
{
    if (stepper_.busy() && !playing()) {
        resumeAfterSteps_ = true;
        return true;
    }
    if (!beginPlayback(preview::PlaybackClock::Clock::now(), true)) {
        return false;
    }
    if (playing()) {
        playbackTimer_.start();
    }
    return true;
}

bool EditorController::playAt(preview::PlaybackClock::TimePoint now)
{
    return beginPlayback(now, false);
}

bool EditorController::beginPlayback(preview::PlaybackClock::TimePoint now, bool live)
{
    const auto started = diagnostics::MetricsClock::now();
    if (playing() || !canPreview() || work_->stop.stop_requested() || stepper_.busy()) {
        return false;
    }
    clearColorComparison();
    audioOutput_.stop();
    updateAudioMeter();
    livePlayback_ = live;
    restartQualitySampling();
    if (previewMode_ == Source) {
        closePlaybackMetrics();
        sourcePlaybackStart_ = now;
        sourcePlaybackNow_ = now;
        sourcePlaybackNeedsAnchor_ = previewLoading_ || !confirmedFrame_
            || !confirmedFrame_->sourceTimeUs;
        sourcePlaybackStartUs_ = sourcePlaybackNeedsAnchor_ ? 0 : *confirmedFrame_->sourceTimeUs;
        if (!sourcePlaybackNeedsAnchor_) {
            qualitySourceWindowStartUs_ = sourcePlaybackStartUs_;
        }
        const auto startIndex = sourcePlaybackNeedsAnchor_ ? std::max<qint64>(sourceRequestedIndex_, 0)
            : sourceFrameIndex() + 1;
        if (!submitSource(startIndex)) {
            stopPlayback();
            return false;
        }
        if (live && sourcePlaybackStart_ && !sourcePlaybackNeedsAnchor_ && confirmedFrame_) {
            startSourceAudio(sourcePlaybackStartUs_, confirmedFrame_->sourceEndUs);
        }
        setAudioNotice({});
        emit playingChanged();
        return true;
    }

    if (!previewProject_) {
        previewProject_ = std::make_shared<const core::Project>(mediaSnapshot(project_));
    }
    const auto& snapshot = trimPlaybackProject_ ? trimPlaybackProject_ : previewProject_;
    const core::Rate fps(snapshot->profile.fpsNum, snapshot->profile.fpsDen);
    const auto end = trimPlaybackTo_.value_or(core::projectEndTime(*snapshot));
    const auto startUs = trimPlaybackFrom_ ? trimPlaybackFrom_->wholeUs : std::clamp<qint64>(
        cursorTimeUs_ >= 0 ? cursorTimeUs_ : requestedTimeUs_, 0, lastFilmTimeUs_);
    const auto startIndex = std::min(core::frameIndexAtOrAfter(end, fps) - 1,
        preview::PlaybackClock::frameIndexAt(startUs, fps));
    const auto frameStart = core::frameStartUs(startIndex, fps);
    if (trimPlaybackProject_) {
        clearPreviewFrame();
    }
    playbackClock_.emplace(fps, end, live ? startUs : frameStart, now);
    pausedReadback_.reset();
    playbackTargetIndex_ = startIndex;
    requestedTimeUs_ = frameStart;
    ++requestGeneration_;
    playbackFrameSlot_ = previewMetrics_.beginPlayback(startIndex);
    // Pozycja audio zaczyna się na kursorze i stoi do chwili startu urządzenia.
    sampleFilmQuality(now, live ? preview::AutoPreviewQuality::Time{playbackClock_->startTimeUs()}
                                 : std::chrono::duration_cast<preview::AutoPreviewQuality::Time>(
                                       now.time_since_epoch()));
    stampPreviewRequest(startIndex, started);
    previewLoading_ = !confirmedFrame_;
    previewError_.clear();
    playbackProxy_ = resolvedPlaybackProxy();
    frameWorker_->startPlayback({snapshot, documentRevision_, requestGeneration_,
        startIndex, playbackClock_->lastFrameIndex(), true, requestQuality(), playbackProxy_,
        live && !trimPlaybackProject_ ? previewVideoDevice_ : nullptr});
    setAudioNotice({});
    setCursorTime(frameTimeUs_);
    emit previewRequestChanged();
    emit previewStatusChanged();
    emit playingChanged();
    return true;
}

void EditorController::advancePlayback(preview::PlaybackClock::TimePoint now)
{
    if (!playing()) {
        return;
    }
    if (audioPlayback_) {
        const auto audio = audioOutput_.diagnostics();
        updateAudioMeter(audio.playedPeakBeforeLimit, audio.playedClipping);
        setAudioNotice(audio.notice);
        if (!playing()) {
            return;
        }
    }
    if (sourcePlaybackStart_) {
        sourcePlaybackNow_ = now;
        finishSourcePlayback(now);
        return;
    }
    if (livePlayback_ && !audioPlayback_) {
        return; // Pierwszy obraz wyznacza gotowość do startu dźwięku.
    }
    const auto audioPositionUs = audioPlayback_ ? audioOutput_.positionAt(now) : 0;
    const bool scenePaced = usesScenePlayback();
    if (!scenePaced) {
        advanceFilmPlayback(now, audioPositionUs);
    }
    if (audioPlayback_) {
        sampleFilmQuality(now, preview::AutoPreviewQuality::Time{audioPositionUs});
    } else if (!playbackAtEnd_) {
        sampleFilmQuality(now, std::chrono::duration_cast<preview::AutoPreviewQuality::Time>(
                                   now.time_since_epoch()));
    }
    if (playbackClock_ && playbackAtEnd_ && playbackPresentedIndex_ == playbackClock_->lastFrameIndex()
        && (!scenePaced || scenePlaybackSwapSerial_ == previewFrameSerial_)) {
        stopPlayback(true);
        restoreTrimPlayback();
        confirmOriginalAfterPlayback();
        emit playingChanged();
    }
}

bool EditorController::usesScenePlayback() const
{
    return livePlayback_ && playbackClock_ && !trimPlaybackProject_ && previewView_
        && previewView_->isVisible() && previewView_->opacity() > 0 && previewView_->window()
        && previewView_->window()->isExposed();
}

void EditorController::syncFilmPlayback()
{
    if (audioPlayback_) {
        const auto now = preview::PlaybackClock::Clock::now();
        advanceFilmPlayback(now, audioOutput_.positionAt(now));
    }
    if (usesScenePlayback()) {
        finishPreview(true);
    }
}

void EditorController::advanceFilmPlayback(preview::PlaybackClock::TimePoint now, qint64 audioPositionUs)
{
    const auto position = audioPlayback_ ? playbackClock_->positionAtTime(audioPositionUs)
                                         : playbackClock_->positionAt(now);
    playbackAtEnd_ = playbackAtEnd_ || position.atEnd;
    if (position.frameIndex > playbackTargetIndex_) {
        previewMetrics_.expectThrough(position.frameIndex);
        stampPreviewRequest(position.frameIndex, diagnostics::MetricsClock::now());
        playbackTargetIndex_ = position.frameIndex;
        requestedTimeUs_ = position.frameTimeUs;
        frameWorker_->advancePlayback(position.frameIndex);
        emit previewRequestChanged();
    }
}

void EditorController::stopPlayback(bool reachedEnd)
{
    playbackTimer_.stop();
    restartQualitySampling();
    if (!reachedEnd) {
        audioOutput_.stop();
        updateAudioMeter();
        closePlaybackMetrics();
    }
    livePlayback_ = false;
    audioPlayback_ = false;
    sourceAudioWaitingForEnd_ = false;
    playbackClock_.reset();
    playbackTargetIndex_ = -1;
    playbackPresentedIndex_.reset();
    playbackAtEnd_ = false;
    sourcePlaybackStart_.reset();
    sourcePlaybackNeedsAnchor_ = false;
    nextSourceFrame_.reset();
    sourcePlaybackEndUs_.reset();
    playbackProxy_.reset();
    playbackAutoResolver_.select({});
    frameWorker_->cancel();
}

preview::AudioOutputDiagnostics EditorController::audioDiagnostics() const
{
    return audioOutput_.diagnostics();
}

void EditorController::setAudioDeviceUnavailableForTesting(bool unavailable)
{
    audioOutput_.setDeviceUnavailableForTesting(unavailable);
}

void EditorController::setDefaultDeviceChangedForTesting(bool changed)
{
    audioOutput_.setDefaultDeviceChangedForTesting(changed);
}

void EditorController::setAudioNotice(QString notice)
{
    if (audioNotice_ != notice) {
        audioNotice_ = std::move(notice);
        emit audioNoticeChanged();
    }
}

void EditorController::setRateEditError(QString error)
{
    if (rateEditError_ != error) {
        rateEditError_ = std::move(error);
        emit rateEditErrorChanged();
    }
}

void EditorController::setReverseEditError(QString error)
{
    if (reverseEditError_ != error) {
        reverseEditError_ = std::move(error);
        emit reverseEditErrorChanged();
    }
}

void EditorController::setCueError(QString error)
{
    if (cueError_ != error) {
        cueError_ = std::move(error);
        emit cueErrorChanged();
    }
}

void EditorController::setAudioEditError(QString error)
{
    if (audioEditError_ != error) {
        audioEditError_ = std::move(error);
        emit audioEditErrorChanged();
    }
}

void EditorController::updateAudioMeter(audio::StereoPeak peak, bool clipping)
{
    if (audioPeak_ != peak || audioClipping_ != clipping) {
        audioPeak_ = peak;
        audioClipping_ = clipping;
        emit audioMeterChanged();
    }
}

void EditorController::pause()
{
    pausePlayback(false);
}

void EditorController::pausePlayback(bool reachedEnd)
{
    if (!playing()) {
        audioOutput_.stop();
        updateAudioMeter();
        if (!reachedEnd) {
            closePlaybackMetrics();
        }
        return;
    }
    stopPlayback(reachedEnd);
    ++requestGeneration_;
    requestedTimeUs_ = frameTimeUs_;
    if (previewMode_ == Source) {
        sourceRequestedIndex_ = sourcePosition_;
    }
    previewLoading_ = false;
    restoreTrimPlayback();
    confirmOriginalAfterPlayback();
    emit previewRequestChanged();
    emit previewStatusChanged();
    emit playingChanged();
}

void EditorController::togglePlayback()
{
    if (trim_ && trim_->audio) {
        playAroundTrim();
        return;
    }
    if (playing()) {
        pause();
    } else {
        play();
    }
}

bool EditorController::stepFrame(int direction)
{
    if (trim_) {
        return stepTrim(direction);
    }
    if (trimPlaybackProject_) {
        pause();
    }
    const auto started = diagnostics::MetricsClock::now();
    if ((direction != -1 && direction != 1) || !canPreview()
        || work_->stop.stop_requested()) {
        return false;
    }
    const bool wasPlaying = playing();
    const auto anchor = previewMode_ == Source ? sourceFrameIndex() : projectFrameIndex();
    if (wasPlaying) {
        pause();
        if (previewMode_ == Film) {
            setCursorTime(frameTimeUs_);
        }
    } else {
        audioOutput_.stop();
        updateAudioMeter();
    }
    if (!stepper_.busy()) {
        stepper_.reset(anchor);
        stepsAfterSeek_ = previewLoading_ && !wasPlaying;
    }
    if (!stepper_.enqueueAt(direction, started)) {
        return false;
    }
    dispatchStep();
    return true;
}

bool EditorController::jumpToPreviewEdge(bool end)
{
    if (!canPreview() || trimActive() || moveActive())
        return false;
    if (previewMode_ == Source)
        return requestSourceFrame(end ? sourceFrameCount_ - 1 : 0);

    pause();
    return requestPreview(end ? lastFilmTimeUs_ : 0);
}

void EditorController::dispatchStep()
{
    if (stepsAfterSeek_ || stepper_.inFlight()) {
        return;
    }
    if (previewMode_ == Source) {
        const auto last = sourceFrameCount_ >= 0
            ? std::optional<std::int64_t>{sourceFrameCount_ - 1} : std::nullopt;
        if (const auto index = stepper_.nextTarget(last)) {
            if (!submitSource(*index, stepper_.activeDirection(), stepper_.activeRequestTime())) {
                stepper_.reset(sourceFrameIndex());
            }
        }
    } else {
        const core::Rate fps(project_.profile.fpsNum, project_.profile.fpsDen);
        if (const auto index = stepper_.nextTarget(lastFilmFrame_)) {
            submitPreview(core::frameStartUs(*index, fps), true, stepper_.activeDirection(),
                          stepper_.activeRequestTime());
        }
    }
    if (!stepper_.busy() && std::exchange(resumeAfterSteps_, false)) {
        play();
    }
}

void EditorController::setCursorTime(qint64 timeUs)
{
    if (cursorTimeUs_ != timeUs) {
        cursorTimeUs_ = timeUs;
        emit cursorTimeChanged();
    }
}

bool EditorController::seekTimeline(qreal contentX, qreal x, qreal pixelsPerSecond)
{
    if (timelineDurationUs_ <= 0 || !std::isfinite(contentX) || !std::isfinite(x)
        || !std::isfinite(pixelsPerSecond) || pixelsPerSecond <= 0) {
        return false;
    }
    const qreal timeUs = (contentX + x) * 1'000'000 / pixelsPerSecond;
    const qint64 lastUs = lastFilmTimeUs_;
    if (timeUs >= static_cast<qreal>(lastUs)) {
        return requestPreview(lastUs);
    }
    return requestPreview(std::min<qint64>(lastUs, std::llround(std::max<qreal>(0, timeUs))));
}

QString EditorController::previewTimecode() const
{
    if (!confirmedFrame_ || (previewMode_ == Source && !confirmedFrame_->sourceTimeUs)) {
        return QStringLiteral("--:--:--.------");
    }
    const qint64 units = previewMode_ == Source ? 1'000 : 1'000'000;
    const auto absoluteUs = static_cast<quint64>(frameTimeUs_ < 0 ? -(frameTimeUs_ + 1) : frameTimeUs_)
        + (frameTimeUs_ < 0 ? 1 : 0);
    const auto seconds = absoluteUs / 1'000'000;
    return (frameTimeUs_ < 0 ? QStringLiteral("−") : QString{}) + QStringLiteral("%1:%2:%3.%4")
        .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'))
        .arg((absoluteUs % 1'000'000) / (1'000'000 / units), previewMode_ == Source ? 3 : 6,
             10, QLatin1Char('0'));
}

QString EditorController::backgroundPreviewWarning() const
{
    return confirmedFrame_ ? confirmedFrame_->backgroundWarning : QString{};
}

void EditorController::updatePreviewProject(std::optional<qint64> filmTimeUs, bool sourceChanged,
                                            bool libraryChanged, bool documentChanged)
{
    const bool wasPlaying = playing();
    const auto filmTarget = filmTimeUs.value_or(
        previewMode_ == Film && !wasPlaying && requestedTimeUs_ >= 0 ? requestedTimeUs_ : filmPositionUs_);
    const auto sourceTarget = wasPlaying ? sourcePosition_ : sourceRequestedIndex_;
    stopPlayback();
    if (documentChanged) {
        ++documentRevision_;
    } else {
        ++requestGeneration_;
    }
    frameWorker_->cancelRangeEdge();
    if (libraryChanged) {
        frameWorker_->discardMedia();
    }
    ++ranges_->token;
    ranges_->waitingOut.reset();
    previewProject_.reset();
    stepper_.reset();
    stepsAfterSeek_ = false;
    resumeAfterSteps_ = false;
    requestedTimeUs_ = -1;
    responseTimeUs_ = -1;
    responseGeneration_ = 0;
    responseRevision_ = 0;
    previewLoading_ = false;
    previewError_.clear();
    filmPositionUs_ = lastFilmTimeUs_ >= 0 ? std::clamp<qint64>(filmTarget, 0, lastFilmTimeUs_) : -1;

    if (sourceChanged) {
        ranges_->bySource.remove(previewSourceId_);
        previewSourceStream_.reset();
        sourcePosition_ = -1;
        sourceRequestedIndex_ = -1;
        const auto source = findSource(project_, previewSourceId_);
        if (source == project_.sources.end()) {
            previewSourceId_.clear();
            previewMode_ = Film;
        } else if (const auto stream = core::defaultStreamIndex(*source, core::TrackKind::Video)) {
            previewSourceStream_ = *std::ranges::find(source->streams, *stream, &core::Stream::index);
        }
        setSourceFrameCount(-1);
    }

    clearPreviewFrame();
    setAudioNotice({});
    emit previewResponseChanged();
    if (sourceChanged) {
        emit previewModeChanged();
        emit sourceRangeChanged();
    }
    if (wasPlaying) {
        emit playingChanged();
    }

    if (previewMode_ == Film && filmPositionUs_ >= 0) {
        submitPreview(filmPositionUs_, false);
        return;
    }
    if (previewMode_ == Source) {
        setCursorTime(lastFilmTimeUs_ >= 0 ? std::clamp<qint64>(cursorTimeUs_, -1, lastFilmTimeUs_) : -1);
        if (submitSource(sourceChanged ? 0 : std::max<qint64>(0, sourceTarget))) {
            requestRangeEdges();
            return;
        }
        if (!previewSourceId_.isEmpty()) {
            const auto source = findSource(project_, previewSourceId_);
            previewError_ = source != project_.sources.end() && !sourceUsable(*source)
                ? tr("Nie można odczytać źródła. Przywróć lub wskaż plik.")
                : previewSourceStream_ ? tr("Nie znaleziono klatek w pliku. Wybierz inne nagranie.")
                                                 : tr("Ten plik nie zawiera obrazu. Wybierz nagranie wideo.");
        }
    } else {
        setCursorTime(-1);
    }
    ++requestGeneration_;
    emit previewRequestChanged();
    emit previewStatusChanged();
}

diagnostics::PreviewMetricsSnapshot EditorController::previewMetrics() const
{
    return previewMetrics_.snapshot();
}

void EditorController::stampPreviewRequest(qint64 index, diagnostics::MetricsClock::time_point now)
{
    previewRequestStamps_[nextPreviewRequestStamp_] = {requestGeneration_, index, now};
    nextPreviewRequestStamp_ = (nextPreviewRequestStamp_ + 1) % previewRequestStamps_.size();
}

void EditorController::closePlaybackMetrics() noexcept
{
    previewMetrics_.endPlayback();
    playbackFrameSlot_.reset();
}

std::optional<preview::PreviewQuality> EditorController::requestQuality() const noexcept
{
    if (!previewQualitySelected_ || trimPlaybackProject_) {
        return std::nullopt;
    }
    if (previewQuality_ == Auto) {
        return playing() ? autoPreviewQuality_.level() : preview::PreviewQuality::Full;
    }
    return static_cast<preview::PreviewQuality>(previewQuality_);
}

void EditorController::setPreviewQuality(QualityMode quality)
{
    if (quality < Full || quality > Auto || (previewQualitySelected_ && quality == previewQuality_)) {
        return;
    }
    previewQualitySelected_ = true;
    previewQuality_ = quality;
    autoPreviewQuality_.reset();
    restartQualitySampling();
    if (playing()) {
        if (playbackClock_) {
            const auto now = diagnostics::MetricsClock::now();
            const auto playbackTime = livePlayback_
                ? preview::AutoPreviewQuality::Time{audioPlayback_ ? audioOutput_.positionAt(now)
                                                                  : playbackClock_->startTimeUs()}
                : std::chrono::duration_cast<preview::AutoPreviewQuality::Time>(now.time_since_epoch());
            sampleFilmQuality(now, playbackTime);
        }
        refreshPlaybackQuality();
    } else if (!stepper_.busy() && !trim_) {
        if (previewMode_ == Source && sourceRequestedIndex_ >= 0) {
            submitSource(sourceRequestedIndex_);
        } else if (previewMode_ == Film && requestedTimeUs_ >= 0) {
            submitPreview(requestedTimeUs_, false);
        }
    }
    emit previewQualityChanged();
}

void EditorController::restartQualitySampling()
{
    autoPreviewQuality_.restartWindow();
    qualitySourceWindowStartUs_.reset();
    qualityGenerationFloor_ = requestGeneration_ + 1;
    qualitySourceIndex_ = qualitySourceTimeUs_ = qualitySourceSwapPositionUs_ = -1;
    qualitySourceExpected_ = qualitySourceLost_ = 0;
}

void EditorController::refreshPlaybackQuality()
{
    if (trimPlaybackProject_) {
        return;
    }
    if (sourcePlaybackStart_) {
        nextSourceFrame_.reset();
        submitSource(sourceRequestedIndex_);
    } else if (playbackClock_) {
        ++requestGeneration_;
        stampPreviewRequest(playbackTargetIndex_, diagnostics::MetricsClock::now());
        playbackProxy_ = resolvedPlaybackProxy();
        frameWorker_->startPlayback({previewProject_, documentRevision_, requestGeneration_,
            playbackTargetIndex_, playbackClock_->lastFrameIndex(), true, requestQuality(), playbackProxy_,
            livePlayback_ ? previewVideoDevice_ : nullptr});
        emit previewRequestChanged();
    }
}

void EditorController::setPreviewVideoDevice(std::shared_ptr<ID3D11Device> device)
{
    if (previewVideoDevice_ == device) {
        return;
    }
    pausedReadback_.reset();
    const bool replaced = bool(previewVideoDevice_);
    previewVideoDevice_ = std::move(device);
    if (replaced) {
        frameWorker_->releaseVideoDevice();
        if (playbackClock_ && confirmedFrame_ && confirmedFrame_->surface.texture
            && lastSwappedSerial_ < previewFrameSerial_) {
            playbackPresentedIndex_.reset();
        }
    }
    if (livePlayback_) {
        refreshPlaybackQuality();
    } else if (replaced && !playing() && previewMode_ == Film && !trim_ && requestedTimeUs_ >= 0
               && (previewLoading_ || (confirmedFrame_ && confirmedFrame_->surface.texture))) {
        submitPreview(requestedTimeUs_, stepper_.busy(), stepper_.activeDirection());
    }
}

void EditorController::sampleFilmQuality(diagnostics::MetricsClock::time_point now,
                                         preview::AutoPreviewQuality::Time playbackTime)
{
    if (previewQuality_ != Auto || !playbackClock_ || !playbackFrameSlot_ || trimPlaybackProject_) {
        return;
    }
    const auto sample = previewMetrics_.snapshot(now);
    // Przedział bieżącej klatki jeszcze się nie zamknął.
    const auto expected = sample.expectedPlaybackFrames - 1;
    if (autoPreviewQuality_.observe(playbackTime, expected, sample.skippedPlaybackFrames)) {
        if (confirmedFrame_) {
            checkPlaybackProxy(confirmedFrame_->sourceId);
        }
        refreshPlaybackQuality();
    }
}

void EditorController::sampleSourceQuality(const diagnostics::PreviewPresentation& presentation)
{
    const auto& frame = presentation.frame;
    if (previewQuality_ != Auto || !sourcePlaybackStart_ || !frame.sourcePreview
        || !playbackFrameSlot_ || presentation.playbackSession != playbackFrameSlot_->session()
        || frame.generation < qualityGenerationFloor_ || frame.sourceIndex <= qualitySourceIndex_) {
        return;
    }
    const auto now = presentation.swappedAt;
    const auto skipped = qualitySourceIndex_ < 0 ? 0 : frame.sourceIndex - qualitySourceIndex_ - 1;
    const auto position = audioPlayback_ ? audioOutput_.positionAt(now)
        : sourcePlaybackStartUs_
            + std::chrono::duration_cast<std::chrono::microseconds>(now - *sourcePlaybackStart_).count();
    if (qualitySourceWindowStartUs_) {
        // Pierwsza prezentacja może dotrzeć po rozpoczęciu biegu zegara źródła.
        autoPreviewQuality_.observe(preview::AutoPreviewQuality::Time{*qualitySourceWindowStartUs_}, 0, 0);
        qualitySourceWindowStartUs_.reset();
    }
    // Kolejny rzeczywisty PTS zamyka przedział poprzedniej klatki także w VFR.
    if (qualitySourceIndex_ >= 0) {
        const bool late = skipped == 0 && frame.timeUs > qualitySourceTimeUs_
            && qualitySourceSwapPositionUs_ >= frame.timeUs;
        qualitySourceExpected_ += skipped + 1;
        qualitySourceLost_ += skipped + late;
    }
    qualitySourceSwapPositionUs_ = position;
    qualitySourceIndex_ = frame.sourceIndex;
    qualitySourceTimeUs_ = frame.timeUs;
    if (autoPreviewQuality_.observe(
            preview::AutoPreviewQuality::Time{position},
            qualitySourceExpected_, qualitySourceLost_)) {
        checkPlaybackProxy({});
        refreshPlaybackQuality();
    }
}

void EditorController::recordPreviewPresentation(quint64 serial, diagnostics::PreviewPresentation presentation)
{
    if (serial > lastSwappedSerial_ && presentation.frame.revision == documentRevision_) {
        lastSwappedSerial_ = serial;
        previewMetrics_.recordPresentation(presentation);
        emit previewPresented(presentation);
        sampleSourceQuality(presentation);
    }
}

QImage EditorController::previewImage() const
{
    if (previewImage_.isNull() && confirmedFrame_ && confirmedFrame_->surface.texture) {
        if (previewMode_ == Film && !playing() && !confirmedFrame_->frameIndex) {
            previewImage_ = pausedReadback_.read(confirmedFrame_->surface, previewVideoDevice_.get());
        } else {
            previewImage_ = gpu::readVideoSurface(confirmedFrame_->surface);
        }
        if (!previewImage_.isNull()) {
            ++previewImageReadbacks_;
        }
    }
    return previewImage_;
}

void EditorController::presentFrame(preview::FrameResult result)
{
    previewImage_ = std::move(result.image);
    previewUsesProxy_ = result.usedProxy;
    proxyPresentedFrames_ += result.usedProxy;
    presentedPreviewQuality_ = static_cast<QualityMode>(result.quality);
    frameTimeUs_ = result.timeUs;
    frameGeneration_ = result.generation;
    frameRevision_ = result.revision;
    ++previewFrameSerial_;
    const auto source = previewMode_ == Source;
    frameIdentity_ = {result.revision, result.generation, source, result.timeUs,
        result.projectIndex.value_or(-1), source ? previewSourceId_.toUtf8() : result.sourceId, result.clipId,
        result.sourceStreamIndex, result.sourceIndex.value_or(-1), result.sourcePts};
    framePlaybackSlot_ = result.frameIndex || sourcePlaybackStart_ ? playbackFrameSlot_ : nullptr;
    const auto index = source ? frameIdentity_.sourceIndex : frameIdentity_.projectIndex;
    const auto stamp = std::ranges::find_if(previewRequestStamps_, [&](const auto& entry) {
        return entry.generation == result.generation && entry.index == index;
    });
    frameRequestedAt_.reset();
    if (stamp != previewRequestStamps_.end()) {
        frameRequestedAt_ = stamp->started;
    }
    if (previewMode_ == Source) {
        sourcePosition_ = result.sourceIndex.value_or(-1);
        ranges_->bySource[previewSourceId_].position = sourcePosition_;
    } else {
        filmPositionUs_ = frameTimeUs_;
        playbackPresentedIndex_ = result.frameIndex;
    }
    confirmedFrame_ = std::make_unique<preview::FrameResult>(std::move(result));
    checkPlaybackProxy(confirmedFrame_->sourceId);
    if (previewMode_ == Film) {
        setCursorTime(frameTimeUs_);
    }
    emit previewFrameChanged();
}

void EditorController::startSourceAudio(qint64 startUs, std::optional<qint64> indexedEndUs)
{
    const auto source = findSource(project_, previewSourceId_);
    if (source == project_.sources.end() || !sourceUsable(*source)) {
        return;
    }
    const auto stream = core::defaultStreamIndex(*source, core::TrackKind::Original);
    if (!stream) {
        return;
    }
    const auto& range = ranges_->bySource[previewSourceId_];
    if (!indexedEndUs && !range.out.marked && range.end) {
        indexedEndUs = range.end->timeUs;
    }
    const auto start = std::max<qint64>(0, startUs);
    const auto end = std::max<qint64>(source->durationUs, indexedEndUs.value_or(0));
    sourceAudioWaitingForEnd_ = end == 0;
    if (end <= start) {
        return;
    }
    auto sourceProject = std::make_shared<core::Project>();
    sourceProject->sources.push_back(*source);
    sourceProject->sources.back().durationUs = end;
    sourceProject->sources.back().availability = availabilityOf(*source);
    sourceProject->sources.back().fileStamp = relink_->expected(*source);
    core::Clip clip;
    clip.sourceId = source->id;
    clip.streamIndex = *stream;
    clip.track = core::TrackKind::Original;
    clip.outUs = end;
    sourceProject->clips.push_back(std::move(clip));
    audioOutput_.start(std::move(sourceProject), documentRevision_, start, end);
    audioPlayback_ = true;
}

void EditorController::finishSourcePlayback(preview::PlaybackClock::TimePoint now)
{
    using Microseconds = std::chrono::duration<long double, std::micro>;
    if (!sourcePlaybackStart_) {
        return;
    }
    if (sourcePlaybackNeedsAnchor_ && nextSourceFrame_) {
        sourcePlaybackStart_ = now;
        sourcePlaybackStartUs_ = *nextSourceFrame_->sourceTimeUs;
        qualitySourceWindowStartUs_ = sourcePlaybackStartUs_;
        sourcePlaybackNeedsAnchor_ = false;
        if (livePlayback_) {
            startSourceAudio(sourcePlaybackStartUs_, nextSourceFrame_->sourceEndUs);
        }
    }
    auto time = sourcePlaybackStartUs_ + Microseconds(now - *sourcePlaybackStart_).count();
    if (sourceAudioWaitingForEnd_ && nextSourceFrame_) {
        startSourceAudio(static_cast<qint64>(time), nextSourceFrame_->sourceEndUs);
    }
    if (audioPlayback_) {
        const auto audio = audioOutput_.diagnostics();
        const auto audioTime = audioOutput_.positionAt(now);
        time = audioTime;
        if (audioTime >= audio.endUs) {
            // Jeżeli indeks źródła sięga dalej niż metadane odsłuchu,
            // ostatnie klatki nadal korzystają z ciągłego zegara.
            audioPlayback_ = false;
            sourcePlaybackStart_ = now;
            sourcePlaybackStartUs_ = audioTime;
        }
    }
    const auto due = [time](qint64 timeUs) {
        return static_cast<long double>(timeUs) <= time;
    };
    if (nextSourceFrame_ && due(*nextSourceFrame_->sourceTimeUs)) {
        auto ready = std::move(nextSourceFrame_);
        const auto index = *ready->sourceIndex;
        const auto generation = ready->generation;
        const auto endUs = ready->sourceEndUs.value_or(ready->timeUs);
        const bool atLast = sourceFrameCount_ > 0 && index == sourceFrameCount_ - 1;
        const bool repeatedEnd = sourceFrameIndex() == index && atLast;
        responseTimeUs_ = ready->timeUs;
        responseGeneration_ = ready->generation;
        responseRevision_ = ready->revision;
        if (!repeatedEnd) {
            // W Źródle termin wynika z poznanego PTS, również dla VFR.
            if (playbackFrameSlot_) {
                previewMetrics_.expectThrough(index);
            } else {
                playbackFrameSlot_ = previewMetrics_.beginPlayback(index);
            }
            const bool hadLoading = std::exchange(previewLoading_, false);
            presentFrame(std::move(*ready));
            if (hadLoading) {
                emit previewStatusChanged();
            }
            emit previewResponseChanged();
        }
        if (!sourcePlaybackStart_ || requestGeneration_ != generation) {
            return;
        }
        if (atLast) {
            sourcePlaybackEndUs_ = endUs;
        } else {
            submitSource(index + 1);
        }
    }
    if (!audioPlayback_ && sourcePlaybackEndUs_ && due(*sourcePlaybackEndUs_)) {
        pausePlayback(true);
    }
}

void EditorController::finishPreview(bool scenePaced)
{
    auto result = frameWorker_->takeResult(scenePaced);
    if (!result || work_->stop.stop_requested() || result->revision != documentRevision_
        || result->generation != requestGeneration_) {
        return;
    }
    if (auto failed = std::exchange(result->failedProxy, {})) {
        QMetaObject::invokeMethod(this, [this, failed = std::move(failed)] {
            sourceResolver_.invalidate(failed);
            playbackAutoResolver_.invalidate(failed);
        }, Qt::QueuedConnection);
    }
    if (previewMode_ == Source && result->sourceFrameCount) {
        setSourceFrameCount(*result->sourceFrameCount);
    }
    const bool ready = !result->image.isNull() || result->surface.texture;
    if (sourcePlaybackStart_ && ready && result->sourceTimeUs && result->sourceIndex) {
        nextSourceFrame_ = std::make_unique<preview::FrameResult>(std::move(*result));
        finishSourcePlayback(sourcePlaybackNow_);
        return;
    }
    if (sourcePlaybackStart_ && ready) {
        result->image = {};
        result->surface = {};
        result->error = tr("Nie można odtworzyć źródła bez czasu prezentacji klatki.");
    }
    const auto index = result->frameIndex;
    if (index.has_value() != playbackClock_.has_value()) {
        return;
    }
    if (index && (*index > playbackTargetIndex_
                  || (playbackPresentedIndex_ && *index <= *playbackPresentedIndex_))) {
        return;
    }
    if (previewMode_ == Film && !index && result->timeUs != requestedTimeUs_) {
        return;
    }

    responseTimeUs_ = result->timeUs;
    responseGeneration_ = result->generation;
    responseRevision_ = result->revision;
    const bool statusChanged = previewLoading_ || previewError_ != result->error;
    previewLoading_ = false;
    previewError_ = std::move(result->error);
    const bool hasImage = !result->image.isNull() || result->surface.texture;
    const bool dispatch = stepper_.busy();
    if (dispatch) {
        stepsAfterSeek_ = false;
        if (hasImage) {
            stepper_.confirm((previewMode_ == Source ? result->sourceIndex : result->projectIndex).value_or(-1));
        } else {
            stepper_.reset();
            resumeAfterSteps_ = false;
        }
    }
    const bool playbackFailed = playing() && !previewError_.isEmpty();
    const bool ended = !scenePaced && hasImage && index && playbackAtEnd_
        && *index == playbackClock_->lastFrameIndex();
    if (playbackFailed || ended) {
        stopPlayback(ended && !playbackFailed);
    }
    if (playbackFailed) {
        requestedTimeUs_ = frameTimeUs_;
        emit previewRequestChanged();
    }
    if (hasImage) {
        presentFrame(std::move(*result));
        if (index && livePlayback_ && playbackClock_ && !audioPlayback_
            && frameGeneration_ == requestGeneration_) {
            if (trimPlaybackProject_) {
                audioOutput_.startRange(trimPlaybackProject_, documentRevision_,
                                        *trimPlaybackFrom_, *trimPlaybackTo_);
            } else {
                audioOutput_.start(previewProject_, documentRevision_, playbackClock_->startTimeUs(),
                                   timelineDurationUs_);
            }
            audioPlayback_ = true;
        }
    }
    emit previewResponseChanged();
    if (statusChanged) {
        emit previewStatusChanged();
    }
    if (playbackFailed || ended) {
        restoreTrimPlayback();
        confirmOriginalAfterPlayback();
        emit playingChanged();
    }
    if (dispatch) {
        dispatchStep();
    }
}

void EditorController::setAppendError(QString error)
{
    if (appendError_ != error) {
        appendError_ = std::move(error);
        emit appendErrorChanged();
    }
}

void EditorController::setAppendWarning(QString warning)
{
    if (appendWarning_ != warning) {
        appendWarning_ = std::move(warning);
        emit appendWarningChanged();
    }
}

void EditorController::setSplitError(QString error)
{
    if (splitError_ != error) {
        splitError_ = std::move(error);
        emit splitErrorChanged();
    }
}

void EditorController::setFreezeFrameError(QString error)
{
    if (freezeFrameError_ != error) {
        freezeFrameError_ = std::move(error);
        emit freezeFrameErrorChanged();
    }
}

void EditorController::setRemoveError(QString error)
{
    if (removeError_ != error) {
        removeError_ = std::move(error);
        emit removeErrorChanged();
    }
}

void EditorController::setLinkError(QString error)
{
    if (linkError_ != error) {
        linkError_ = std::move(error);
        emit linkErrorChanged();
    }
}

void EditorController::shutdown()
{
    if (!work_->stop.request_stop()) {
        return;
    }

    cancelSrt();
    cancelStabilization();
    stopVerticalWorker();
    analyzingVertical_ = false;
    clearVertical();
    stopTrackingWorker();
    tracking_ = false;
    clearTracking();
    stopSceneWorker();
    detectingScenes_ = false;
    clearScenes();
    stopSilenceWorker();
    detectingSilence_ = false;
    clearSilence();
    stopTranscriptionWorker();
    transcribing_ = false;
    clearTranscription();
    timelineMedia_.stop();
    stopSourceChecks();
    work_->sessionStop.request_stop();
    cancelTrim();
    work_->thread.quit();
    pause();
    audioOutput_.shutdown();
    frameWorker_->shutdown();
    if (previewLoading_) {
        previewLoading_ = false;
        emit previewStatusChanged();
    }
    for (auto job = work_->queue.rbegin(); job != work_->queue.rend(); ++job) {
        sourceModel_.remove(job->index.row());
    }
    work_->queue.clear();
    work_->pending.clear();
    work_->active = false;
    importTotal_ = 0;
    importCompleted_ = 0;
    importNotice_.clear();
    emit importProgressChanged();
    emit selectedSourceChanged();
    emit canMarkSourceFrameChanged();
    emit canSplitSelectedClipChanged();
    emit removeAvailabilityChanged();
    emit historyChanged();
}

void EditorController::startNextImport()
{
    if (work_->active || work_->queue.empty()) {
        return;
    }

    if (!work_->worker) {
        work_->worker = new QObject;
        work_->worker->moveToThread(&work_->thread);
        connect(&work_->thread, &QThread::finished, work_->worker, &QObject::deleteLater);
        work_->thread.start();
    }

    work_->active = true;
    const QString path = work_->queue.front().row.path;
    const auto stop = work_->sessionStop.get_token();
    const auto session = importSession_;
    QMetaObject::invokeMethod(work_->worker, [this, path, stop, session] {
        ImportResult result;
        if (stop.stop_requested()) {
            return;
        }
        try {
            const auto sourcePath = std::filesystem::path(path.toStdWString());
            const auto file = media::checkSourceFile(sourcePath, {}, true);
            if (file.stamp) {
                result.probe = media::probeInterruptibly(sourcePath, stop);
                result.stamp = file.stamp;
                if (result.probe && *result.probe && result.probe->source.isStill) {
                    const auto checked = media::checkSourceFile(sourcePath, file.stamp, true);
                    if (!checked.stamp) {
                        result.probe.reset();
                        result.error = checked.error;
                    } else {
                        result.probe->source.stillFileStamp = checked.stamp;
                    }
                }
            } else {
                result.error = file.error;
            }
            if (result.probe && *result.probe && !stop.stop_requested()) {
                auto& source = result.probe->source;
                if (!core::defaultStreamIndex(source, core::TrackKind::Video)) {
                    if (const auto index = core::defaultStreamIndex(source, core::TrackKind::Music)) {
                        const auto decoded = audio::AudioReader::inspectTimeline(sourcePath, *index, stop);
                        if (!decoded) {
                            result.error = QString::fromStdString(decoded.error);
                            result.probe.reset();
                        } else {
                            auto stream = std::ranges::find(source.streams, *index, &core::Stream::index);
                            const auto end = core::preciseFrameStart(decoded.endSample,
                                core::Rate(audio::AudioReader::sampleRate, 1)).wholeUs;
                            if (end > std::max(core::TimeUs{0}, stream->startUs.value_or(0))) {
                                stream->decodedAudioEndUs = end;
                                source.durationUs = std::max(source.durationUs, end);
                            }
                        }
                    }
                }
                // System może rozwinąć krótką nazwę Windows do ścieżki już dodanego pliku.
                const QString canonical = QFileInfo(path).canonicalFilePath();
                if (!canonical.isEmpty()) {
                    result.canonicalKey = pathKey(canonical);
                }
            }
        } catch (const std::exception&) {
            result.probe.reset();
            result.error = tr("Nie udało się odczytać metadanych pliku.");
        }

        if (!stop.stop_requested()) {
            QMetaObject::invokeMethod(this, [this, session, result = std::move(result)]() mutable {
                if (session == importSession_) {
                    finishImport(std::move(result));
                }
            }, Qt::QueuedConnection);
        }
    }, Qt::QueuedConnection);
}

void EditorController::finishImport(ImportResult result)
{
    if (work_->stop.stop_requested() || work_->queue.empty()) {
        return;
    }
    auto job = std::move(work_->queue.front());
    work_->queue.pop_front();
    auto& row = job.row;
    bool added = false;
    const auto duplicateId = work_->imported.value(job.key, work_->imported.value(result.canonicalKey));

    if (!duplicateId.isEmpty()) {
        work_->imported.insert(job.key, duplicateId);
        const auto details = work_->detailsById.find(duplicateId);
        if (details != work_->detailsById.end()) {
            details->keys.insert(job.key);
        }
        sourceModel_.remove(job.index.row());
    } else if (result.probe && *result.probe) {
        auto& source = result.probe->source;
        source.id = row.sourceId.toStdString();
        QStringList warnings;
        for (const auto& warning : result.probe->warnings) {
            warnings.append(QString::fromStdString(warning));
        }
        ImportWork::SourceDetails details{job.key, {job.key}, warnings.join(u'\n')};
        if (!result.canonicalKey.isEmpty()) {
            details.keys.insert(result.canonicalKey);
        }
        work_->detailsById.insert(row.sourceId, std::move(details));
        const auto key = sourceKey(source);
        if (result.stamp) {
            relink_->baseline.insert(key, *result.stamp);
        }
        auto next = project_;
        next.sources.push_back(std::move(source));
        added = apply(std::move(next), &result.error);
        if (!added) {
            relink_->baseline.remove(key);
            work_->detailsById.remove(row.sourceId);
        }
    } else if (result.probe) {
        result.error = QString::fromStdString(result.probe->error);
    }

    if (duplicateId.isEmpty() && !added) {
        row.status = SourceModel::Failed;
        row.error = tr("Nie udało się zaimportować pliku. Sprawdź, czy można go odtworzyć, "
                       "lub wybierz inną kopię.\n%1").arg(result.error);
        work_->failed.insert(job.key, job.index);
        sourceModel_.update(job.index.row(), std::move(row));
    }

    work_->pending.remove(job.key);
    ++importCompleted_;
    work_->active = false;
    startNextImport();
    emit importProgressChanged();
}

void EditorController::syncSources(const std::vector<core::Source>& previous)
{
    QHash<QString, const core::Source*> before;
    for (const auto& source : previous) {
        before.insert(QString::fromStdString(source.id), &source);
    }

    QSet<QString> current;
    work_->imported.clear();
    for (const auto& source : project_.sources) {
        const auto id = QString::fromStdString(source.id);
        const auto key = pathKey(QString::fromStdWString(source.path.wstring()));
        current.insert(id);
        work_->imported.insert(key, id);
        const auto details = work_->detailsById.constFind(id);
        if (!source.fileStamp && details != work_->detailsById.cend() && details->path == key) {
            for (const auto& alias : details->keys) {
                work_->imported.insert(alias, id);
            }
        }
        if (const auto old = before.value(id); old && *old != source) {
            if (id != previewSourceId_) {
                ranges_->bySource.remove(id);
            }
        }
    }

    // Zmiany wierszy Ready zachowują indeksy trwałe oczekujących zadań i błędów.
    for (int i = sourceModel_.rowCount() - 1; i >= 0; --i) {
        const auto& row = sourceModel_.rows_[i];
        if (row.status == SourceModel::Ready && !current.contains(row.sourceId)) {
            ranges_->bySource.remove(row.sourceId);
            sourceModel_.remove(i);
        } else if (row.status == SourceModel::Failed) {
            const auto key = pathKey(row.path);
            if (work_->imported.contains(key)) {
                work_->failed.remove(key);
                sourceModel_.remove(i);
            }
        }
    }
    QHash<QString, int> positions;
    for (int i = 0; i < sourceModel_.rowCount(); ++i) {
        positions.insert(sourceModel_.rows_[i].sourceId, i);
    }
    for (const auto& source : project_.sources) {
        const auto id = QString::fromStdString(source.id);
        const int position = positions.value(id, -1);
        if (const auto old = before.value(id); position >= 0 && old && *old == source) {
            continue;
        }

        SourceModel::Row row;
        row.sourceId = id;
        row.path = QDir::fromNativeSeparators(QString::fromStdWString(source.path.wstring()));
        row.name = row.path.section(u'/', -1);
        row.durationUs = source.durationUs;
        row.width = source.width;
        row.height = source.height;
        row.isStill = source.isStill;
        row.hasVideo = core::defaultStreamIndex(source, core::TrackKind::Video).has_value();
        row.hasAudio = core::defaultStreamIndex(source, core::TrackKind::Original).has_value();
        row.status = SourceModel::Ready;
        const auto details = work_->detailsById.constFind(id);
        if (!source.fileStamp && details != work_->detailsById.cend() && details->path == pathKey(row.path)) {
            row.warning = details->warning;
        }
        const auto availability = availabilityOf(source);
        row.availability = static_cast<SourceModel::Availability>(availability);
        if (availability == core::SourceAvailability::Missing) {
            row.error = tr("Brak pliku źródła. Przywróć go lub wskaż plik.");
        } else if (availability == core::SourceAvailability::Unreadable) {
            row.error = relink_->notices.value(id,
                tr("Nie można odczytać pliku źródła. Sprawdź uprawnienia lub wskaż plik."));
        }
        if (row.warning.isEmpty()) {
            QStringList warnings;
            for (const auto& stream : source.streams) {
                const auto warning = QString::fromStdString(media::hdrWarning(stream.color));
                if (!warning.isEmpty() && !warnings.contains(warning)) {
                    warnings.append(warning);
                }
            }
            row.warning = warnings.join(u'\n');
        }
        if (position >= 0) {
            const auto& previousRow = sourceModel_.rows_[position];
            if (previousRow.status == SourceModel::Failed) {
                work_->failed.remove(pathKey(previousRow.path));
            }
            sourceModel_.update(position, std::move(row));
        } else {
            sourceModel_.append(std::move(row));
        }
    }

    // Po przywróceniu źródła w środku biblioteki uporządkuj wiersze Ready
    // zgodnie z dokumentem, zostawiając oczekujące zadania w modelu.
    int ready = 0;
    for (const auto& source : project_.sources) {
        while (sourceModel_.rows_[ready].status != SourceModel::Ready) {
            ++ready;
        }
        const auto id = QString::fromStdString(source.id);
        if (sourceModel_.rows_[ready].sourceId != id) {
            const auto found = std::ranges::find(sourceModel_.rows_.begin() + ready + 1,
                                                sourceModel_.rows_.end(), id, &SourceModel::Row::sourceId);
            sourceModel_.moveUp(static_cast<int>(found - sourceModel_.rows_.begin()), ready);
        }
        ++ready;
    }
}

} // namespace montaz::app
