#include "gpu/CompositePass.h"

#include "core/Evaluate.h"
#include "media/VideoReader.h"
#include "render/CaptionRaster.h"
#include "render/ColorOps.h"
#include "render/Geometry.h"

#include <d3d11_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace montaz::gpu {
namespace {

#include "compositeVertex.h"
#include "compositePixel.h"

using Microsoft::WRL::ComPtr;

void require(HRESULT result, const char* message)
{
    if (FAILED(result)) {
        throw detail::VideoDeviceError(message);
    }
}

struct alignas(16) Parameters {
    float geometry[4]{};
    float bounds[4]{};
    float rotation[4]{};
    float effects[4]{};
    float lumaWeights[4]{float(montaz::render::grayscaleWeights.red), float(montaz::render::grayscaleWeights.green),
                         float(montaz::render::grayscaleWeights.blue), 0};
    float correction[4]{1.f, 1.f, 1.f, -1.f};
};
static_assert(sizeof(Parameters) == 6 * 16);

struct CaptionKey {
    std::string text;
    core::CaptionStyle style;
};

D3D11_TEXTURE2D_DESC textureDesc(QSize size, DXGI_FORMAT format, UINT bindings)
{
    if (size.isEmpty() || size.width() > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || size.height() > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || std::uint64_t(size.width()) * size.height() > media::detail::previewFrameBudgetBytes / 16) {
        throw std::invalid_argument("Rozmiar tekstury kompozycji D3D11 jest nieprawidłowy.");
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(size.width());
    desc.Height = UINT(size.height());
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = bindings;
    return desc;
}

std::shared_ptr<ID3D11Texture2D> share(ComPtr<ID3D11Texture2D> texture)
{
    if (!texture) {
        return {};
    }
    return {texture.Detach(), [](ID3D11Texture2D* value) { value->Release(); }};
}

} // namespace

struct CompositePass::State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID3D11DeviceContext> commands;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11ShaderResourceView> captionView;
    QSize captionSize;
    std::vector<CaptionKey> captionKey;
    CompositeCounters counts;

