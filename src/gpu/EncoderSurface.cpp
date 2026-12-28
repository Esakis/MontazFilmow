#include "gpu/EncoderSurface.h"

#include "diagnostics/GpuExportTrace.h"

#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <chrono>
#include <thread>

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

namespace montaz::gpu {
namespace {

using Trace = diagnostics::GpuExportTrace;

using Microsoft::WRL::ComPtr;

void checkD3D(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(std::string(operation) + " (HRESULT "
            + std::to_string(static_cast<std::uint32_t>(result)) + ").");
    }
}

void checkAv(int result, const char* operation)
{
    if (result < 0) {
        throw std::runtime_error(media::avError(operation, result));
    }
}

void checkCancellation(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano eksport filmu.");
    }
}

struct BufferDeleter {
    void operator()(AVBufferRef* buffer) const noexcept { av_buffer_unref(&buffer); }
};

using Buffer = std::unique_ptr<AVBufferRef, BufferDeleter>;
constexpr auto rgbSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
constexpr auto yuvSpace = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;

} // namespace

struct EncoderSurface::State {
    State(QSize size, bool measuredAdapterOnly) : size(size)
    {
        if (size.isEmpty() || size.width() % 2 || size.height() % 2) {
            throw std::invalid_argument("Powierzchnia NV12 wymaga dodatnich, parzystych wymiarów.");
        }
        ComPtr<IDXGIFactory1> factory;
        checkD3D(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())),
                 "Utworzenie fabryki adapterów DXGI");
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> adapter;
            const auto status = factory->EnumAdapters1(index, &adapter);
            if (status == DXGI_ERROR_NOT_FOUND) {
                if (measuredAdapterOnly) {
                    throw std::runtime_error("Auto D3D11/NVENC wymaga sprzętowej karty RTX 4070 (DXGI 10de:2786).");
                }
                throw std::runtime_error("Nie znaleziono sprzętowego adaptera NVIDIA dla eksportu D3D11.");
            }
            checkD3D(status, "Odczyt adaptera DXGI");
            DXGI_ADAPTER_DESC1 desc{};
            checkD3D(adapter->GetDesc1(&desc), "Odczyt właściwości adaptera DXGI");
            if (desc.VendorId != 0x10de || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                || (measuredAdapterOnly && desc.DeviceId != 0x2786)) {
                continue;
            }
            checkD3D(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &immediate),
                "Utworzenie urządzenia eksportu D3D11 na adapterze NVIDIA");
            luid = (std::uint64_t(static_cast<std::uint32_t>(desc.AdapterLuid.HighPart)) << 32)
                | desc.AdapterLuid.LowPart;
            break;
        }
        ComPtr<ID3D11Multithread> threading;
        checkD3D(immediate.As(&threading), "Pobranie ochrony wielowątkowej urządzenia eksportu D3D11");
        threading->SetMultithreadProtected(TRUE);
        checkD3D(device.As(&videoDevice), "Pobranie interfejsu urządzenia wideo D3D11");
        checkD3D(immediate.As(&videoContext), "Pobranie kontekstu konwersji koloru D3D11.1");

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputFrameRate = content.OutputFrameRate = {1, 1};
        content.InputWidth = content.OutputWidth = UINT(size.width());
        content.InputHeight = content.OutputHeight = UINT(size.height());
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        ComPtr<ID3D11VideoProcessorEnumerator> baseEnumerator;
        checkD3D(videoDevice->CreateVideoProcessorEnumerator(&content, &baseEnumerator),
                 "Utworzenie konfiguracji procesora wideo D3D11");
        checkD3D(baseEnumerator.As(&enumerator), "Pobranie interfejsu formatów koloru D3D11.1");
        BOOL supported = FALSE;
        checkD3D(enumerator->CheckVideoProcessorFormatConversion(DXGI_FORMAT_B8G8R8A8_UNORM, rgbSpace,
            DXGI_FORMAT_NV12, yuvSpace, &supported), "Sprawdzenie konwersji BGRA do NV12 Rec.709");
        if (!supported) {
            throw std::runtime_error("Sterownik D3D11 nie obsługuje konwersji BGRA do ograniczonego NV12 Rec.709.");
        }
        checkD3D(videoDevice->CreateVideoProcessor(enumerator.Get(), 0, &processor),
                 "Utworzenie procesora wideo D3D11");
        videoContext->VideoProcessorSetStreamFrameFormat(processor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
        videoContext->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, rgbSpace);
        videoContext->VideoProcessorSetOutputColorSpace1(processor.Get(), yuvSpace);
        const RECT bounds{0, 0, size.width(), size.height()};
        videoContext->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &bounds);
        videoContext->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &bounds);
        videoContext->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &bounds);

        const D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
        checkD3D(device->CreateQuery(&query, &completed), "Utworzenie znacznika synchronizacji D3D11");
        Buffer hardware(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA));
        if (!hardware) {
            checkAv(AVERROR(ENOMEM), "Przydzielanie kontekstu eksportu D3D11VA");
        }
        auto* context = reinterpret_cast<AVHWDeviceContext*>(hardware->data);
        auto* native = static_cast<AVD3D11VADeviceContext*>(context->hwctx);
        native->device = device.Get();
        native->device->AddRef();
        checkAv(av_hwdevice_ctx_init(hardware.get()), "Inicjalizacja urządzenia eksportu D3D11VA");
        pool.reset(av_hwframe_ctx_alloc(hardware.get()));
        if (!pool) {
            checkAv(AVERROR(ENOMEM), "Przydzielanie puli powierzchni NVENC");
        }
        auto* frames = reinterpret_cast<AVHWFramesContext*>(pool->data);
        frames->format = AV_PIX_FMT_D3D11;
        frames->sw_format = AV_PIX_FMT_NV12;
        frames->width = size.width();
        frames->height = size.height();
        // Dynamiczna pula daje oddzielną teksturę dla każdej powierzchni w użyciu.
        auto* nativeFrames = static_cast<AVD3D11VAFramesContext*>(frames->hwctx);
        nativeFrames->BindFlags = D3D11_BIND_RENDER_TARGET;
        checkAv(av_hwframe_ctx_init(pool.get()), "Inicjalizacja puli tekstur NV12 dla NVENC");
    }

    void wait(std::stop_token stop)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        immediate->End(completed.Get());
        std::int64_t polls = 0;
        BOOL ready = FALSE;
        HRESULT status;
        HRESULT deviceStatus;
        do {
            checkCancellation(stop);
            ready = FALSE;
            // Allow GetData to submit pending commands, including the NV12 conversion.
            status = immediate->GetData(completed.Get(), &ready, sizeof(ready), 0);
            ++polls;
            deviceStatus = device->GetDeviceRemovedReason();
            if (FAILED(status) || FAILED(deviceStatus) || (status == S_OK && ready)) {
                break;
            }
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        Trace::value("wait.GetData.polls", polls);
        Trace::value("wait.GetData.status", status);
        Trace::value("wait.GetDeviceRemovedReason.status", deviceStatus);
        checkD3D(status, "Oczekiwanie na powierzchnię NVENC");
        checkD3D(deviceStatus, "Sprawdzenie urządzenia przed przekazaniem do NVENC");
        checkCancellation(stop);
        if (status != S_OK || !ready) {
            Trace::event("wait", "timeout");
            throw std::runtime_error("Upłynął czas oczekiwania na powierzchnię NV12 w D3D11.");
        }
    }

    QSize size;
    std::uint64_t luid = 0;
    std::uint64_t writes = 0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID3D11VideoDevice> videoDevice;
    ComPtr<ID3D11VideoContext1> videoContext;
    ComPtr<ID3D11VideoProcessorEnumerator1> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    ComPtr<ID3D11Query> completed;
    Buffer pool;
};

