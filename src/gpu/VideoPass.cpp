#include "gpu/VideoPass.h"

#include <d3d11_4.h>
#include <wrl/client.h>

#include <cstring>
#include <stdexcept>
#include <utility>

namespace montaz::gpu {
namespace {

#include "videoVertex.h"
#include "videoOutputs.h"
#include "videoPixel.h"

using Microsoft::WRL::ComPtr;

void require(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw detail::VideoDeviceError(operation);
    }
}

struct alignas(16) Parameters {
    float levels[4];
    float matrix[4];
    float geometry[4];
    float rotation[4];
    float dimensions[4];
    float bounds[4];
};

} // namespace

struct VideoPass::State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID3D11DeviceContext> commands;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11PixelShader> rgbPixel;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Texture2D> planes;
    ComPtr<ID3D11ShaderResourceView1> y;
    ComPtr<ID3D11ShaderResourceView1> uv;
    UINT width = 0;
    UINT height = 0;

    void initialize()
    {
        if (constants) {
            return;
        }
        if (!device || (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)) {
            throw detail::VideoDeviceError("Urządzenie Qt nie obsługuje współdzielenia z dekoderem D3D11.");
        }
        device->GetImmediateContext(immediate.ReleaseAndGetAddressOf());
        ComPtr<ID3D11Multithread> protection;
        require(immediate.As(&protection), "Brak ochrony wielowątkowej urządzenia D3D11.");
        protection->SetMultithreadProtected(TRUE);
        require(device->CreateDeferredContext(0, commands.ReleaseAndGetAddressOf()),
                "Nie można utworzyć kolejki konwersji D3D11.");

        require(device->CreateVertexShader(videoVertexBytecode, sizeof(videoVertexBytecode), nullptr,
                                            vertex.ReleaseAndGetAddressOf()),
                "Nie można utworzyć shadera wierzchołków D3D11.");
        require(device->CreatePixelShader(videoOutputsBytecode, sizeof(videoOutputsBytecode), nullptr,
                                           pixel.ReleaseAndGetAddressOf()),
                "Nie można utworzyć shadera pikseli D3D11.");
        require(device->CreatePixelShader(videoPixelBytecode, sizeof(videoPixelBytecode), nullptr,
                                           rgbPixel.ReleaseAndGetAddressOf()),
                "Nie można utworzyć shadera pośredniej tekstury RGB.");
        D3D11_SAMPLER_DESC sampling{};
        sampling.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampling.MaxAnisotropy = 1;
        sampling.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampling.MaxLOD = D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&sampling, sampler.ReleaseAndGetAddressOf()),
                "Nie można utworzyć próbnika NV12.");
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(Parameters);
        buffer.Usage = D3D11_USAGE_DYNAMIC;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        require(device->CreateBuffer(&buffer, nullptr, &constants),
                "Nie można utworzyć bufora parametrów konwersji NV12.");
    }

    void preparePlanes(const D3D11_TEXTURE2D_DESC& source)
    {
        if (width == source.Width && height == source.Height) {
            return;
        }
        ComPtr<ID3D11Device3> planeDevice;
        require(device.As(&planeDevice), "Urządzenie D3D11 nie obsługuje widoków płaszczyzn NV12.");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = source.Width;
        desc.Height = source.Height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        require(device->CreateTexture2D(&desc, nullptr, &texture),
                "Nie można utworzyć tekstury roboczej NV12.");
        D3D11_SHADER_RESOURCE_VIEW_DESC1 view{};
        view.Format = DXGI_FORMAT_R8_UNORM;
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView1> yView;
        ComPtr<ID3D11ShaderResourceView1> uvView;
        require(planeDevice->CreateShaderResourceView1(texture.Get(), &view, &yView),
                "Nie można utworzyć widoku jasności NV12.");
        view.Format = DXGI_FORMAT_R8G8_UNORM;
        view.Texture2D.PlaneSlice = 1;
        require(planeDevice->CreateShaderResourceView1(texture.Get(), &view, &uvView),
                "Nie można utworzyć widoku chrominancji NV12.");
        planes = std::move(texture);
        y = std::move(yView);
        uv = std::move(uvView);
        width = desc.Width;
        height = desc.Height;
    }
};

VideoPass::VideoPass(ID3D11Device* device) : state_(std::make_unique<State>())
{
    state_->device = device;
}

VideoPass::~VideoPass() = default;

VideoSurface VideoPass::convert(const D3D11Surface& input, QSize canvas,
    const render::FrameGeometry& geometry, AVColorSpace matrix, AVColorRange range, QString& error)
{
    return convertImpl(input, canvas, geometry, matrix, range, true, error);
}

VideoSurface VideoPass::convertRgb(const D3D11Surface& input, AVColorSpace matrix,
    AVColorRange range, QString& error)
{
    const int width = input.frame ? input.frame->width : 0;
    const int height = input.frame ? input.frame->height : 0;
    const render::FrameGeometry geometry{0, 0, width, height, double(width), double(height), 0, 1, 0};
    return convertImpl(input, {width, height}, geometry, matrix, range, false, error);
}

