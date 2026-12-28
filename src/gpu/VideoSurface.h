#pragma once

#include "gpu/D3D11Reader.h"

#include <QSize>
#include <QString>
#include <QImage>

#include <memory>
#include <stdexcept>

class QQuickWindow;
class QSGTexture;

namespace montaz::gpu {

namespace detail {
class VideoDeviceError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
}

// Obraz BGRA oraz wersja RGBA dla sceny Qt, na tym samym urządzeniu.
// Tekstura RGBA musi przeżyć opakowanie QSGTexture utworzone przez fromNative().
struct VideoSurface {
    std::shared_ptr<ID3D11Texture2D> texture;
    QSize size;
    std::shared_ptr<ID3D11Texture2D> sceneTexture;
};

struct VideoSurfaceCounters {
    std::uint64_t presentedSurfaces = 0;
    std::uint64_t fullReadbacks = 0;
};

// Wywołanie na wątku sceny z aktywnym urządzeniem D3D11.
[[nodiscard]] QSGTexture* importVideoSurface(const VideoSurface& surface, QQuickWindow& window);
// Jawny odczyt dla odbiorcy API QImage, poza normalnym torem wyświetlania.
[[nodiscard]] QImage readVideoSurface(const VideoSurface& surface);

// Używany na jednym wątku. Zachowuje najwyżej jedną teksturę staging aktywnego urządzenia.
class VideoSurfaceReadback {
public:
    [[nodiscard]] QImage read(const VideoSurface& surface, ID3D11Device* activeDevice);
    void reset() noexcept { staging_.reset(); }

private:
    struct ReleaseTexture {
        void operator()(ID3D11Texture2D* texture) const noexcept;
    };
    std::unique_ptr<ID3D11Texture2D, ReleaseTexture> staging_;
};

} // namespace montaz::gpu