    void initialize()
    {
        if (sampler) {
            return;
        }
        if (!device || (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)) {
            throw detail::VideoDeviceError("Kompozycja wymaga współdzielonego urządzenia D3D11.");
        }
        device->GetImmediateContext(immediate.ReleaseAndGetAddressOf());
        ComPtr<ID3D11Multithread> protection;
        require(immediate.As(&protection), "Brak ochrony wielowątkowej urządzenia D3D11.");
        protection->SetMultithreadProtected(TRUE);
        require(device->CreateDeferredContext(0, commands.ReleaseAndGetAddressOf()),
                "Nie można utworzyć kolejki kompozycji D3D11.");

        require(device->CreateVertexShader(compositeVertexBytecode, sizeof(compositeVertexBytecode), nullptr,
                                            vertex.ReleaseAndGetAddressOf()),
                "Nie można utworzyć shadera wierzchołków kompozycji D3D11.");
        require(device->CreatePixelShader(compositePixelBytecode, sizeof(compositePixelBytecode), nullptr,
                                           pixel.ReleaseAndGetAddressOf()),
                "Nie można utworzyć shadera pikseli kompozycji D3D11.");

        D3D11_SAMPLER_DESC sampling{};
        sampling.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampling.MaxAnisotropy = 1;
        sampling.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampling.MaxLOD = D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&sampling, sampler.ReleaseAndGetAddressOf()),
                "Nie można utworzyć próbnika obrazu D3D11.");
    }

    ComPtr<ID3D11Texture2D> upload(QSize size, const void* pixels, UINT stride)
    {
        auto desc = textureDesc(size, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE);
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        const D3D11_SUBRESOURCE_DATA data{pixels, stride, 0};
        ComPtr<ID3D11Texture2D> texture;
        require(device->CreateTexture2D(&desc, &data, &texture),
                "Nie można przesłać tekstury kompozycji do GPU.");
        return texture;
    }

    ID3D11ShaderResourceView* prepareCaptions(QSize canvas, const std::vector<core::Cue>& captions)
    {
        if (captions.empty()) {
            return nullptr;
        }
        const auto matches = [](const CaptionKey& key, const core::Cue& cue) {
            return key.text == cue.text && key.style == cue.style;
        };
        if (captionSize == canvas && std::ranges::equal(captionKey, captions, matches)) {
            return captionView.Get();
        }

        std::vector<CaptionKey> key;
        key.reserve(captions.size());
        for (const auto& cue : captions) {
            key.push_back({cue.text, cue.style});
        }
        const auto layer = montaz::render::rasterizeCaptions(canvas, captions);
        ComPtr<ID3D11ShaderResourceView> view;
        if (!layer.isNull()) {
            const auto texture = upload(canvas, layer.constBits(), UINT(layer.bytesPerLine()));
            ++counts.captionUploads;
            counts.captionUploadBytes += std::uint64_t(layer.sizeInBytes());
            require(device->CreateShaderResourceView(texture.Get(), nullptr, &view),
                    "Nie można utworzyć widoku tekstury napisów D3D11.");
        }
        captionView = std::move(view);
        captionKey = std::move(key);
        captionSize = canvas;
        return captionView.Get();
    }

    VideoSurface draw(const core::FramePlan& plan, const VideoSurface& input, int sarNum, int sarDen,
                      bool sceneOutputRequired)
    {
        const QSize canvas(plan.profile.width, plan.profile.height);
        auto desc = textureDesc(canvas, DXGI_FORMAT_B8G8R8A8_UNORM,
                                D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        initialize();
        Parameters data;
        ComPtr<ID3D11ShaderResourceView> imageView;
        if (plan.video && input.texture) {
            ComPtr<ID3D11Device> owner;
            input.texture->GetDevice(&owner);
            D3D11_TEXTURE2D_DESC source{};
            input.texture->GetDesc(&source);
            if (owner.Get() != device.Get() || input.size.isEmpty()
                || UINT(input.size.width()) != source.Width || UINT(input.size.height()) != source.Height
                || source.Format != DXGI_FORMAT_B8G8R8A8_UNORM || source.ArraySize != 1
                || source.SampleDesc.Count != 1) {
                throw std::invalid_argument("Kompozycja wymaga zgodnej tekstury BGRA D3D11.");
            }
            require(device->CreateShaderResourceView(input.texture.get(), nullptr, &imageView),
                    "Nie można utworzyć widoku obrazu D3D11.");
            const auto& video = *plan.video;
            const auto& stream = video.clip.stream;
            if (sarNum <= 0 || sarDen <= 0) {
                const bool valid = stream.sarNum > 0 && stream.sarDen > 0;
                sarNum = valid ? stream.sarNum : 1;
                sarDen = valid ? stream.sarDen : 1;
            }
            const auto geometry = montaz::render::frameGeometry(input.size.width(), input.size.height(),
                sarNum, sarDen, video.geometry.rotationDegrees, canvas.width(), canvas.height(),
                video.fitOverride.value_or(plan.profile.fit));
            data.geometry[0] = float(geometry.x + geometry.width / 2.0);
            data.geometry[1] = float(geometry.y + geometry.height / 2.0);
            data.geometry[2] = float(geometry.scaledWidth);
            data.geometry[3] = float(geometry.scaledHeight);
            data.bounds[0] = float(geometry.x);
            data.bounds[1] = float(geometry.y);
            data.bounds[2] = float(double(geometry.x) + geometry.width);
            data.bounds[3] = float(double(geometry.y) + geometry.height);
            data.rotation[0] = float(geometry.cosine);
            data.rotation[1] = float(geometry.sine);
            data.rotation[2] = 1;
            const auto& effects = video.effects;
            if (effects.isValid() && effects.hasActiveEffects()) {
                if (effects.hasLegacyAdjustments()) {
                    data.effects[0] = float(effects.effectiveGrayscaleIntensity());
                    data.effects[1] = float(effects.contrast);
                    data.effects[2] = float(effects.brightness);
                    data.effects[3] = 1;
                }
                if (effects.hasColorCorrection()) {
                    const auto gains = montaz::render::linearColorGains(effects);
                    data.correction[0] = float(gains.red);
                    data.correction[1] = float(gains.green);
                    data.correction[2] = float(gains.blue);
                    data.correction[3] = float(effects.saturation);
                }
            }
        }
        auto* ink = prepareCaptions(canvas, plan.captions);
        data.rotation[3] = ink ? 1.f : 0.f;

        ComPtr<ID3D11Texture2D> bgra;
        ComPtr<ID3D11Texture2D> rgba;
        ComPtr<ID3D11RenderTargetView> bgraTarget;
        ComPtr<ID3D11RenderTargetView> rgbaTarget;
        require(device->CreateTexture2D(&desc, nullptr, &bgra), "Nie można utworzyć wyniku BGRA D3D11.");
        require(device->CreateRenderTargetView(bgra.Get(), nullptr, &bgraTarget),
                "Nie można utworzyć celu kompozycji BGRA.");
        if (sceneOutputRequired) {
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            require(device->CreateTexture2D(&desc, nullptr, &rgba), "Nie można utworzyć wyniku RGBA dla Qt.");
            require(device->CreateRenderTargetView(rgba.Get(), nullptr, &rgbaTarget),
                    "Nie można utworzyć celu kompozycji RGBA.");
        }

        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(Parameters);
        buffer.Usage = D3D11_USAGE_IMMUTABLE;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const D3D11_SUBRESOURCE_DATA initial{&data, 0, 0};
        ComPtr<ID3D11Buffer> constants;
        require(device->CreateBuffer(&buffer, &initial, &constants),
                "Nie można zapisać parametrów kompozycji D3D11.");

        const D3D11_VIEWPORT viewport{0, 0, float(desc.Width), float(desc.Height), 0, 1};
        ID3D11RenderTargetView* targets[]{bgraTarget.Get(), rgbaTarget.Get()};
        ID3D11ShaderResourceView* views[]{imageView.Get(), ink};
        commands->RSSetViewports(1, &viewport);
        commands->OMSetRenderTargets(sceneOutputRequired ? 2 : 1, targets, nullptr);
        commands->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->VSSetShader(vertex.Get(), nullptr, 0);
        commands->PSSetShader(pixel.Get(), nullptr, 0);
        commands->PSSetShaderResources(0, 2, views);
        commands->PSSetSamplers(0, 1, sampler.GetAddressOf());
        commands->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
        commands->Draw(3, 0);
        ComPtr<ID3D11CommandList> list;
        require(commands->FinishCommandList(FALSE, &list), "Nie można zamknąć poleceń kompozycji D3D11.");
        immediate->ExecuteCommandList(list.Get(), TRUE);
        require(device->GetDeviceRemovedReason(), "Utracono urządzenie D3D11 podczas kompozycji.");
        ++counts.submittedFrames;
        return {share(std::move(bgra)), canvas, share(std::move(rgba))};
    }
};