VideoSurface VideoPass::convertImpl(const D3D11Surface& input, QSize canvas,
    const render::FrameGeometry& geometry, AVColorSpace matrix, AVColorRange range,
    bool sceneOutputRequired, QString& error)
{
    error.clear();
    hardwareFailure_ = false;
    auto& state = *state_;
    try {
        if (!input.frame || !input.texture || canvas.isEmpty()
            || geometry.scaledWidth <= 0 || geometry.scaledHeight <= 0) {
            throw std::runtime_error("Nieprawidłowa powierzchnia lub geometria obrazu D3D11.");
        }
        D3D11_TEXTURE2D_DESC source{};
        input.texture->GetDesc(&source);
        ComPtr<ID3D11Device> owner;
        input.texture->GetDevice(&owner);
        if (owner.Get() != state.device.Get() || source.Format != DXGI_FORMAT_NV12
            || source.SampleDesc.Count != 1 || input.arraySlice >= source.ArraySize
            || input.frame->width <= 0 || input.frame->height <= 0
            || UINT(input.frame->width) > source.Width || UINT(input.frame->height) > source.Height) {
            throw detail::VideoDeviceError("Konwersja D3D11 wymaga powierzchni NV12 na tym samym urządzeniu.");
        }
        if (matrix != AVCOL_SPC_BT709 && matrix != AVCOL_SPC_SMPTE170M && matrix != AVCOL_SPC_BT470BG) {
            throw std::runtime_error("Konwersja D3D11 nie obsługuje macierzy barw tej klatki.");
        }
        const bool full = range == AVCOL_RANGE_JPEG;
        const bool hd = matrix == AVCOL_SPC_BT709;
        const Parameters data{
            {full ? 0.f : 16.f / 255, full ? 1.f : 255.f / 219, 128.f / 255, full ? 1.f : 255.f / 224},
            {hd ? 1.5748f : 1.402f, hd ? -0.187324f : -0.344136f,
             hd ? -0.468124f : -0.714136f, hd ? 1.8556f : 1.772f},
            {float(geometry.x + geometry.width / 2.0), float(geometry.y + geometry.height / 2.0),
             float(geometry.scaledWidth), float(geometry.scaledHeight)},
            {float(geometry.cosine), float(geometry.sine), 0, 0},
            {float(input.frame->width), float(input.frame->height), float(source.Width), float(source.Height)},
            {float(geometry.x), float(geometry.y), float(double(geometry.x) + geometry.width),
             float(double(geometry.y) + geometry.height)}
        };
        state.initialize();
        state.preparePlanes(source);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(canvas.width());
        desc.Height = UINT(canvas.height());
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> output;
        ComPtr<ID3D11RenderTargetView> target;
        require(state.device->CreateTexture2D(&desc, nullptr, &output),
                "Nie można utworzyć tekstury BGRA podglądu.");
        require(state.device->CreateRenderTargetView(output.Get(), nullptr, &target),
                "Nie można utworzyć celu renderowania BGRA.");
        ComPtr<ID3D11Texture2D> sceneOutput;
        ComPtr<ID3D11RenderTargetView> sceneTarget;
        if (sceneOutputRequired) {
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            require(state.device->CreateTexture2D(&desc, nullptr, &sceneOutput),
                    "Nie można utworzyć tekstury RGBA dla sceny Qt.");
            require(state.device->CreateRenderTargetView(sceneOutput.Get(), nullptr, &sceneTarget),
                    "Nie można utworzyć celu renderowania RGBA.");
        }

        auto& commands = *state.commands.Get();
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(commands.Map(state.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
                "Nie można zapisać parametrów konwersji NV12.");
        std::memcpy(mapped.pData, &data, sizeof(data));
        commands.Unmap(state.constants.Get(), 0);
        // Tekstury z tablic dekodera nie muszą dopuszczać SRV. Kopia pozostaje na GPU.
        commands.CopySubresourceRegion(state.planes.Get(), 0, 0, 0, 0, input.texture,
            D3D11CalcSubresource(0, input.arraySlice, source.MipLevels), nullptr);
        const D3D11_VIEWPORT viewport{0, 0, float(desc.Width), float(desc.Height), 0, 1};
        ID3D11ShaderResourceView* views[]{state.y.Get(), state.uv.Get()};
        commands.RSSetViewports(1, &viewport);
        ID3D11RenderTargetView* targets[]{target.Get(), sceneTarget.Get()};
        commands.OMSetRenderTargets(sceneOutputRequired ? 2 : 1, targets, nullptr);
        commands.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands.VSSetShader(state.vertex.Get(), nullptr, 0);
        commands.PSSetShader(sceneOutputRequired ? state.pixel.Get() : state.rgbPixel.Get(), nullptr, 0);
        commands.PSSetShaderResources(0, 2, views);
        commands.PSSetSamplers(0, 1, state.sampler.GetAddressOf());
        commands.PSSetConstantBuffers(0, 1, state.constants.GetAddressOf());
        commands.Draw(3, 0);
        ComPtr<ID3D11CommandList> list;
        require(commands.FinishCommandList(FALSE, &list), "Nie można zamknąć poleceń konwersji NV12.");
        // Execute zachowuje stan Qt. Wspólna kolejka porządkuje zapis dekodera,
        // kopię, konwersję i próbkowanie przez scenę bez oczekiwania CPU.
        state.immediate->ExecuteCommandList(list.Get(), TRUE);
        require(state.device->GetDeviceRemovedReason(), "Utracono urządzenie D3D11 podczas konwersji.");
        const auto release = [](ID3D11Texture2D* texture) { texture->Release(); };
        return {std::shared_ptr<ID3D11Texture2D>(output.Detach(), release), canvas,
                sceneOutput ? std::shared_ptr<ID3D11Texture2D>(sceneOutput.Detach(), release)
                            : std::shared_ptr<ID3D11Texture2D>{}};
    } catch (const std::runtime_error& failure) {
        hardwareFailure_ = dynamic_cast<const detail::VideoDeviceError*>(&failure) != nullptr;
        error = QString::fromUtf8(failure.what());
        return {};
    }
}

} // namespace montaz::gpu
