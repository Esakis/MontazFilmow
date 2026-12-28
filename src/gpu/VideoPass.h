#pragma once

#include "gpu/VideoSurface.h"
#include "render/Geometry.h"

namespace montaz::gpu {

// Wejście do prób Terra i następnych przebiegów GPU. Wywołania convert()
// i destrukcja należą do jednego wątku. Polecenia trafiają do kolejki
// urządzenia Qt; wyjście może zostać przekazane wątkowi sceny.
class VideoPass {
public:
    explicit VideoPass(ID3D11Device* device);
    ~VideoPass();

    [[nodiscard]] VideoSurface convert(const D3D11Surface& input, QSize canvas,
        const render::FrameGeometry& geometry, AVColorSpace matrix, AVColorRange range,
        QString& error);

    // Wyjście RGB w rozmiarze źródła, do kolejnego przebiegu GPU.
    [[nodiscard]] VideoSurface convertRgb(const D3D11Surface& input, AVColorSpace matrix,
        AVColorRange range, QString& error);
    [[nodiscard]] bool hardwareFailure() const noexcept { return hardwareFailure_; }

private:
    [[nodiscard]] VideoSurface convertImpl(const D3D11Surface& input, QSize canvas,
        const render::FrameGeometry& geometry, AVColorSpace matrix, AVColorRange range,
        bool sceneOutputRequired, QString& error);
    struct State;
    std::unique_ptr<State> state_;
    bool hardwareFailure_ = false;
};

} // namespace montaz::gpu
