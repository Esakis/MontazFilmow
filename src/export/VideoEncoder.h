#pragma once

#include "core/Project.h"
#include "export/OutputTransaction.h"
#include "export/VideoCodec.h"
#include "media/AvSupport.h"
#include "render/CpuFrame.h"

#include <functional>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string_view>

struct AVCodecContext;
struct AVPacket;
struct AVFrame;
struct AVBufferRef;

namespace montaz::core { class ProjectEvaluator; }

namespace montaz::exporting {

namespace detail {
class D3D11ExportUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class NvencEncodeError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct VideoTiming {
    int timescale;
    std::int64_t endTick;
};
}

// Synchroniczny koder obrazu. Pakiety trafiają do odbiorcy w kolejności DTS,
// w podstawie czasu context().time_base. Odbiorca może przejąć zawartość pakietu.
// Błędy są zgłaszane wyjątkami. Po błędzie należy porzucić przebieg.
class VideoEncoder {
public:
    using PacketSink = std::function<void(AVPacket&)>;

    explicit VideoEncoder(const core::Profile& profile);
    // Pełna siatka CFR od zera z końcem ostatniego obrazu w podanej skali MP4.
    VideoEncoder(const core::Profile& profile, detail::VideoTiming timing);
    [[nodiscard]] static VideoEncoder forProxy(const core::Profile& profile);
    [[nodiscard]] static std::unique_ptr<VideoEncoder> forHdr(const core::Profile& profile,
        detail::VideoTiming timing, core::HdrTransfer transfer);
    // frames musi wskazywać pulę AV_PIX_FMT_D3D11 z NV12 na adapterze kodera.
    [[nodiscard]] static std::unique_ptr<VideoEncoder> forD3D11(const core::Profile& profile,
        detail::VideoTiming timing, AVBufferRef& frames, VideoCodec codec = VideoCodec::H264);
    ~VideoEncoder();

    [[nodiscard]] const AVCodecContext& context() const noexcept;
    [[nodiscard]] std::string_view name() const noexcept;
    [[nodiscard]] std::string_view parameters() const noexcept;
    [[nodiscard]] std::uint64_t inputCalls() const noexcept;
    [[nodiscard]] std::uint64_t encodedFrames() const noexcept;
    // Pierwszy obraz ma PTS 0. Kolejne obrazy zaczynają się na siatce CFR.
    void encode(const render::CpuFrame& frame, const PacketSink& sink);
    void encodeHdr(AVFrame& frame, const PacketSink& sink);
    void encodeHardware(AVFrame& frame, const PacketSink& sink);
    // Przekazuje pozostałe pakiety, w tym przy wejściu złożonym z jednej klatki.
    void finish(const PacketSink& sink);

private:
    friend class EncoderFactory;
    struct ProxyEncoding {};
    VideoEncoder(const core::Profile& profile, ProxyEncoding);
    VideoEncoder(const core::Profile& profile, detail::VideoTiming timing, VideoCodec codec,
                 bool nvenc, AVBufferRef* frames = nullptr,
                 core::HdrTransfer transfer = core::HdrTransfer::None);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Pełnowymiarowy render CPU niezmiennej migawki projektu.
// Najwydajniejszy przy kolejnych rosnących indeksach. Luki daje jako czerń.
class ProjectVideoRenderer {
public:
    explicit ProjectVideoRenderer(const core::Project& project, std::stop_token stop = {});
    ProjectVideoRenderer(const core::ProjectEvaluator& project, const core::Profile& profile,
                         std::stop_token stop = {});
    ~ProjectVideoRenderer();

    [[nodiscard]] const core::Profile& profile() const noexcept;
    [[nodiscard]] std::int64_t frameCount() const noexcept;
    [[nodiscard]] render::CpuFrame renderFrame(std::int64_t index);
    [[nodiscard]] render::CpuFrame renderFrame(std::int64_t index, bool drawCaptions);
    [[nodiscard]] media::AvFrame renderHdrFrame(std::int64_t index, core::HdrTransfer transfer);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Pełny przebieg wideo T25. Wywołujący weryfikuje zamknięty plik roboczy,
// np. przez media::probe i VideoReader. Dopiero jego zgoda pozwala na commit.
// Wszystkie ścieżki źródeł są chronione automatycznie. W protectedPaths można
// przekazać m.in. plik projektu. Zwraca liczbę wyeksportowanych klatek.
[[nodiscard]] std::int64_t exportVideoOnly(
    const core::Project& project, const std::filesystem::path& target,
    const OutputTransaction::Verifier& verifier,
    std::span<const std::filesystem::path> protectedPaths = {},
    OutputOptions options = {}, std::stop_token stop = {});

} // namespace montaz::exporting
