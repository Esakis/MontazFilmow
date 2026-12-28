#include "gpu/VideoSurface.h"

#include <QQuickWindow>
#include <QSGTexture>
#include <QtQuick/qsgtexture_platform.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstring>

namespace montaz::gpu {

QSGTexture* importVideoSurface(const VideoSurface& surface, QQuickWindow& window)
{
    auto* renderer = window.rendererInterface();
    if (!surface.sceneTexture || surface.size.isEmpty()
        || renderer->graphicsApi() != QSGRendererInterface::Direct3D11) {
        return nullptr;
    }
    // fromNative() w Qt 6.8.3 importuje teksturę jako RGBA8.
    D3D11_TEXTURE2D_DESC desc{};
    surface.sceneTexture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.Width != UINT(surface.size.width())
        || desc.Height != UINT(surface.size.height()) || desc.ArraySize != 1
        || desc.MipLevels != 1 || desc.SampleDesc.Count != 1
        || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
        return nullptr;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> owner;
    surface.sceneTexture->GetDevice(owner.GetAddressOf());
    if (owner.Get() != renderer->getResource(&window, QSGRendererInterface::DeviceResource)
        || FAILED(owner->GetDeviceRemovedReason())) {
        return nullptr;
    }
    return QNativeInterface::QSGD3D11Texture::fromNative(surface.sceneTexture.get(), &window, surface.size);
}

QImage readVideoSurface(const VideoSurface& surface)
{
    return VideoSurfaceReadback{}.read(surface, nullptr);
}

void VideoSurfaceReadback::ReleaseTexture::operator()(ID3D11Texture2D* texture) const noexcept
{
    texture->Release();
}

QImage VideoSurfaceReadback::read(const VideoSurface& surface, ID3D11Device* activeDevice)
{
    if (!surface.texture || surface.size.isEmpty()) {
        return {};
    }
    QImage image(surface.size, QImage::Format_RGB32);
    if (image.isNull()) {
        return {};
    }
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    surface.texture->GetDevice(&device);
    device->GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC desc{};
    surface.texture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.Width != UINT(image.width())
        || desc.Height != UINT(image.height())) {
        return {};
    }

    constexpr std::uint64_t maxCachedPixels = 4096ULL * 2304;
    const bool reusable = device.Get() == activeDevice && desc.MipLevels == 1 && desc.ArraySize == 1
        && desc.SampleDesc.Count == 1 && desc.SampleDesc.Quality == 0
        && std::uint64_t(desc.Width) * desc.Height <= maxCachedPixels;
    if (staging_) {
        D3D11_TEXTURE2D_DESC cached{};
        ComPtr<ID3D11Device> owner;
        staging_->GetDesc(&cached);
        staging_->GetDevice(&owner);
        if (!reusable || owner.Get() != device.Get() || cached.Width != desc.Width || cached.Height != desc.Height) {
            reset();
        }
    }
    if (reusable && FAILED(device->GetDeviceRemovedReason())) {
        reset();
        return {};
    }

    ComPtr<ID3D11Texture2D> temporary;
    auto* staging = staging_.get();
    if (!staging) {
        desc.BindFlags = desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &temporary))) {
            return {};
        }
        staging = temporary.Get();
    }
    context->CopyResource(staging, surface.texture.get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        reset();
        return {};
    }
    const auto* pixels = static_cast<const uchar*>(mapped.pData);
    for (int y = 0; y < image.height(); ++y) {
        std::memcpy(image.scanLine(y), pixels + std::size_t(y) * mapped.RowPitch, image.bytesPerLine());
    }
    context->Unmap(staging, 0);
    if (reusable && temporary) {
        staging_.reset(temporary.Detach());
    }
    return image;
}

} // namespace montaz::gpu