EncoderSurface::EncoderSurface(QSize size) : EncoderSurface(size, false) {}
EncoderSurface::EncoderSurface(QSize size, bool measuredAdapterOnly)
    : state_(std::make_unique<State>(size, measuredAdapterOnly)) {}
EncoderSurface::~EncoderSurface() = default;
ID3D11Device* EncoderSurface::device() const noexcept { return state_->device.Get(); }
std::uint64_t EncoderSurface::adapterLuid() const noexcept { return state_->luid; }
AVBufferRef& EncoderSurface::frames() const noexcept { return *state_->pool; }
std::uint64_t EncoderSurface::writes() const noexcept { return state_->writes; }

media::AvFrame EncoderSurface::convert(const VideoSurface& input, std::stop_token stop)
{
    checkCancellation(stop);
    auto& state = *state_;
    if (!input.texture || input.size != state.size) {
        throw std::invalid_argument("Rozmiar kompozycji D3D11 nie odpowiada powierzchni NV12.");
    }
    ComPtr<ID3D11Device> owner;
    input.texture->GetDevice(&owner);
    if (owner.Get() != device()) {
        throw std::invalid_argument("Kompozycja i powierzchnia NVENC wymagają tego samego urządzenia D3D11.");
    }
    auto frame = media::makeFrame();
    Trace::event("encoderPool.av_hwframe_get_buffer", "begin");
    const int allocated = av_hwframe_get_buffer(state.pool.get(), frame.get(), 0);
    Trace::value("encoderPool.av_hwframe_get_buffer.status", allocated);
    checkAv(allocated, "Przydzielanie klatki D3D11 dla NVENC");
    auto* texture = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
    if (!texture || frame->data[1]) {
        throw std::runtime_error("Pula NVENC nie zwróciła samodzielnej tekstury NV12.");
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{};
    inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> source;
    Trace::event("convert.CreateVideoProcessorInputView", "begin");
    const auto inputStatus = state.videoDevice->CreateVideoProcessorInputView(input.texture.get(),
        state.enumerator.Get(), &inputDesc, &source);
    Trace::value("convert.CreateVideoProcessorInputView.status", inputStatus);
    checkD3D(inputStatus, "Utworzenie widoku kompozycji dla konwersji do NV12");
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputDesc{};
    outputDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> target;
    Trace::event("convert.CreateVideoProcessorOutputView", "begin");
    const auto outputStatus = state.videoDevice->CreateVideoProcessorOutputView(texture,
        state.enumerator.Get(), &outputDesc, &target);
    Trace::value("convert.CreateVideoProcessorOutputView.status", outputStatus);
    checkD3D(outputStatus, "Utworzenie widoku powierzchni NV12 dla NVENC");
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = source.Get();
    Trace::event("convert.VideoProcessorBlt", "begin");
    const auto blitStatus = state.videoContext->VideoProcessorBlt(state.processor.Get(), target.Get(), 0, 1, &stream);
    Trace::value("convert.VideoProcessorBlt.status", blitStatus);
    checkD3D(blitStatus,
             "Konwersja kompozycji do NV12 Rec.709 dla NVENC");
    ++state.writes;
    Trace::event("wait", "begin");
    state.wait(stop);
    Trace::event("wait", "end");
    return frame;
}

} // namespace montaz::gpu
