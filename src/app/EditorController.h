#pragma once

#include "preview/PreviewQuality.h"
#include "preview/SourceResolver.h"

#include "ClipModel.h"
#include "SourceModel.h"
#include "core/ClipClipboard.h"
#include "core/CueAnchor.h"
#include "core/History.h"
#include "diagnostics/Metrics.h"
#include "gpu/VideoSurface.h"
#include "media/ObjectTracking.h"
#include "media/SceneAnalysis.h"
#include "preview/AudioOutput.h"
#include "preview/PlaybackClock.h"
#include "preview/FrameStepper.h"
#include "preview/TimelineMedia.h"
#include "storage/Relink.h"

#include <QStringList>

#include <QAbstractItemModel>
#include <QHash>
#include <QImage>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QtQmlIntegration/qqmlintegration.h>

#include <memory>
#include <optional>
#include <array>
#include <thread>

struct ID3D11Device;

namespace montaz::preview { class FrameWorker; struct FrameResult; struct SourceRangeResult; class PreviewItem; }
namespace montaz::core { struct CueEditResult; }

namespace montaz::app {

class EditorController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QAbstractItemModel* sourceModel READ sourceModel CONSTANT)
    Q_PROPERTY(ClipModel* clipModel READ clipModel CONSTANT)
    Q_PROPERTY(montaz::preview::TimelineMedia* timelineMedia READ timelineMedia CONSTANT)
    Q_PROPERTY(bool importing READ importing NOTIFY importProgressChanged)
    Q_PROPERTY(bool checkingSources READ checkingSources NOTIFY relinkChanged)
    Q_PROPERTY(bool relinking READ relinking NOTIFY relinkChanged)
    Q_PROPERTY(QString relinkError READ relinkError NOTIFY relinkChanged)
    Q_PROPERTY(int importCompleted READ importCompleted NOTIFY importProgressChanged)
    Q_PROPERTY(int importTotal READ importTotal NOTIFY importProgressChanged)
    Q_PROPERTY(QString importNotice READ importNotice NOTIFY importProgressChanged)
    Q_PROPERTY(QString selectedSourceId READ selectedSourceId NOTIFY selectedSourceChanged)
    Q_PROPERTY(bool canAppendSelectedSource READ canAppendSelectedSource NOTIFY selectedSourceChanged)
    Q_PROPERTY(QStringList selectedClipIds READ selectedClipIds NOTIFY selectedClipChanged)
    Q_PROPERTY(bool hasClipGroup READ hasClipGroup NOTIFY selectedClipChanged)
    Q_PROPERTY(QString selectedClipId READ selectedClipId NOTIFY selectedClipChanged)
    Q_PROPERTY(QString selectedCueId READ selectedCueId NOTIFY selectedCueChanged)
    Q_PROPERTY(QVariantMap selectedCue READ selectedCue NOTIFY selectedCueChanged)
    Q_PROPERTY(QString cueError READ cueError NOTIFY cueErrorChanged)
    Q_PROPERTY(bool srtBusy READ srtBusy NOTIFY srtChanged)
    Q_PROPERTY(QString srtMessage READ srtMessage NOTIFY srtChanged)
    Q_PROPERTY(bool canSplitSelectedCue READ canSplitSelectedCue NOTIFY canSplitSelectedCueChanged)
    Q_PROPERTY(QVariantMap selectedClip READ selectedClip NOTIFY selectedClipChanged)
    Q_PROPERTY(qint64 timelineDurationUs READ timelineDurationUs NOTIFY timelineChanged)
    Q_PROPERTY(QVariantMap videoTransitionKinds READ videoTransitionKinds NOTIFY timelineChanged)
    Q_PROPERTY(QString appendError READ appendError NOTIFY appendErrorChanged)
    Q_PROPERTY(bool hasVideoLayers READ hasVideoLayers NOTIFY projectChanged)
    Q_PROPERTY(QString selectedVideoLayerClipId READ selectedVideoLayerClipId NOTIFY selectedVideoLayerClipChanged)
    Q_PROPERTY(quint64 documentRevision READ documentRevision NOTIFY projectChanged)
    Q_PROPERTY(int profileWidth READ profileWidth NOTIFY projectChanged)
    Q_PROPERTY(int profileHeight READ profileHeight NOTIFY projectChanged)
    Q_PROPERTY(double profileFpsNum READ profileFpsNum NOTIFY projectChanged)
    Q_PROPERTY(double profileFpsDen READ profileFpsDen NOTIFY projectChanged)
    Q_PROPERTY(bool profileCover READ profileCover NOTIFY projectChanged)
    Q_PROPERTY(QString profileError READ profileError NOTIFY profileErrorChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY historyChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY historyChanged)
    Q_PROPERTY(qint64 requestedTimeUs READ requestedTimeUs NOTIFY previewRequestChanged)
    Q_PROPERTY(quint64 requestGeneration READ requestGeneration NOTIFY previewRequestChanged)
    Q_PROPERTY(qint64 responseTimeUs READ responseTimeUs NOTIFY previewResponseChanged)
    Q_PROPERTY(quint64 responseGeneration READ responseGeneration NOTIFY previewResponseChanged)
    Q_PROPERTY(quint64 responseRevision READ responseRevision NOTIFY previewResponseChanged)
    Q_PROPERTY(QImage previewImage READ previewImage NOTIFY previewFrameChanged)
    Q_PROPERTY(int proxyState READ proxyState NOTIFY proxyChanged)
    Q_PROPERTY(int proxyChoice READ proxyChoice NOTIFY proxyChanged)
    Q_PROPERTY(qint64 proxyCompleted READ proxyCompleted NOTIFY proxyChanged)
    Q_PROPERTY(qint64 proxyTotal READ proxyTotal NOTIFY proxyChanged)
    Q_PROPERTY(QString proxyError READ proxyError NOTIFY proxyChanged)
    Q_PROPERTY(bool previewUsesProxy READ previewUsesProxy NOTIFY previewFrameChanged)
    Q_PROPERTY(quint64 proxyPresentedFrames READ proxyPresentedFrames NOTIFY previewFrameChanged)
    Q_PROPERTY(QualityMode previewQuality READ previewQuality WRITE setPreviewQuality NOTIFY previewQualityChanged)
    Q_PROPERTY(QualityMode presentedPreviewQuality READ presentedPreviewQuality NOTIFY previewFrameChanged)
    Q_PROPERTY(qint64 frameTimeUs READ frameTimeUs NOTIFY previewFrameChanged)
    Q_PROPERTY(quint64 frameGeneration READ frameGeneration NOTIFY previewFrameChanged)
    Q_PROPERTY(quint64 frameRevision READ frameRevision NOTIFY previewFrameChanged)
    Q_PROPERTY(bool previewLoading READ previewLoading NOTIFY previewStatusChanged)
    Q_PROPERTY(QString previewError READ previewError NOTIFY previewStatusChanged)
    Q_PROPERTY(QString backgroundPreviewWarning READ backgroundPreviewWarning NOTIFY previewFrameChanged)
    Q_PROPERTY(QString previewTimecode READ previewTimecode NOTIFY previewFrameChanged)
    Q_PROPERTY(qint64 cursorTimeUs READ cursorTimeUs NOTIFY cursorTimeChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(QString audioNotice READ audioNotice NOTIFY audioNoticeChanged)
    Q_PROPERTY(QVariantMap selectedAudioClip READ selectedAudioClip NOTIFY selectedClipChanged)
    Q_PROPERTY(QVariantMap selectedVideoTransform READ selectedVideoTransform NOTIFY selectedVideoTransformChanged)
    Q_PROPERTY(QVariantMap selectedVideoClip READ selectedVideoClip NOTIFY selectedVideoClipChanged)
    Q_PROPERTY(QString rateEditError READ rateEditError NOTIFY rateEditErrorChanged)
    Q_PROPERTY(QString reverseEditError READ reverseEditError NOTIFY reverseEditErrorChanged)
    Q_PROPERTY(QString freezeFrameError READ freezeFrameError NOTIFY freezeFrameErrorChanged)
    Q_PROPERTY(bool stabilizing READ stabilizing NOTIFY stabilizationChanged)
    Q_PROPERTY(int stabilizationProgress READ stabilizationProgress NOTIFY stabilizationChanged)
    Q_PROPERTY(QString stabilizationError READ stabilizationError NOTIFY stabilizationChanged)
    Q_PROPERTY(QString transformKeyframeError READ transformKeyframeError NOTIFY transformKeyframeErrorChanged)
    Q_PROPERTY(bool transcribing READ transcribing NOTIFY transcriptionChanged)
    Q_PROPERTY(int transcriptionProgress READ transcriptionProgress NOTIFY transcriptionChanged)
    Q_PROPERTY(QString transcriptionError READ transcriptionError NOTIFY transcriptionChanged)
    Q_PROPERTY(QVariantList transcriptionDraft READ transcriptionDraft NOTIFY transcriptionChanged)
    Q_PROPERTY(bool detectingSilence READ detectingSilence NOTIFY silenceChanged)
    Q_PROPERTY(int silenceProgress READ silenceProgress NOTIFY silenceChanged)
    Q_PROPERTY(QString silenceError READ silenceError NOTIFY silenceChanged)
    Q_PROPERTY(QVariantList silenceRanges READ silenceRanges NOTIFY silenceRangesChanged)
    Q_PROPERTY(bool detectingScenes READ detectingScenes NOTIFY sceneChanged)
    Q_PROPERTY(int sceneProgress READ sceneProgress NOTIFY sceneChanged)
    Q_PROPERTY(QString sceneError READ sceneError NOTIFY sceneChanged)
    Q_PROPERTY(QVariantList sceneCuts READ sceneCuts NOTIFY sceneCutsChanged)
    Q_PROPERTY(bool tracking READ tracking NOTIFY trackingChanged)
    Q_PROPERTY(int trackingProgress READ trackingProgress NOTIFY trackingChanged)
    Q_PROPERTY(QString trackingError READ trackingError NOTIFY trackingChanged)
    Q_PROPERTY(QString trackingImage READ trackingImage NOTIFY trackingResultChanged)
    Q_PROPERTY(QVariantList trackingPoints READ trackingPoints NOTIFY trackingResultChanged)
    Q_PROPERTY(QVariantList trackingPreview READ trackingPreview NOTIFY trackingResultChanged)
    Q_PROPERTY(qint64 trackingLostAtUs READ trackingLostAtUs NOTIFY trackingResultChanged)
    Q_PROPERTY(QVariantList trackingTargets READ trackingTargets NOTIFY trackingResultChanged)
    Q_PROPERTY(bool analyzingVertical READ analyzingVertical NOTIFY verticalChanged)
    Q_PROPERTY(int verticalProgress READ verticalProgress NOTIFY verticalChanged)
    Q_PROPERTY(QString verticalError READ verticalError NOTIFY verticalChanged)
    Q_PROPERTY(QVariantList verticalPreview READ verticalPreview NOTIFY verticalPreviewChanged)
    Q_PROPERTY(QString effectsEditError READ effectsEditError NOTIFY effectsEditErrorChanged)
    Q_PROPERTY(QString backgroundEditError READ backgroundEditError NOTIFY backgroundEditErrorChanged)
    Q_PROPERTY(bool colorComparisonActive READ colorComparisonActive NOTIFY colorComparisonChanged)
    Q_PROPERTY(QString audioEditError READ audioEditError NOTIFY audioEditErrorChanged)
    Q_PROPERTY(float audioPeakLeft READ audioPeakLeft NOTIFY audioMeterChanged)
    Q_PROPERTY(float audioPeakRight READ audioPeakRight NOTIFY audioMeterChanged)
    Q_PROPERTY(bool audioClipping READ audioClipping NOTIFY audioMeterChanged)
    Q_PROPERTY(PreviewMode previewMode READ previewMode NOTIFY previewModeChanged)
    Q_PROPERTY(QString previewSourceId READ previewSourceId NOTIFY previewModeChanged)
    Q_PROPERTY(QString previewSourceName READ previewSourceName NOTIFY previewModeChanged)
    Q_PROPERTY(bool canPreview READ canPreview NOTIFY previewAvailabilityChanged)
    Q_PROPERTY(qint64 projectFrameIndex READ projectFrameIndex NOTIFY previewFrameChanged)
    Q_PROPERTY(qint64 sourceFrameIndex READ sourceFrameIndex NOTIFY previewFrameChanged)
    Q_PROPERTY(QVariant sourcePts READ sourcePts NOTIFY previewFrameChanged)
    Q_PROPERTY(QVariant sourcePresentationPts READ sourcePresentationPts NOTIFY previewFrameChanged)
    Q_PROPERTY(QVariant sourceTimeUs READ sourceTimeUs NOTIFY previewFrameChanged)
    Q_PROPERTY(int sourceTimeBaseNum READ sourceTimeBaseNum NOTIFY previewFrameChanged)
    Q_PROPERTY(int sourceTimeBaseDen READ sourceTimeBaseDen NOTIFY previewFrameChanged)
    Q_PROPERTY(qint64 sourceFrameCount READ sourceFrameCount NOTIFY sourceFrameCountChanged)
    Q_PROPERTY(QString frameSourceName READ frameSourceName NOTIFY previewFrameChanged)
    Q_PROPERTY(QVariantMap sourceRange READ sourceRange NOTIFY sourceRangeChanged)
    Q_PROPERTY(QImage sourceInThumbnail READ sourceInThumbnail NOTIFY sourceRangeChanged)
    Q_PROPERTY(QImage sourceOutThumbnail READ sourceOutThumbnail NOTIFY sourceRangeChanged)
    Q_PROPERTY(bool canMarkSourceFrame READ canMarkSourceFrame NOTIFY canMarkSourceFrameChanged)
    Q_PROPERTY(QString appendWarning READ appendWarning NOTIFY appendWarningChanged)
    Q_PROPERTY(bool canSplitSelectedClip READ canSplitSelectedClip NOTIFY canSplitSelectedClipChanged)
    Q_PROPERTY(bool canRippleTrimToPlayhead READ canRippleTrimToPlayhead NOTIFY canSplitSelectedClipChanged)
    Q_PROPERTY(QString splitError READ splitError NOTIFY splitErrorChanged)
    Q_PROPERTY(bool canTrimSelectedClip READ canTrimSelectedClip NOTIFY canTrimSelectedClipChanged)
    Q_PROPERTY(bool trimActive READ trimActive NOTIFY trimChanged)
    Q_PROPERTY(QVariantMap trimState READ trimState NOTIFY trimChanged)
    Q_PROPERTY(QImage trimBeforeImage READ trimBeforeImage NOTIFY trimChanged)
    Q_PROPERTY(QImage trimAfterImage READ trimAfterImage NOTIFY trimChanged)
    Q_PROPERTY(bool moveActive READ moveActive NOTIFY moveChanged)
    Q_PROPERTY(QVariantMap moveState READ moveState NOTIFY moveChanged)
    Q_PROPERTY(QString moveError READ moveError NOTIFY moveChanged)
    Q_PROPERTY(bool canRemoveSelectedClip READ canRemoveSelectedClip NOTIFY removeAvailabilityChanged)
    Q_PROPERTY(QString removeError READ removeError NOTIFY removeErrorChanged)
    Q_PROPERTY(bool hasCopiedClip READ hasCopiedClip NOTIFY clipClipboardChanged)
    Q_PROPERTY(QString clipClipboardError READ clipClipboardError NOTIFY clipClipboardErrorChanged)
    Q_PROPERTY(QString linkError READ linkError NOTIFY linkErrorChanged)

public:
    int profileWidth() const { return project_.profile.width; }
    int profileHeight() const { return project_.profile.height; }
    double profileFpsNum() const { return static_cast<double>(project_.profile.fpsNum); }
    double profileFpsDen() const { return static_cast<double>(project_.profile.fpsDen); }
    bool profileCover() const { return project_.profile.fit == core::Fit::Cover; }
    QString profileError() const { return profileError_; }
    // Wymiary 0 × 0 wybierają pierwszy plik i jego nominalny klatkaż.
    // Wymiary -1 × -1 zachowują rozdzielczość. FPS 0/0 zachowuje klatkaż
    // z wyjątkiem wyboru pierwszego pliku.
    Q_INVOKABLE bool setProjectProfile(int width, int height, int fpsNum, int fpsDen, bool cover);
    enum PreviewMode { Film, Source };
    Q_ENUM(PreviewMode)
    enum ProxyStatus {
        ProxyUnavailable = static_cast<int>(preview::ProxyState::Unavailable),
        ProxyChecking = static_cast<int>(preview::ProxyState::Checking),
        ProxyMissing = static_cast<int>(preview::ProxyState::Missing),
        ProxyBuilding = static_cast<int>(preview::ProxyState::Building),
        ProxyReady = static_cast<int>(preview::ProxyState::Ready),
        ProxyFailed = static_cast<int>(preview::ProxyState::Failed)
    };
    Q_ENUM(ProxyStatus)
    enum ProxyPreference {
        PreferAutomatic = static_cast<int>(preview::ProxyChoice::Automatic),
        PreferProxy = static_cast<int>(preview::ProxyChoice::Proxy),
        PreferOriginal = static_cast<int>(preview::ProxyChoice::Original)
    };
    Q_ENUM(ProxyPreference)

    enum QualityMode { Full, Half, Quarter, Auto };
    Q_ENUM(QualityMode)
    enum TrimSide { TrimStart, TrimEnd };
    Q_ENUM(TrimSide)

    [[nodiscard]] bool canTrimSelectedClip() const;
    [[nodiscard]] bool trimActive() const;
    // clipId, edge, loading, error, startUs, endUs, cutUs, firstFrame,
    // lastFrame (od 1), frameCount, deltaUs, frameDelta, beforeLabel, afterLabel,
    // canCommit i canPlay. Czas na osi zwracany do wyświetlenia w µs.
    [[nodiscard]] QVariantMap trimState() const;
    [[nodiscard]] QImage trimBeforeImage() const;
    [[nodiscard]] QImage trimAfterImage() const;
    Q_INVOKABLE bool beginTrim(const QString& clipId, TrimSide edge);
    Q_INVOKABLE bool stepTrim(int direction);
    // Numery klatek źródła od 1, obie granice włącznie.
    Q_INVOKABLE bool setTrimFrames(const QString& first, const QString& last);
    // Absolutna pozycja przeciąganej krawędzi w µs na osi.
    Q_INVOKABLE bool dragTrim(qreal filmTimeUs);
    // Pusta mapa oznacza brak przyciągnięcia. Klucze: snapUs, snapKind, snapClipId.
    Q_INVOKABLE QVariantMap trimSnapTarget(qreal timeUs, qreal pixelsPerSecond) const;
    Q_INVOKABLE void finishTrimDrag();
    Q_INVOKABLE bool commitTrim();
    Q_INVOKABLE void cancelTrim();
    Q_INVOKABLE bool playAroundTrim();

    [[nodiscard]] bool moveActive() const noexcept { return moveDraft_.has_value(); }
    // clipId, valid, insertion, linked, startUs, endUs, markerUs i error.
    // Czasy mogą mieć część ułamkową i służą wyłącznie do prezentacji.
    [[nodiscard]] QVariantMap moveState() const;
    [[nodiscard]] QString moveError() const { return moveError_; }
    Q_INVOKABLE bool beginMove(const QString& id, bool fromLibrary = false);
    // track przyjmuje ClipModel.Music lub ClipModel.Voice. Czas na osi w µs.
    Q_INVOKABLE bool canAddAudioSource(const QString& sourceId) const;
    Q_INVOKABLE bool addAudioSource(const QString& sourceId, int track, qreal startUs);
    Q_INVOKABLE bool beginAudioDrop(const QString& sourceId, int track);
    Q_INVOKABLE bool updateAudioDrop(int track, qreal startUs);
    // Free: startUs to żądany początek. Insert: beforeVideoId to UUID
    // obrazu (pusty oznacza koniec), a startUs jest pomijany.
    Q_INVOKABLE bool updateMove(qreal startUs, bool insertion, const QString& beforeVideoId);
    // Swobodny ruch o pełne mikrosekundy z zachowaniem ułamka początku.
    Q_INVOKABLE bool updateMoveBy(qreal deltaUs);
    Q_INVOKABLE bool updateMoveWithSnap(qreal deltaUs, qreal pixelsPerSecond);
    // Najbliższa granica wstawienia. beforeVideoId, markerUs i distanceUs.
    Q_INVOKABLE QVariantMap moveInsertionTarget(qreal filmTimeUs) const;
    Q_INVOKABLE bool commitMove();
    Q_INVOKABLE void cancelMove();

    [[nodiscard]] bool canRemoveSelectedClip() const;
    [[nodiscard]] QString removeError() const { return removeError_; }
    // Zwraca true po zatwierdzeniu usunięcia w historii.
    Q_INVOKABLE bool removeSelectedClip(bool closeGap = false);
    [[nodiscard]] bool hasCopiedClip() const { return !clipClipboard_.clips.empty(); }
    [[nodiscard]] QString clipClipboardError() const { return clipClipboardError_; }
    Q_INVOKABLE bool copySelectedClip();
    Q_INVOKABLE bool pasteClip();
    Q_INVOKABLE bool pasteClipAt(qint64 timeUs);
    Q_INVOKABLE bool duplicateSelectedClip();

    [[nodiscard]] QString linkError() const { return linkError_; }
    // Odpowiedniki na drugiej ścieżce z kluczami id, label i error.
    Q_INVOKABLE QVariantList linkCandidates(const QString& clipId) const;
    Q_INVOKABLE bool unlinkClip(const QString& clipId);
    Q_INVOKABLE bool linkClips(const QString& firstClipId, const QString& secondClipId);

    explicit EditorController(QObject* parent = nullptr);
    ~EditorController() override;

    [[nodiscard]] SourceModel* sourceModel() noexcept { return &sourceModel_; }
    [[nodiscard]] ClipModel* clipModel() noexcept { return &clipModel_; }
    [[nodiscard]] preview::TimelineMedia* timelineMedia() noexcept { return &timelineMedia_; }
    // Odczyt projektu i aktualizacje modelu należą do wątku właściciela.
    [[nodiscard]] const core::Project& project() const noexcept { return project_; }
    // Podmiana całego dokumentu z odrębną historią i sesją odczytu.
    bool replaceDocument(core::Project project,
                         std::vector<core::SourceAvailability> availability = {});
    [[nodiscard]] core::Project exportSnapshot() const;
    [[nodiscard]] QHash<QString, storage::SourceFileStamp> sourceFileStamps() const;
    [[nodiscard]] bool checkingSources() const noexcept;
    [[nodiscard]] bool relinking() const noexcept;
    [[nodiscard]] QString relinkError() const;
    Q_INVOKABLE bool relinkSource(const QString& sourceId, const QUrl& url);
    Q_INVOKABLE bool canRelinkSource(const QString& sourceId) const;
    void cancelRelink();
    [[nodiscard]] bool importing() const noexcept { return importCompleted_ < importTotal_; }
    [[nodiscard]] int importCompleted() const noexcept { return importCompleted_; }
    [[nodiscard]] int importTotal() const noexcept { return importTotal_; }
    [[nodiscard]] QString importNotice() const { return importNotice_; }
    [[nodiscard]] QString selectedSourceId() const { return selectedSourceId_; }
    [[nodiscard]] bool canAppendSelectedSource() const;
    [[nodiscard]] QString selectedClipId() const { return selectedClipId_; }
    [[nodiscard]] QStringList selectedClipIds() const { return selectedClipIds_; }
    [[nodiscard]] bool hasClipGroup() const { return clipSelection_.size() > 1; }
    [[nodiscard]] QVariantMap selectedClip() const;
    [[nodiscard]] qint64 timelineDurationUs() const noexcept { return timelineDurationUs_; }
    [[nodiscard]] QString appendError() const { return appendError_; }
    [[nodiscard]] quint64 documentRevision() const noexcept { return documentRevision_; }
    [[nodiscard]] bool canUndo() const noexcept;
    [[nodiscard]] bool canRedo() const noexcept;
    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();
    // Zatwierdza kandydata zbudowanego na kopii project(). Zwraca true tylko
    // po zmianie dokumentu. Opcjonalne parametry ustawiają widok po edycji.
    [[nodiscard]] bool apply(core::Project candidate, QString* error = nullptr,
                             std::optional<core::Id> clipId = {},
                             std::optional<qint64> filmTimeUs = {});
    [[nodiscard]] qint64 requestedTimeUs() const noexcept { return requestedTimeUs_; }
    [[nodiscard]] quint64 requestGeneration() const noexcept { return requestGeneration_; }
    [[nodiscard]] qint64 responseTimeUs() const noexcept { return responseTimeUs_; }
    [[nodiscard]] quint64 responseGeneration() const noexcept { return responseGeneration_; }
    [[nodiscard]] quint64 responseRevision() const noexcept { return responseRevision_; }
    // Jawny dostęp z GUI. Dla bieżącej tekstury GPU pierwszy odczyt tworzy migawkę w RAM.
    [[nodiscard]] QImage previewImage() const;
    [[nodiscard]] QualityMode previewQuality() const noexcept { return previewQuality_; }
    [[nodiscard]] QualityMode presentedPreviewQuality() const noexcept { return presentedPreviewQuality_; }
    void setPreviewQuality(QualityMode quality);
    int proxyState() const noexcept { return static_cast<int>(sourceResolver_.state()); }
    int proxyChoice() const noexcept { return static_cast<int>(sourceResolver_.choice()); }
    qint64 proxyCompleted() const noexcept { return sourceResolver_.completed(); }
    qint64 proxyTotal() const noexcept { return sourceResolver_.total(); }
    QString proxyError() const { return sourceResolver_.error(); }
    bool previewUsesProxy() const noexcept { return previewUsesProxy_; }
    quint64 proxyPresentedFrames() const noexcept { return proxyPresentedFrames_; }
    Q_INVOKABLE void createProxy();
    Q_INVOKABLE void cancelProxy();
    Q_INVOKABLE void useProxy();
    Q_INVOKABLE void useOriginal();
    Q_INVOKABLE void useAutomaticProxy();
    [[nodiscard]] qint64 frameTimeUs() const noexcept { return frameTimeUs_; }
    [[nodiscard]] quint64 frameGeneration() const noexcept { return frameGeneration_; }
    [[nodiscard]] quint64 frameRevision() const noexcept { return frameRevision_; }
    [[nodiscard]] bool previewLoading() const noexcept { return previewLoading_; }
    [[nodiscard]] QString previewError() const { return previewError_; }
    [[nodiscard]] QString backgroundPreviewWarning() const;
    [[nodiscard]] QString previewTimecode() const;
    // Ręczne przewijanie pokazuje cel od razu. Odtwarzanie i krok śledzą obraz.
    [[nodiscard]] qint64 cursorTimeUs() const noexcept { return cursorTimeUs_; }
    [[nodiscard]] bool playing() const noexcept { return playbackClock_.has_value() || sourcePlaybackStart_.has_value(); }
    [[nodiscard]] QString audioNotice() const { return audioNotice_; }
    // Klucze: clipId (audio, także gdy zaznaczono obraz pary), gainDb, fadeInUs,
    // fadeOutUs, noiseReduction (0–1), duckingDb, duckingAttackMs, duckingReleaseMs,
    // durationUs i track. fadeInSeconds i fadeOutSeconds służą
    // do edycji pełnej wartości int64 bez konwersji na liczbę JavaScript.
    // Pusta mapa przy braku klipu audio.
    // Obie mapy zawierają clipId, rateNum, rateDen, rateText i linked.
    [[nodiscard]] QVariantMap selectedAudioClip() const;
    [[nodiscard]] QVariantMap selectedVideoClip() const;
    [[nodiscard]] QString rateEditError() const { return rateEditError_; }
    [[nodiscard]] QString reverseEditError() const { return reverseEditError_; }
    [[nodiscard]] QString effectsEditError() const { return effectsEditError_; }
    [[nodiscard]] QString backgroundEditError() const { return backgroundEditError_; }
    [[nodiscard]] bool colorComparisonActive() const noexcept { return !colorComparisonClipId_.empty(); }
    Q_INVOKABLE bool setClipRate(const QString& clipId, qint64 numerator, qint64 denominator);
    Q_INVOKABLE bool setClipReversed(const QString& clipId, bool reversed);
    Q_INVOKABLE bool insertFreezeFrame(const QString& clipId, qint64 durationUs);
    Q_INVOKABLE bool setFreezeFrameDuration(const QString& clipId, qint64 durationUs);
    [[nodiscard]] QString freezeFrameError() const { return freezeFrameError_; }
    [[nodiscard]] bool hasVideoLayers() const noexcept { return project_.hasVideoLayers(); }
    [[nodiscard]] QString selectedVideoLayerClipId() const { return selectedVideoLayerClipId_; }
    Q_INVOKABLE QVariantList videoLayerClips(int layer) const;
    Q_INVOKABLE bool addVideoLayerClip(const QString& sourceId, int layer, qint64 startUs);
    Q_INVOKABLE bool selectVideoLayerClip(const QString& clipId);
    Q_INVOKABLE bool moveVideoLayerClip(const QString& clipId, qint64 startUs);
    Q_INVOKABLE bool removeVideoLayerClip(const QString& clipId);
    Q_INVOKABLE bool setStillDuration(const QString& clipId, qint64 durationUs);
    Q_INVOKABLE bool setStillDurationText(const QString& clipId, const QString& seconds);
    Q_INVOKABLE bool setClipRateText(const QString& clipId, const QString& value);
    [[nodiscard]] QVariantMap selectedVideoTransform() const;
    Q_INVOKABLE bool setVideoTransition(const QString& clipId, int kind, qint64 durationUs, bool fadeAudio);
    Q_INVOKABLE QVariantMap videoTransition(const QString& clipId) const;
    [[nodiscard]] QVariantMap videoTransitionKinds() const;
    Q_INVOKABLE bool setVideoTransform(const QString& clipId, double x, double y, double scale, double rotation);
    Q_INVOKABLE bool stabilizeClip(const QString& clipId, double strength);
    Q_INVOKABLE bool clearClipStabilization(const QString& clipId);
    Q_INVOKABLE void cancelStabilization();
    [[nodiscard]] bool stabilizing() const noexcept { return stabilizing_; }
    [[nodiscard]] int stabilizationProgress() const noexcept { return stabilizationProgress_; }
    [[nodiscard]] QString stabilizationError() const { return stabilizationError_; }
    [[nodiscard]] QString transformKeyframeError() const { return transformKeyframeError_; }
    Q_INVOKABLE bool setTransformKeyframe(const QString& clipId, qint64 offsetUs,
                                          double x, double y, double scale, double rotation);
    Q_INVOKABLE bool removeTransformKeyframe(const QString& clipId, qint64 offsetUs);
    Q_INVOKABLE bool clearTransformKeyframes(const QString& clipId);
    Q_INVOKABLE bool applyTransformZoom(const QString& clipId);
    Q_INVOKABLE QVariantList transformKeyframes(const QString& clipId) const;
    Q_INVOKABLE QVariantMap transformAtOffset(const QString& clipId, qint64 offsetUs) const;
    Q_INVOKABLE bool setClipColorEffects(const QString& clipId, double grayscaleIntensity,
                                         double contrast, double brightness);
    Q_INVOKABLE bool setClipColorCorrection(const QString& clipId, double exposureEv,
                                           double saturation, double temperature);
    Q_INVOKABLE bool setClipEffectsBypassed(const QString& clipId, bool bypass);
    Q_INVOKABLE bool resetClipEffects(const QString& clipId);
    Q_INVOKABLE bool setBackgroundRemoval(const QString& clipId, int mode, const QString& color,
                                         double threshold, double softness);
    Q_INVOKABLE bool setClipLut(const QString& clipId, const QUrl& file, double intensity);
    Q_INVOKABLE bool setClipLutIntensity(const QString& clipId, double intensity);
    Q_INVOKABLE bool clearClipLut(const QString& clipId);
    Q_INVOKABLE bool setColorComparison(bool active);
    [[nodiscard]] QString audioEditError() const { return audioEditError_; }
    Q_INVOKABLE bool setClipAudioParameters(const QString& clipId, double gainDb,
                                           qint64 fadeInUs, qint64 fadeOutUs);
    Q_INVOKABLE bool setClipAudioParametersText(const QString& clipId, const QString& gainDb,
        const QString& fadeInSeconds, const QString& fadeOutSeconds);
    Q_INVOKABLE bool setNoiseReduction(const QString& clipId, double strength);
    Q_INVOKABLE bool setMusicDucking(const QString& clipId, double amountDb, int attackMs, int releaseMs);
    Q_INVOKABLE bool trackMuted(int track) const;
    Q_INVOKABLE bool setTrackMuted(int track, bool muted);
    [[nodiscard]] float audioPeakLeft() const noexcept { return audioPeak_.left; }
    [[nodiscard]] float audioPeakRight() const noexcept { return audioPeak_.right; }
    [[nodiscard]] bool audioClipping() const noexcept { return audioClipping_; }
    [[nodiscard]] preview::AudioOutputDiagnostics audioDiagnostics() const;
    // Wywołanie w wątku GUI. Odejmowanie snapshotów daje liczniki przedziału.
    [[nodiscard]] diagnostics::PreviewMetricsSnapshot previewMetrics() const;
    Q_INVOKABLE void setAudioDeviceUnavailableForTesting(bool unavailable);
    void setDefaultDeviceChangedForTesting(bool changed);
    [[nodiscard]] PreviewMode previewMode() const noexcept { return previewMode_; }
    [[nodiscard]] QString previewSourceId() const { return previewSourceId_; }
    [[nodiscard]] QString previewSourceName() const;
    [[nodiscard]] bool canPreview() const noexcept;
    // Wartości od zera; -1 oznacza brak indeksu, pusty QVariant brak znacznika.
    [[nodiscard]] qint64 projectFrameIndex() const noexcept;
    [[nodiscard]] qint64 sourceFrameIndex() const noexcept;
    [[nodiscard]] QVariant sourcePts() const;
    [[nodiscard]] QVariant sourcePresentationPts() const;
    [[nodiscard]] QVariant sourceTimeUs() const;
    [[nodiscard]] int sourceTimeBaseNum() const noexcept;
    [[nodiscard]] int sourceTimeBaseDen() const noexcept;
    [[nodiscard]] qint64 sourceFrameCount() const noexcept { return sourceFrameCount_; }
    [[nodiscard]] QString frameSourceName() const;
    // inIndex/outIndex liczone od zera (-1 podczas ustalania granicy),
    // opcjonalne inTimeUs/outTimeUs/endTimeUs, frameCount i durationUs, valid i message.
    [[nodiscard]] QVariantMap sourceRange() const;
    [[nodiscard]] QImage sourceInThumbnail() const;
    [[nodiscard]] QImage sourceOutThumbnail() const;
    [[nodiscard]] bool canMarkSourceFrame() const;
    [[nodiscard]] QString appendWarning() const { return appendWarning_; }
    [[nodiscard]] bool canSplitSelectedClip() const;
    [[nodiscard]] QString splitError() const { return splitError_; }
    // Zwraca true tylko po zatwierdzeniu podziału.
    Q_INVOKABLE bool splitSelectedClip();
    [[nodiscard]] bool canRippleTrimToPlayhead() const;
    Q_INVOKABLE bool rippleTrimToPlayhead(bool trimStart);
    Q_INVOKABLE bool markSourceIn();
    Q_INVOKABLE bool markSourceOut();
    Q_INVOKABLE bool goToSourceIn();
    Q_INVOKABLE bool goToSourceOut();
    Q_INVOKABLE void clearSourceRange();
    Q_INVOKABLE bool appendSourceRange();
    Q_INVOKABLE bool openSource(const QString& sourceId);
    Q_INVOKABLE void showSource();
    Q_INVOKABLE void showFilm();
    Q_INVOKABLE bool requestSourceFrame(qint64 index);
    Q_INVOKABLE bool isTextEditing(QObject* focusItem) const;
    Q_INVOKABLE bool previewWindowInteractionBlocked() const;

    // Kolejność URL zostaje zachowana również między kolejnymi wywołaniami.
    Q_INVOKABLE void importUrls(const QList<QUrl>& urls);
    // Sprawdza postać URL bez otwierania pliku.
    Q_INVOKABLE bool canImportUrls(const QList<QUrl>& urls) const;
    // Puste UUID czyści zaznaczenie. Nieznane UUID pozostawia zaznaczenie bez zmian.
    Q_INVOKABLE bool selectSource(const QString& sourceId);
    Q_INVOKABLE bool selectClip(const QString& clipId);
    Q_INVOKABLE bool toggleClipSelection(const QString& clipId);
    Q_INVOKABLE bool moveSelectedClips(qint64 deltaUs);
    [[nodiscard]] QString selectedCueId() const { return selectedCueId_; }
    // Klucze: cueId, startUs, endUs, text, startSeconds, endSeconds, anchorClipId, visible.
    [[nodiscard]] QVariantMap selectedCue() const;
    [[nodiscard]] QString cueError() const { return cueError_; }
    [[nodiscard]] bool srtBusy() const noexcept { return srtBusy_; }
    [[nodiscard]] QString srtMessage() const { return srtMessage_; }
    // Wynik logiczny oznacza przyjęcie zadania, a srtChanged zgłasza zakończenie.
    Q_INVOKABLE bool importSrt(const QUrl& file);
    Q_INVOKABLE bool saveSrt(const QUrl& file, const QUrl& projectFile = QUrl(),
                             const QUrl& recoveryFile = QUrl());
    Q_INVOKABLE void cancelSrt();
    Q_INVOKABLE bool transcribeClip(const QString& clipId);
    Q_INVOKABLE void cancelTranscription();
    Q_INVOKABLE bool acceptTranscription();
    Q_INVOKABLE void discardTranscription();
    [[nodiscard]] bool transcribing() const noexcept { return transcribing_; }
    [[nodiscard]] int transcriptionProgress() const noexcept { return transcriptionProgress_; }
    [[nodiscard]] QString transcriptionError() const { return transcriptionError_; }
    [[nodiscard]] QVariantList transcriptionDraft() const;

    Q_INVOKABLE bool detectSilence(const QString& clipId, double thresholdDb, int minimumMs, int paddingMs);
    Q_INVOKABLE void cancelSilence();
    Q_INVOKABLE void discardSilence();
    Q_INVOKABLE bool applySilenceCuts(const QVariantList& indices, bool closeGaps);
    [[nodiscard]] bool detectingSilence() const noexcept { return detectingSilence_; }
    [[nodiscard]] int silenceProgress() const noexcept { return silenceProgress_; }
    [[nodiscard]] QString silenceError() const { return silenceError_; }
    [[nodiscard]] QVariantList silenceRanges() const;
    Q_INVOKABLE bool detectScenes(const QString& clipId, int sensitivity, int minimumMs);
    Q_INVOKABLE void cancelScenes();
    Q_INVOKABLE void discardScenes();
    Q_INVOKABLE bool applySceneCuts(const QVariantList& indices);
    [[nodiscard]] bool detectingScenes() const noexcept { return detectingScenes_; }
    [[nodiscard]] int sceneProgress() const noexcept { return sceneProgress_; }
    [[nodiscard]] QString sceneError() const { return sceneError_; }
    [[nodiscard]] QVariantList sceneCuts() const;
    Q_INVOKABLE bool prepareTracking(const QString& clipId);
    Q_INVOKABLE bool trackObject(const QString& clipId, double x, double y, double width, double height);
    Q_INVOKABLE void cancelTracking();
    Q_INVOKABLE void discardTracking();
    Q_INVOKABLE bool applyTracking(const QString& targetClipId);
    [[nodiscard]] bool tracking() const noexcept { return tracking_; }
    [[nodiscard]] int trackingProgress() const noexcept { return trackingProgress_; }
    [[nodiscard]] QString trackingError() const { return trackingError_; }
    [[nodiscard]] QString trackingImage() const;
    [[nodiscard]] QVariantList trackingPoints() const;
    [[nodiscard]] QVariantList trackingPreview() const;
    [[nodiscard]] qint64 trackingLostAtUs() const noexcept { return trackingResult_.lostAtUs.value_or(-1); }
    [[nodiscard]] QVariantList trackingTargets() const;
    Q_INVOKABLE bool analyzeVertical(const QString& clipId, int width, bool automatic);
    Q_INVOKABLE void cancelVertical();
    Q_INVOKABLE void discardVertical();
    Q_INVOKABLE bool applyVertical();
    [[nodiscard]] bool analyzingVertical() const noexcept { return analyzingVertical_; }
    [[nodiscard]] int verticalProgress() const noexcept { return verticalProgress_; }
    [[nodiscard]] QString verticalError() const { return verticalError_; }
    [[nodiscard]] QVariantList verticalPreview() const { return verticalPreview_; }
    [[nodiscard]] bool canSplitSelectedCue() const;
    Q_INVOKABLE QVariantList visibleCues(double startUs, double endUs) const;
    Q_INVOKABLE bool selectCue(const QString& cueId);
    // Lista ujęć w kolejności osi, klucze clipId i label.
    Q_INVOKABLE QVariantList cueAnchorClips() const;
    Q_INVOKABLE bool pinCue(const QString& cueId, const QString& clipId);
    Q_INVOKABLE bool unpinCue(const QString& cueId);
    Q_INVOKABLE bool addCueAtCursor();
    Q_INVOKABLE QVariantMap cueDraftAtCursor() const;
    Q_INVOKABLE bool addCue(const QString& text, const QString& startSeconds, const QString& endSeconds);
    Q_INVOKABLE bool setCueText(const QString& cueId, const QString& text);
    // Pola stylu z selectedCue["style"]. Kolory zapisuje się jako #AARRGGBB.
    Q_INVOKABLE bool setCueStyle(const QString& cueId, const QVariantMap& style);
    Q_INVOKABLE bool moveCue(const QString& cueId, qint64 startUs);
    Q_INVOKABLE bool trimCue(const QString& cueId, TrimSide edge, qint64 timeUs);
    Q_INVOKABLE bool setCueRange(const QString& cueId, qint64 startUs, qint64 endUs);
    Q_INVOKABLE bool editCue(const QString& cueId, const QString& text,
                            const QString& startSeconds, const QString& endSeconds);
    Q_INVOKABLE bool splitSelectedCue();
    Q_INVOKABLE bool removeSelectedCue();
    Q_INVOKABLE bool appendSource(const QString& sourceId);
    Q_INVOKABLE bool appendSelectedSource();
    // Przyjmuje czas z półotwartego zakresu projektu, w mikrosekundach.
    Q_INVOKABLE bool requestPreview(qint64 timeUs);
    // Pozycje w pikselach logicznych: początek widoku i punkt względem niego.
    Q_INVOKABLE bool seekTimeline(qreal contentX, qreal x, qreal pixelsPerSecond);
    Q_INVOKABLE bool play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void togglePlayback();
    // Kierunek -1 lub +1. Krok zaczyna się od ostatniego zaprezentowanego obrazu.
    Q_INVOKABLE bool stepFrame(int direction);
    Q_INVOKABLE bool jumpToPreviewEdge(bool end);
    // Wariant sterowany przez wywołującego. Czas podaje się w tej samej domenie monotonicznej.
    bool playAt(preview::PlaybackClock::TimePoint now);
    void advancePlayback(preview::PlaybackClock::TimePoint now);
    Q_INVOKABLE void shutdown();

signals:
    void linkErrorChanged();
    void relinkChanged();
    void moveChanged();
    void removeAvailabilityChanged();
    void removeErrorChanged();
    void clipClipboardChanged();
    void clipClipboardErrorChanged();
    void importProgressChanged();
    void projectChanged();
    void selectedVideoLayerClipChanged();
    void selectedVideoClipChanged();
    void canTrimSelectedClipChanged();
    void selectedVideoTransformChanged();
    void profileErrorChanged();
    void historyChanged();
    void selectedSourceChanged();
    void selectedClipChanged();
    void selectedCueChanged();
    void cueErrorChanged();
    void srtChanged();
    void canSplitSelectedCueChanged();
    void rateEditErrorChanged();
    void reverseEditErrorChanged();
    void freezeFrameErrorChanged();
    void stabilizationChanged();
    void transformKeyframeErrorChanged();
    void transcriptionChanged();
    void silenceChanged();
    void silenceRangesChanged();
    void sceneChanged();
    void sceneCutsChanged();
    void trackingChanged();
    void trackingResultChanged();
    void verticalChanged();
    void verticalPreviewChanged();
    void effectsEditErrorChanged();
    void backgroundEditErrorChanged();
    void colorComparisonChanged();
    void timelineChanged();
    void appendErrorChanged();
    void previewRequestChanged();
    void previewResponseChanged();
    void previewFrameChanged();
    void previewQualityChanged();
    void proxyChanged();
    void previewStatusChanged();
    void cursorTimeChanged();
    void playingChanged();
    void audioNoticeChanged();
    void audioEditErrorChanged();
    void audioMeterChanged();
    void previewModeChanged();
    void previewAvailabilityChanged();
    void sourceFrameCountChanged();
    void sourceRangeChanged();
    void canMarkSourceFrameChanged();
    void appendWarningChanged();
    void canSplitSelectedClipChanged();
    void splitErrorChanged();
    void trimChanged();
    // Wątek GUI, wyłącznie dla nowej klatki po frameSwapped.
    void previewPresented(const montaz::diagnostics::PreviewPresentation& presentation);

private:
    friend class preview::TimelineMedia;
    [[nodiscard]] std::vector<preview::TimelineMediaClip> timelineMediaClips(
        double startUs, double endUs, double minimumDurationUs, std::size_t perTrackLimit) const;
    struct RelinkState;
    std::unique_ptr<RelinkState> relink_;
    void scheduleSourceChecks(bool full);
    void startSourceChecks();
    void refreshSourceAvailability(const QSet<QString>& changed);
    void stopSourceChecks();
    void invalidateSourceChecks();
    [[nodiscard]] bool sourceUsable(const core::Source& source) const;
    [[nodiscard]] core::Project mediaSnapshot(const core::Project& project) const;
    struct MoveDraft {
        std::vector<core::Id> group;
        core::Id id;
        bool fromLibrary = false;
        bool libraryVideo = false;
        bool insertion = false;
        bool linked = false;
        std::optional<core::TrackKind> audioTrack;
        QString beforeVideoId;
        std::optional<core::PreciseTimeUs> start;
        std::optional<TimelineScale::SnapTarget> snap;
        std::optional<core::Project> candidate;
        core::Id resultId;
        qreal startUs = 0;
        qreal endUs = 0;
        qreal markerUs = 0;
    };
    bool updateMoveDraft(std::optional<core::PreciseTimeUs> start, bool insertion,
                         const QString& beforeVideoId,
                         std::optional<TimelineScale::SnapTarget> snap = {});
    bool updateGroupMove(qint64 deltaUs);
    bool rejectMove(QString error);
    std::optional<MoveDraft> moveDraft_;
    QString moveError_;

    friend class preview::PreviewItem;
    void setPreviewVideoDevice(std::shared_ptr<ID3D11Device> device);
    [[nodiscard]] bool usesScenePlayback() const;
    void syncFilmPlayback();
    void advanceFilmPlayback(preview::PlaybackClock::TimePoint now, qint64 audioPositionUs);
    QPointer<preview::PreviewItem> previewView_;
    std::shared_ptr<ID3D11Device> previewVideoDevice_;
    struct PreviewRequestStamp {
        quint64 generation = 0;
        qint64 index = -1;
        diagnostics::MetricsClock::time_point started;
    };
    void recordPreviewPresentation(quint64 serial, diagnostics::PreviewPresentation presentation);
    void stampPreviewRequest(qint64 index, diagnostics::MetricsClock::time_point now);
    void closePlaybackMetrics() noexcept;
    diagnostics::PreviewMetrics previewMetrics_;
    std::shared_ptr<diagnostics::PlaybackFrameSlot> playbackFrameSlot_;
    std::shared_ptr<diagnostics::PlaybackFrameSlot> framePlaybackSlot_;
    std::optional<diagnostics::MetricsClock::time_point> frameRequestedAt_;
    diagnostics::PreviewFrameIdentity frameIdentity_;
    quint64 previewFrameSerial_ = 0;
    quint64 lastSwappedSerial_ = 0;
    quint64 scenePlaybackSwapSerial_ = 0;
    std::array<PreviewRequestStamp, 16> previewRequestStamps_{};
    std::size_t nextPreviewRequestStamp_ = 0;

    struct ImportWork;
    struct ImportResult;
    struct RangeState;
    struct TrimState;
    void finishTrimPreview(preview::SourceRangeResult result);
    void submitTrim();
    void restoreTrimPlayback();

    void startNextImport();
    void finishImport(ImportResult result);
    void setAppendError(QString error);
    void setAppendWarning(QString warning);
    void setSplitError(QString error);
    void setFreezeFrameError(QString error);
    bool setStabilizationError(QString error);
    void setRemoveError(QString error);
    void setLinkError(QString error);
    void installDocument(core::Project project, const std::optional<core::Id>& clipId = {},
                         std::optional<qint64> filmTimeUs = {}, bool replacing = false);
    void syncSources(const std::vector<core::Source>& previous);
    [[nodiscard]] core::SourceAvailability availabilityOf(const core::Source& source) const;
    [[nodiscard]] std::optional<qint64> confirmedSplitTime(bool requireFrame = false) const;
    [[nodiscard]] bool splitTimeInsideSelectedClip(qint64 time, bool requireFrame) const;
    void requestRangeEdges();
    void finishRangeEdge();
    bool markSourceEdge(bool out);
    bool goToSourceEdge(bool out);
    bool canEditVideoLayers() const;
    bool applyTransformKeyframes(const core::Clip& clip, core::TransformKeyframes points, bool checkProjectSize);
    void setTransformKeyframeError(QString error);
    [[nodiscard]] QString checkEditSize(core::Project& candidate) const;
    bool applyVideoLayerEdit(core::Project candidate);
    void updatePreviewProject(std::optional<qint64> filmTimeUs, bool sourceChanged, bool libraryChanged,
                              bool documentChanged = true);
    void finishPreview(bool scenePaced = false);
    bool beginPlayback(preview::PlaybackClock::TimePoint now, bool live);
    void stopPlayback(bool reachedEnd = false);
    void pausePlayback(bool reachedEnd);
    void startSourceAudio(qint64 startUs, std::optional<qint64> indexedEndUs);
    void setAudioNotice(QString notice);
    void setAudioEditError(QString error);
    void setRateEditError(QString error);
    void setReverseEditError(QString error);
    void setEffectsEditError(QString error);
    void setCueError(QString error);
    void setSrtStatus(bool busy, QString message);
    bool setTranscriptionError(QString error);
    void clearTranscription(QString error = {});
    void stopTranscriptionWorker();
    [[nodiscard]] bool transcriptionSourceMatches() const;
    bool setSilenceError(QString error);
    void clearSilence(QString error = {});
    void stopSilenceWorker();
    [[nodiscard]] bool silenceSourceMatches() const;
    bool setSceneError(QString error);
    void clearScenes(QString error = {});
    void stopSceneWorker();
    [[nodiscard]] bool sceneSourceMatches() const;
    bool startTrackingWork(std::optional<media::TrackingRegion> region);
    bool setTrackingError(QString error);
    void clearTracking(QString error = {});
    void stopTrackingWorker();
    [[nodiscard]] bool trackingSourceMatches() const;
    [[nodiscard]] bool trackingTargetOverlaps(const core::Clip& clip) const;
    [[nodiscard]] QString trackingTargetIssue(const core::Clip& clip) const;
    bool setVerticalError(QString error);
    void clearVertical(QString error = {});
    void stopVerticalWorker();
    [[nodiscard]] bool verticalSourceMatches(const core::SourceFileStamp& stamp) const;
    bool saveCue(const std::optional<QString>& cueId, const QString& text,
                 const QString& startSeconds, const QString& endSeconds);
    bool applyCueEdit(core::CueEditResult result, bool selectResult = false, bool checkProjectSize = false);
    [[nodiscard]] const core::Clip* clipForLutEdit(const QString& clipId);
    bool applyClipEffects(const QString& clipId, const core::VideoEffects& effects, bool checkProjectSize = false);
    void clearColorComparison();
    void updateAudioMeter(audio::StereoPeak peak = {}, bool clipping = false);
    bool submitPreview(qint64 timeUs, bool frameStep, int direction = 1,
                       diagnostics::MetricsClock::time_point started = diagnostics::MetricsClock::now());
    bool submitSource(qint64 index, int direction = 1,
                      diagnostics::MetricsClock::time_point started = diagnostics::MetricsClock::now());
    void dispatchStep();
    void switchPreviewMode(PreviewMode mode);
    void clearPreviewFrame();
    void setSourceFrameCount(qint64 count);
    void presentFrame(preview::FrameResult result);
    void finishSourcePlayback(preview::PlaybackClock::TimePoint now);
    void setCursorTime(qint64 timeUs);

    core::Project project_;
    bool insertClipSnapshot(const core::ClipClipboard& snapshot, std::optional<core::PreciseTimeUs> cursor);
    void setClipClipboardError(QString error);
    core::ClipClipboard clipClipboard_;
    QString clipClipboardError_;
    QString profileError_;
    core::History history_{project_};
    SourceModel sourceModel_;
    ClipModel clipModel_;
    preview::TimelineMedia timelineMedia_;
    std::unique_ptr<ImportWork> work_;
    int importCompleted_ = 0;
    quint64 importSession_ = 0;
    QHash<QString, core::SourceAvailability> loadedAvailability_;
    int importTotal_ = 0;
    QString importNotice_;
    QString selectedSourceId_;
    void setClipSelection(std::vector<core::Id> selection);
    void refreshClipSelection();
    std::vector<core::Id> clipSelection_;
    QStringList selectedClipIds_;
    QString selectedClipId_;
    QString selectedVideoLayerClipId_;
    QString selectedCueId_;
    QString cueError_;
    bool srtBusy_ = false;
    QString srtMessage_;
    std::jthread srtWorker_;
    struct TranscriptionInput {
        QString sourceId;
        std::filesystem::path path;
        std::optional<core::SourceFileStamp> stamp;
        quint64 revision;
    };
    std::optional<TranscriptionInput> transcriptionInput_;
    std::vector<core::Cue> transcriptionCues_;
    std::jthread transcriptionWorker_;
    bool transcribing_ = false;
    int transcriptionProgress_ = 0;
    QString transcriptionError_;
    struct ClipAnalysisInput {
        core::Id clipId;
        QString sourceId;
        std::filesystem::path path;
        std::optional<core::SourceFileStamp> stamp;
        quint64 revision;
    };
    std::optional<ClipAnalysisInput> silenceInput_;
    std::vector<core::CueRange> silenceRanges_;
    std::jthread silenceWorker_;
    bool detectingSilence_ = false;
    int silenceProgress_ = 0;
    QString silenceError_;
    std::optional<ClipAnalysisInput> sceneInput_;
    std::vector<media::SceneCut> sceneCuts_;
    std::jthread sceneWorker_;
    bool detectingScenes_ = false;
    int sceneProgress_ = 0;
    QString sceneError_;
    std::optional<media::TrackingInput> trackingInput_;
    std::optional<media::TrackingReference> trackingReference_;
    media::TrackingResult trackingResult_;
    quint64 trackingRevision_ = 0;
    std::jthread trackingWorker_;
    bool tracking_ = false;
    int trackingProgress_ = 0;
    QString trackingError_;
    struct VerticalInput {
        ClipAnalysisInput file;
        core::Profile profile;
        QString selection;
    };
    std::optional<VerticalInput> verticalInput_;
    core::TransformKeyframes verticalKeys_;
    QVariantList verticalPreview_;
    std::jthread verticalWorker_;
    bool analyzingVertical_ = false;
    int verticalProgress_ = 0;
    QString verticalError_;
    QString rateEditError_;
    QString reverseEditError_;
    QString freezeFrameError_;
    std::jthread stabilizationWorker_;
    bool stabilizing_ = false;
    int stabilizationProgress_ = 0;
    QString stabilizationError_;
    QString transformKeyframeError_;
    QString effectsEditError_;
    QString backgroundEditError_;
    core::Id colorComparisonClipId_;
    qint64 timelineDurationUs_ = 0;
    qint64 lastFilmFrame_ = -1;
    qint64 lastFilmTimeUs_ = -1;
    QString appendError_;
    QString appendWarning_;
    QString splitError_;
    QString removeError_;
    QString linkError_;
    std::unique_ptr<RangeState> ranges_;
    std::unique_ptr<TrimState> trim_;
    std::optional<core::PreciseTimeUs> trimPlaybackFrom_;
    std::optional<core::PreciseTimeUs> trimPlaybackTo_;
    std::optional<qint64> trimPlaybackRestoreUs_;
    std::shared_ptr<const core::Project> trimPlaybackProject_;
    QString lastTrimClipId_;
    TrimSide lastTrimSide_ = TrimStart;
    quint64 lastTrimRevision_ = 0;
    std::unique_ptr<preview::FrameWorker> frameWorker_;
    preview::SourceResolver sourceResolver_;
    preview::SourceResolver playbackAutoResolver_;
    void checkPlaybackProxy(const QByteArray& sourceId);
    void confirmOriginalAfterPlayback();
    std::shared_ptr<const preview::ProxySource> playbackProxy_;
    bool previewUsesProxy_ = false;
    quint64 proxyPresentedFrames_ = 0;
    void selectProxySource();
    [[nodiscard]] std::shared_ptr<const preview::ProxySource> resolvedPlaybackProxy() const;
    preview::AudioOutput audioOutput_;
    QString audioNotice_;
    QString audioEditError_;
    audio::StereoPeak audioPeak_;
    bool audioClipping_ = false;
    bool livePlayback_ = false;
    bool audioPlayback_ = false;
    bool sourceAudioWaitingForEnd_ = false;
    QTimer playbackTimer_;
    std::optional<preview::PlaybackClock> playbackClock_;
    std::int64_t playbackTargetIndex_ = -1;
    std::optional<std::int64_t> playbackPresentedIndex_;
    bool playbackAtEnd_ = false;
    PreviewMode previewMode_ = Film;
    QString previewSourceId_;
    std::optional<core::Stream> previewSourceStream_;
    qint64 sourceFrameCount_ = -1;
    qint64 sourcePosition_ = -1;
    qint64 filmPositionUs_ = -1;
    preview::FrameStepper stepper_;
    bool stepsAfterSeek_ = false;
    bool resumeAfterSteps_ = false;
    std::unique_ptr<preview::FrameResult> confirmedFrame_;
    std::unique_ptr<preview::FrameResult> nextSourceFrame_;
    std::optional<preview::PlaybackClock::TimePoint> sourcePlaybackStart_;
    preview::PlaybackClock::TimePoint sourcePlaybackNow_;
    qint64 sourcePlaybackStartUs_ = 0;
    qint64 sourceRequestedIndex_ = -1;
    bool sourcePlaybackNeedsAnchor_ = false;
    std::optional<qint64> sourcePlaybackEndUs_;
    std::shared_ptr<const core::Project> previewProject_;
    quint64 documentRevision_ = 0;
    qint64 requestedTimeUs_ = -1;
    qint64 cursorTimeUs_ = -1;
    quint64 requestGeneration_ = 0;
    qint64 responseTimeUs_ = -1;
    quint64 responseGeneration_ = 0;
    quint64 responseRevision_ = 0;
    mutable QImage previewImage_;
    mutable gpu::VideoSurfaceReadback pausedReadback_;
    mutable std::uint64_t previewImageReadbacks_ = 0;
    QualityMode previewQuality_ = Full;
    QualityMode presentedPreviewQuality_ = Full;
    bool previewQualitySelected_ = false;
    preview::AutoPreviewQuality autoPreviewQuality_;
    std::optional<core::TimeUs> qualitySourceWindowStartUs_;
    quint64 qualityGenerationFloor_ = 0;
    qint64 qualitySourceIndex_ = -1;
    qint64 qualitySourceSwapPositionUs_ = -1;
    qint64 qualitySourceTimeUs_ = -1;
    std::uint64_t qualitySourceExpected_ = 0;
    std::uint64_t qualitySourceLost_ = 0;

    [[nodiscard]] std::optional<preview::PreviewQuality> requestQuality() const noexcept;
    void restartQualitySampling();
    void refreshPlaybackQuality();
    void sampleFilmQuality(diagnostics::MetricsClock::time_point now,
                           preview::AutoPreviewQuality::Time playbackTime);
    void sampleSourceQuality(const diagnostics::PreviewPresentation& presentation);
    qint64 frameTimeUs_ = -1;
    quint64 frameGeneration_ = 0;
    quint64 frameRevision_ = 0;
    bool previewLoading_ = false;
    QString previewError_;
};

} // namespace montaz::app
