#pragma once

#include "core/Trim.h"
#include "gpu/DeviceInfo.h"
#include "gpu/CompositePass.h"
#include "preview/PreviewQuality.h"

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>

#include <memory>
#include <optional>
#include <filesystem>

namespace montaz::preview {

struct ProxySource;

struct SourceFrameTarget {
    std::filesystem::path path;
    core::Stream stream;
    std::int64_t index = 0;
    core::SourceAvailability availability = core::SourceAvailability::Unknown;
    std::optional<core::SourceFileStamp> fileStamp;
};

struct FrameRequest {
    // Migawka pozostaje niezmienna przez cały czas, w którym używa jej pracownik.
    std::shared_ptr<const core::Project> project;
    core::TimeUs timeUs = 0;
    quint64 revision = 0;
    quint64 generation = 0;
    bool fullResolution = false;
    std::optional<SourceFrameTarget> source;
    std::optional<std::int64_t> projectIndex;
    std::optional<std::int64_t> lastProjectIndex;
    int stepDirection = 1;
    // Resolved render level. An empty value preserves the existing preview sizing.
    std::optional<PreviewQuality> quality;
    std::shared_ptr<const ProxySource> proxy;
    std::shared_ptr<ID3D11Device> videoDevice;
    core::Id bypassEffectsClipId;
};

struct FrameResult {
    core::TimeUs timeUs = 0;
    quint64 revision = 0;
    quint64 generation = 0;
    QImage image;
    QString error;
    // Obecny w trybie odtwarzania i określony w klatkach projektu.
    std::optional<std::int64_t> frameIndex;
    std::optional<std::int64_t> projectIndex;
    std::optional<std::int64_t> sourceIndex;
    std::optional<std::int64_t> sourcePts;
    std::optional<std::int64_t> sourcePresentationPts;
    std::optional<std::int64_t> sourceTimeUs;
    int sourceTimeBaseNum = 0;
    int sourceTimeBaseDen = 1;
    std::optional<std::int64_t> sourceFrameCount;
    std::optional<std::int64_t> sourceEndUs;
    QString sourceName;
    QByteArray sourceId;
    QByteArray clipId;
    int sourceStreamIndex = -1;
    PreviewQuality quality = PreviewQuality::Full;
    bool usedProxy = false;
    std::shared_ptr<const ProxySource> failedProxy;
    gpu::StreamInput gpuStream;
    std::optional<core::SourceFileStamp> gpuStreamStamp;
    gpu::VideoSurface surface;
    QString surfaceFallback;
    QString backgroundWarning;
};

struct PlaybackRequest {
    std::shared_ptr<const core::Project> project;
    quint64 revision = 0;
    quint64 generation = 0;
    std::int64_t frameIndex = 0;
    std::int64_t lastFrameIndex = 0;
    bool fullResolution = false;
    // Resolved render level. An empty value preserves the existing preview sizing.
    std::optional<PreviewQuality> quality;
    std::shared_ptr<const ProxySource> proxy;
    std::shared_ptr<ID3D11Device> videoDevice;
};

struct SourceIndexInfo {
    quint64 revision;
    quint64 generation;
    std::int64_t count;
};

struct TrimRequest {
    std::shared_ptr<const core::Project> project;
    core::Id clipId;
    core::TrimEdge edge;
    enum Action { Inspect, Step, Frames, Drag } action = Inspect;
    int direction = 0;
    std::int64_t first = 0;
    std::int64_t last = 0;
    core::TimeUs dragTimeUs = 0;
    std::shared_ptr<const core::Clip> animationOriginal;
};

struct TrimPreview {
    std::optional<core::Project> candidate;
    std::int64_t first = -1;
    std::int64_t last = -1;
    std::int64_t sourceCount = -1;
    QImage before;
    QImage after;
    QString beforeLabel;
    QString afterLabel;
    QString notice;
};

struct SourceRangeRequest {
    quint64 token;
    SourceFrameTarget target;
    bool last;
    bool out;
    bool needThumbnail;
    std::optional<TrimRequest> trim;
};

struct SourceRangeResult {
    quint64 token;
    std::optional<std::int64_t> index;
    std::optional<std::int64_t> count;
    std::optional<core::SourceFramePoint> point;
    std::optional<core::SourceFrameEnd> end;
    int timeBaseNum = 0;
    int timeBaseDen = 1;
    QImage thumbnail;
    QString error;
    std::optional<TrimPreview> trim;
};

// API po stronie wątku właściciela QObject. FFmpeg działa na osobnym wątku.
class FrameWorker : public QObject {
    Q_OBJECT

public:
    explicit FrameWorker(QObject* parent = nullptr);
    ~FrameWorker() override;

    // Zastępuje oczekujące zlecenie. Trwające przygotowanie tego samego obrazu
    // źródła może dokończyć pracę dla nowej generacji.
    void requestFrame(FrameRequest request);
    // Zastępuje dotychczasowe zlecenie. Buforuje od frameIndex do przodu.
    // Indeksy muszą należeć do osi wskazanego projektu.
    void startPlayback(PlaybackRequest request);
    // Cel rośnie w ramach bieżącej generacji. Przesunięcie nie przerywa aktywnego dekodowania.
    void advancePlayback(std::int64_t frameIndex);
    // Anuluje tryb ręczny lub odtwarzanie i czyści kolejkę odpowiedzi.
    void cancel();
    void releaseVideoDevice();
    // Po zmianie biblioteki odrzuca czytniki, indeksy i klatki w wątku dekodera
    // przed następnym odczytem.
    void discardMedia();
    // Odbiera najnowszy gotowy wynik nie późniejszy od celu odtwarzania albo wynik ręczny.
    // Synchronizacja sceny może odebrać klatkę z poprzedniego przedziału audio.
    [[nodiscard]] std::optional<FrameResult> takeResult(bool scenePaced = false);
    [[nodiscard]] std::uint64_t fullReadbacks() const noexcept;
    [[nodiscard]] gpu::CompositeCounters compositeCounters() const noexcept;
    [[nodiscard]] std::optional<SourceIndexInfo> takeSourceIndexInfo();
    // Osobny kanał od kursora. Wykorzystuje ten sam czytnik i indeks.
    void requestRangeEdge(SourceRangeRequest request);
    void cancelRangeEdge();
    [[nodiscard]] std::optional<SourceRangeResult> takeRangeEdge();
    void shutdown();

signals:
    // Emitowany w wątku właściciela po kolejkowanym powiadomieniu z pracownika.
    void resultReady();
    void sourceIndexReady();
    void rangeEdgeReady();

private:
    struct State;
    void ensureStarted();
    std::unique_ptr<State> state_;
};

} // namespace montaz::preview