CompositePass::CompositePass(ID3D11Device* device) : state_(std::make_unique<State>())
{
    state_->device = device;
}

CompositePass::~CompositePass() = default;

VideoSurface CompositePass::render(const core::FramePlan& plan, const VideoSurface& input,
    int sarNum, int sarDen, QString& error)
{
    return renderImpl(plan, input, sarNum, sarDen, true, error);
}

VideoSurface CompositePass::renderForExport(const core::FramePlan& plan, const VideoSurface& input,
    int sarNum, int sarDen, QString& error)
{
    return renderImpl(plan, input, sarNum, sarDen, false, error);
}

VideoSurface CompositePass::renderImpl(const core::FramePlan& plan, const VideoSurface& input,
    int sarNum, int sarDen, bool sceneOutputRequired, QString& error)
{
    error.clear();
    hardwareFailure_ = false;
    const auto started = std::chrono::steady_clock::now();
    try {
        if ((plan.video && (plan.video->requiresTransformComposition() || plan.video->effects.hasActiveLut()))
            || plan.transition || plan.videoLayers[0] || plan.videoLayers[1] || plan.hasBackgroundRemoval()) {
            throw std::invalid_argument("Plan klatki wymaga kompozycji CPU.");
        }
        auto result = state_->draw(plan, input, sarNum, sarDen, sceneOutputRequired);
        state_->counts.submissionTime += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started);
        return result;
    } catch (const std::logic_error& failure) {
        error = QString::fromUtf8(failure.what());
    } catch (const std::runtime_error& failure) {
        hardwareFailure_ = dynamic_cast<const detail::VideoDeviceError*>(&failure) != nullptr;
        error = QString::fromUtf8(failure.what());
    }
    return {};
}

VideoSurface CompositePass::renderRgb(const core::FramePlan& plan, const montaz::render::CpuFrame& input,
    int sarNum, int sarDen, QString& error)
{
    try {
        const QSize size(input.width, input.height);
        if (!plan.video || plan.hasBackgroundRemoval()) {
            return render(plan, {}, sarNum, sarDen, error);
        }
        if (size.isEmpty() || input.stride <= 0 || std::int64_t(input.width) * 4 > input.stride
            || std::uint64_t(input.stride) * input.height > input.pixels.size()) {
            throw std::invalid_argument("Nieprawidłowy bufor BGRA klatki wejściowej.");
        }
        state_->initialize();
        auto texture = state_->upload(size, input.pixels.data(), UINT(input.stride));
        ++state_->counts.rgbUploads;
        return render(plan, {share(std::move(texture)), size, {}}, sarNum, sarDen, error);
    } catch (const std::logic_error& failure) {
        error = QString::fromUtf8(failure.what());
    } catch (const std::runtime_error& failure) {
        error = QString::fromUtf8(failure.what());
    }
    return {};
}

QImage CompositePass::readback(const VideoSurface& output)
{
    auto image = readVideoSurface(output);
    if (!image.isNull()) {
        ++state_->counts.fullReadbacks;
    }
    return image;
}

CompositeCounters CompositePass::counters() const noexcept
{
    return state_->counts;
}

} // namespace montaz::gpu
