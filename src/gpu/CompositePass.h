#pragma once

#include "gpu/VideoSurface.h"
#include "render/CpuFrame.h"

#include <chrono>

namespace montaz::gpu {

struct CompositeCounters {
    std::uint64_t submittedFrames = 0;
    std::uint64_t captionUploads = 0;
    std::uint64_t captionUploadBytes = 0;
    std::uint64_t rgbUploads = 0;
    std::uint64_t fullReadbacks = 0;
    // Pomiar na wątku wywołującym, do przekazania poleceń D3D11.
    std::chrono::nanoseconds submissionTime{};
};

// Jedna instancja na wątek roboczy. Wyniki można przekazać wątkowi sceny Qt.
class CompositePass {
public:
    explicit CompositePass(ID3D11Device* device);
    ~CompositePass();

    // Geometria i efekty z planu. Pusta tekstura wejściowa oznacza czarne tło.
    [[nodiscard]] VideoSurface render(const core::FramePlan& plan, const VideoSurface& input,
        int sarNum, int sarDen, QString& error);
    [[nodiscard]] VideoSurface renderForExport(const core::FramePlan& plan,
        const VideoSurface& input, int sarNum, int sarDen, QString& error);
    // Wspólny bufor BGRA dla prób CPU/GPU, z nieprzezroczystym obrazem RGB.
    [[nodiscard]] VideoSurface renderRgb(const core::FramePlan& plan,
        const montaz::render::CpuFrame& input, int sarNum, int sarDen, QString& error);
    [[nodiscard]] QImage readback(const VideoSurface& output);
    // Łącznie od utworzenia instancji, odczyt na jej wątku właściciela.
    [[nodiscard]] CompositeCounters counters() const noexcept;
    [[nodiscard]] bool hardwareFailure() const noexcept { return hardwareFailure_; }

private:
    [[nodiscard]] VideoSurface renderImpl(const core::FramePlan& plan, const VideoSurface& input,
        int sarNum, int sarDen, bool sceneOutputRequired, QString& error);
    struct State;
    std::unique_ptr<State> state_;
    bool hardwareFailure_ = false;
};

} // namespace montaz::gpu
