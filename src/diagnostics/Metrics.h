#pragma once

#include "core/Project.h"
#include "gpu/DeviceInfo.h"

#include <QByteArray>
#include <QMetaType>

#include <atomic>
#include <chrono>
#include <memory>

namespace montaz::diagnostics {

using MetricsClock = std::chrono::steady_clock;
using MetricsDuration = std::chrono::nanoseconds;

struct PreviewFrameIdentity {
    std::uint64_t revision = 0;
    std::uint64_t generation = 0;
    bool sourcePreview = false;
    core::TimeUs timeUs = -1;
    std::int64_t projectIndex = -1;
    QByteArray sourceId;
    QByteArray clipId;
    int sourceStreamIndex = -1;
    std::int64_t sourceIndex = -1;
    std::optional<std::int64_t> sourcePts;
};

struct PreviewPresentation {
    PreviewFrameIdentity frame;
    MetricsClock::time_point swappedAt;
    std::optional<MetricsDuration> requestToPresentation;
    std::uint64_t playbackSession = 0;
};

struct PreviewMetricsSnapshot {
    MetricsClock::time_point sampledAt;
    std::uint64_t presentedFrames = 0;
    std::uint64_t playbackPresentedFrames = 0;
    // Film korzysta z siatki projektu, Źródło z poznanych PTS.
    std::uint64_t expectedPlaybackFrames = 0;
    // Po przejściu celu lub zamknięciu pomiaru slot bez wymiany jest pominięty.
    // Późniejsza wymiana obrazu nadal zwiększa licznik prezentacji.
    std::uint64_t skippedPlaybackFrames = 0;
    // Ostatni oczekiwany obraz przed zamknięciem jego przedziału czasu.
    bool playbackFramePending = false;
    std::optional<PreviewPresentation> lastPresentation;
};

// Stan jednego odcinka odtwarzania. Wątek GUI wyznacza kolejne oczekiwane
// indeksy, a wątek renderujący potwierdza indeks w chwili frameSwapped.
class PlaybackFrameSlot {
public:
    [[nodiscard]] std::uint64_t session() const noexcept { return session_; }
    void presented(std::int64_t index) noexcept;

private:
    friend class PreviewMetrics;
    explicit PlaybackFrameSlot(std::uint64_t session, std::int64_t firstIndex) noexcept;
    std::uint64_t session_;
    std::atomic<std::uint64_t> slot_;
};

// API wątku GUI. Czas prezentacji pochodzi z wątku emitującego frameSwapped.
// Snapshoty można odejmować dla wybranego okna pomiarowego. Bez historii.
class PreviewMetrics {
public:
    [[nodiscard]] std::shared_ptr<PlaybackFrameSlot> beginPlayback(std::int64_t firstIndex);
    void expectThrough(std::int64_t index) noexcept;
    // Zamyka pomiar wraz z ostatnim oczekiwanym obrazem.
    void endPlayback() noexcept;
    void recordPresentation(PreviewPresentation presentation);
    [[nodiscard]] PreviewMetricsSnapshot snapshot(MetricsClock::time_point now = MetricsClock::now()) const;

private:
    PreviewMetricsSnapshot counts_;
    std::shared_ptr<PlaybackFrameSlot> playback_;
    std::uint64_t session_ = 0;
};

struct PreviewGpuDiagnostics {
    gpu::DeviceInfo device;
    gpu::Override overrideMode = gpu::Override::None;
    bool forceCpu = false;
    bool hardwareEligible = false;
    QString previewPath = QStringLiteral("CPU");
    gpu::Support effectiveRenderer = gpu::Support::Unchecked;
    gpu::Support effectiveDecoder = gpu::Support::Unchecked;
    gpu::Support adapterMatch = gpu::Support::Unchecked;
    QString reason;
};

[[nodiscard]] PreviewGpuDiagnostics previewGpuDecision(gpu::DeviceInfo device, bool forceCpu,
                                                        gpu::Override overrideMode);

enum class ExportVideoPath { PacketCopy, FullCpu, FullNvenc, FullD3D11Nvenc };

struct ExportWorkCounts {
    std::uint64_t videoEncoderCalls = 0;
    std::uint64_t audioEncoderCalls = 0;
    std::uint64_t videoCopiedPackets = 0;
    std::uint64_t audioCopiedPackets = 0;
};

struct ExportMetrics {
    // Całość od wejścia do RenderJob::run. Próba od utworzenia jej transakcji.
    // Obie wartości kończą się po zatwierdzeniu zweryfikowanego pliku.
    MetricsDuration totalElapsed{};
    MetricsDuration successfulAttemptElapsed{};
    ExportVideoPath videoPath = ExportVideoPath::FullCpu;
    bool audioCopied = false;
    core::Profile profile;
    ExportWorkCounts totalWork;
    ExportWorkCounts successfulAttempt;
    std::uint64_t copyRetries = 0;
    // Przyczyny zmiany trasy w Auto, w kolejności prób, także w próbie wycofanej.
    std::vector<std::string> encoderFallbackReasons;
    std::string ffmpegVersion;
    std::string qtVersion;
};

} // namespace montaz::diagnostics

Q_DECLARE_METATYPE(montaz::diagnostics::PreviewPresentation)
