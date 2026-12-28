#pragma once

#include "gpu/VideoSurface.h"

struct AVBufferRef;

namespace montaz::gpu {

// Urządzenie NVIDIA i pula samodzielnych tekstur NV12. Całość należy do
// jednego wątku eksportu. Powierzchnia wyjściowa jest gotowa dla NVENC.
class EncoderSurface {
public:
    explicit EncoderSurface(QSize size);
    // Auto wybiera wyłącznie sprzętowy adapter z pomiaru T62.
    EncoderSurface(QSize size, bool measuredAdapterOnly);
    ~EncoderSurface();

    [[nodiscard]] ID3D11Device* device() const noexcept;
    [[nodiscard]] std::uint64_t adapterLuid() const noexcept;
    [[nodiscard]] AVBufferRef& frames() const noexcept;
    [[nodiscard]] media::AvFrame convert(const VideoSurface& input, std::stop_token stop = {});
    [[nodiscard]] std::uint64_t writes() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace montaz::gpu
