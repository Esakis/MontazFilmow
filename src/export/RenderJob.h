#pragma once

#include "core/Project.h"
#include "diagnostics/Metrics.h"
#include "export/EncoderFactory.h"
#include "export/ExportPlanner.h"
#include "export/OutputTransaction.h"

#include <stop_token>

namespace montaz::core { class ProjectEvaluator; }

namespace montaz::exporting {

enum class RenderMode { FullCpu, Automatic, FullRender };

struct RenderSettings {
    RenderMode mode = RenderMode::FullCpu;
    // BurnIn wymaga QGuiApplication, gdy klatka zawiera tekst do narysowania.
    // SeparateSrt zapisuje plik .srt obok MP4. Każdy tryb zachowuje czas projektu.
    CaptionMode captions = CaptionMode::BurnIn;
    // Kontrolowana usterka znaczników po zapisaniu podanej liczby kopii.
    // Zero odrzuca pierwszy pakiet. Dotyczy wyłącznie zaakceptowanej kopii.
    std::optional<std::uint64_t> rejectCopyAfterPackets;
    // Automatic ocenia możliwość kopiowania, FullRender zawsze koduje.
    // FullCpu jest ścieżką wzorcową i wymaga Cpu. Auto w HEVC HDR też używa CPU.
    EncoderSettings encoder;
    OutputOptions srtOutputOptions;
    // Jawna próba GPU. Wymaga FullRender i Nvidia. Odmowa kończy zadanie błędem.
    bool tryD3D11Nvenc = false;
    // Wymaga VideoCodec::Hevc i jednolitego źródłowego transferu HDR na V1.
    bool preserveHdr = false;
};

struct RenderResult {
    core::PreciseTimeUs endTime;
    std::int64_t videoFrames;
    std::int64_t audioSamples; // Ramki stereo na osi projektu. Zero bez strumienia audio.
    ExportPlan plan; // Decyzje dla zatwierdzonego przebiegu.
    // Wywołania avcodec_send_frame z danymi, także z wycofanego przebiegu.
    std::uint64_t videoEncoderCalls = 0;
    std::uint64_t audioEncoderCalls = 0;
    // Pakiety przekazane muxerowi, łącznie z wycofanym przebiegiem.
    std::uint64_t videoCopiedPackets = 0;
    std::uint64_t audioCopiedPackets = 0;
    std::string fallbackReason;
    // Kolejność prób. Po sukcesie zwycięski plik roboczy ma nazwę outputPath.
    std::vector<std::filesystem::path> attemptPaths;
    std::filesystem::path outputPath;
    RenderMode mode = RenderMode::FullCpu; // Żądany tryb, wykonanie opisuje plan.
    EncoderReport videoEncoder; // Pusta nazwa oznacza skopiowany obraz.
    // Obecne wyłącznie w wyniku zwróconym po commit.
    std::optional<diagnostics::ExportMetrics> metrics;
    std::optional<std::filesystem::path> srtPath;
    VideoCodec videoCodec = VideoCodec::H264;
    core::HdrTransfer hdrTransfer = core::HdrTransfer::None;
};

// Zadanie posiada własną migawkę. run jest synchroniczne i należy je wywołać
// na wątku pracownika. Błąd lub anulowanie przed commit zgłasza wyjątek.
class RenderJob {
public:
    using Progress = std::function<void(int)>;
    // Decyzje dla bieżącej próby po analizie i po zmianie planu przy ponowieniu.
    // Wywołanie synchroniczne na wątku pracownika. Zatwierdzony plan zwraca run.
    using PlanChanged = std::function<void(const ExportPlan&, const std::string& fallbackReason)>;
    // Powiadomienie po otwarciu kodera w bieżącym przebiegu, przed pierwszą klatką.
    using EncoderChanged = std::function<void(const EncoderReport&)>;
    // Weryfikator wywoływany na zamkniętym, chronionym pliku roboczym.
    // Do jego otwarcia służą media::probe, VideoReader i AudioReader.
    using Verifier = std::function<bool(const std::filesystem::path&, const RenderResult&)>;

    explicit RenderJob(core::Project project);
    RenderJob(core::Project project, RenderSettings settings);

    // Wszystkie źródła są chronione automatycznie. W protectedPaths można
    // przekazać m.in. plik projektu. Weryfikator jest wymagany.
    // Postęp 0–99 może zgłosić anulowanie lub wyjątek. Powiadomienie 100
    // następuje po commit, a jego wyjątek nie zmienia udanego wyniku.
    [[nodiscard]] RenderResult run(
        const std::filesystem::path& target, const Verifier& verifier,
        std::span<const std::filesystem::path> protectedPaths = {},
        OutputOptions options = {}, std::stop_token stop = {}, const Progress& progress = {}) const;
    [[nodiscard]] RenderResult run(
        const std::filesystem::path& target, const Verifier& verifier,
        std::span<const std::filesystem::path> protectedPaths,
        OutputOptions options, std::stop_token stop, const Progress& progress,
        const PlanChanged& planChanged) const;
    [[nodiscard]] RenderResult run(
        const std::filesystem::path& target, const Verifier& verifier,
        std::span<const std::filesystem::path> protectedPaths,
        OutputOptions options, std::stop_token stop, const Progress& progress,
        const PlanChanged& planChanged, const EncoderChanged& encoderChanged) const;

private:
    core::Project project_;
    RenderSettings settings_;
    void renderAttempt(OutputTransaction& output, const core::ProjectEvaluator& project,
        RenderResult& result, std::stop_token stop, const Progress& progress,
        const EncoderChanged& encoderChanged, bool automaticD3D11,
        const std::string& gpuFallback, const EncoderSettings& encoderSettings) const;
};

} // namespace montaz::exporting
