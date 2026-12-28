#include "gpu/DeviceInfo.h"

#include "media/ProbeInput.h"

#include <QQuickWindow>
#include <QSGRendererInterface>

#include <initguid.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <dxva.h>

#include <chrono>
#include <utility>

namespace montaz::gpu {
namespace {

using Microsoft::WRL::ComPtr;

quint64 luidValue(LUID luid)
{
    return (quint64{static_cast<quint32>(luid.HighPart)} << 32) | luid.LowPart;
}

AdapterInfo adapterInfo(const DXGI_ADAPTER_DESC1& desc)
{
    return {QString::fromWCharArray(desc.Description), luidValue(desc.AdapterLuid),
            desc.VendorId, desc.DeviceId, bool(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)};
}

QString backendName(QSGRendererInterface::GraphicsApi api)
{
    using Api = QSGRendererInterface;
    switch (api) {
    case Api::Direct3D11: return QStringLiteral("Direct3D 11");
    case Api::Direct3D12: return QStringLiteral("Direct3D 12");
    case Api::Software: return QStringLiteral("Programowy");
    case Api::OpenGL: return QStringLiteral("OpenGL");
    case Api::OpenVG: return QStringLiteral("OpenVG");
    case Api::Vulkan: return QStringLiteral("Vulkan");
    case Api::Metal: return QStringLiteral("Metal");
    case Api::Null: return QStringLiteral("Pusty");
    default: return QStringLiteral("Nieznany");
    }
}

struct DecoderProfile {
    const GUID* guid = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

DecoderProfile decoderProfile(const AVCodecParameters& p)
{
    const bool eightBit = p.format == AV_PIX_FMT_YUV420P || p.format == AV_PIX_FMT_YUVJ420P
        || p.format == AV_PIX_FMT_NV12;
    const bool tenBit = p.format == AV_PIX_FMT_YUV420P10LE || p.format == AV_PIX_FMT_P010LE;
    switch (p.codec_id) {
    case AV_CODEC_ID_H264:
        if (eightBit && (p.profile == AV_PROFILE_H264_BASELINE
                         || p.profile == AV_PROFILE_H264_CONSTRAINED_BASELINE
                         || p.profile == AV_PROFILE_H264_MAIN || p.profile == AV_PROFILE_H264_HIGH)) {
            return {&D3D11_DECODER_PROFILE_H264_VLD_NOFGT, DXGI_FORMAT_NV12};
        }
        break;
    case AV_CODEC_ID_HEVC:
        if (eightBit && (p.profile == AV_PROFILE_HEVC_MAIN || p.profile == AV_PROFILE_HEVC_MAIN_10)) {
            return {&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN, DXGI_FORMAT_NV12};
        }
        if (tenBit && p.profile == AV_PROFILE_HEVC_MAIN_10) {
            return {&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10, DXGI_FORMAT_P010};
        }
        break;
    case AV_CODEC_ID_VP9:
        if (eightBit && p.profile == AV_PROFILE_VP9_0) {
            return {&D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0, DXGI_FORMAT_NV12};
        }
        if (tenBit && p.profile == AV_PROFILE_VP9_2) {
            return {&D3D11_DECODER_PROFILE_VP9_VLD_10BIT_PROFILE2, DXGI_FORMAT_P010};
        }
        break;
    case AV_CODEC_ID_AV1:
        if (p.profile == AV_PROFILE_AV1_MAIN && (eightBit || tenBit)) {
            return {&D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0, tenBit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12};
        }
        break;
    default: break;
    }
    return {};
}

bool hasD3d11Codec(const AVCodec* codec)
{
    if (!codec) {
        return false;
    }
    for (int i = 0; const auto* config = avcodec_get_hw_config(codec, i); ++i) {
        if (config->device_type == AV_HWDEVICE_TYPE_D3D11VA && config->pix_fmt == AV_PIX_FMT_D3D11
            && (config->methods & (AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX
                                   | AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX))) {
            return true;
        }
    }
    return false;
}

struct ProbeDeadline {
    const std::atomic_bool& cancelled;
    std::chrono::steady_clock::time_point deadline;

    static int interrupt(void* opaque)
    {
        const auto& state = *static_cast<const ProbeDeadline*>(opaque);
        return state.cancelled.load(std::memory_order_relaxed)
            || std::chrono::steady_clock::now() >= state.deadline;
    }
};

void inspectStream(DeviceInfo& result, IDXGIAdapter1& adapter, const StreamInput& stream,
                   const std::atomic_bool& cancelled)
{
    ProbeDeadline limit{cancelled, std::chrono::steady_clock::now() + std::chrono::seconds(2)};
    const auto path = stream.path.u8string();
    const auto input = media::detail::openProbedInput(
        std::string(path.begin(), path.end()), {&ProbeDeadline::interrupt, &limit}, true);
    if (cancelled.load(std::memory_order_relaxed)) {
        return;
    }
    if (stream.index < 0 || static_cast<unsigned>(stream.index) >= input->nb_streams
        || input->streams[stream.index]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) {
        result.decoderReason = QStringLiteral("Nie udało się wskazać strumienia obrazu w pliku.");
        return;
    }

    const auto& p = *input->streams[stream.index]->codecpar;
    result.codec = QString::fromLatin1(avcodec_get_name(p.codec_id));
    if (p.codec_id == AV_CODEC_ID_NONE) {
        result.decoderReason = QStringLiteral("Nie rozpoznano kodeka strumienia.");
        return;
    }
    if (!hasD3d11Codec(avcodec_find_decoder(p.codec_id))) {
        result.decoder = Support::Unsupported;
        result.decoderReason = QStringLiteral("FFmpeg nie udostępnia dekodera D3D11VA dla kodeka %1.").arg(result.codec);
        return;
    }
    if (p.width <= 0 || p.height <= 0 || p.format < 0 || p.profile == AV_PROFILE_UNKNOWN) {
        result.decoderReason = QStringLiteral("Brak pełnych parametrów obrazu potrzebnych do sprawdzenia D3D11VA.");
        return;
    }
    const auto profile = decoderProfile(p);
    if (!profile.guid) {
        result.decoderReason = QStringLiteral("Diagnostyka D3D11VA nie sprawdza tego profilu lub formatu pikseli.");
        return;
    }

    ComPtr<ID3D11Device> device;
    const auto created = D3D11CreateDevice(&adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(created)) {
        result.decoderReason = QStringLiteral("Nie udało się utworzyć urządzenia wideo D3D11 (0x%1).")
            .arg(static_cast<quint32>(created), 8, 16, QLatin1Char('0'));
        return;
    }
    ComPtr<ID3D11VideoDevice> video;
    if (FAILED(device.As(&video))) {
        result.decoder = Support::Unsupported;
        result.decoderReason = QStringLiteral("Urządzenie D3D11 nie udostępnia interfejsu dekodowania wideo.");
        return;
    }

    const auto profileCount = video->GetVideoDecoderProfileCount();
    bool profileFound = false;
    bool profileQueryFailed = false;
    for (UINT i = 0; i < profileCount; ++i) {
        GUID available{};
        if (FAILED(video->GetVideoDecoderProfile(i, &available))) {
            profileQueryFailed = true;
        } else if (available == *profile.guid) {
            profileFound = true;
            break;
        }
    }
    if (!profileFound) {
        if (profileQueryFailed) {
            result.decoderReason = QStringLiteral("Nie udało się odczytać profili dekodera D3D11.");
        } else {
            result.decoder = Support::Unsupported;
            result.decoderReason = QStringLiteral("Adapter nie udostępnia profilu dekodera D3D11 dla strumienia.");
        }
        return;
    }

    BOOL formatSupported = FALSE;
    if (FAILED(video->CheckVideoDecoderFormat(profile.guid, profile.format, &formatSupported))) {
        result.decoderReason = QStringLiteral("Sterownik nie zwrócił informacji o formacie dekodera D3D11.");
        return;
    }
    if (!formatSupported) {
        result.decoder = Support::Unsupported;
        result.decoderReason = QStringLiteral("Adapter nie obsługuje profilu i formatu pikseli w D3D11.");
        return;
    }

    const D3D11_VIDEO_DECODER_DESC desc{*profile.guid, static_cast<UINT>(p.width),
                                       static_cast<UINT>(p.height), profile.format};
    UINT count = 0;
    if (FAILED(video->GetVideoDecoderConfigCount(&desc, &count))) {
        result.decoderReason = QStringLiteral("Sterownik nie zwrócił konfiguracji dekodera dla wymiarów strumienia.");
        return;
    }
    bool incomplete = false;
    for (UINT i = 0; i < count && !cancelled.load(std::memory_order_relaxed); ++i) {
        D3D11_VIDEO_DECODER_CONFIG config{};
        if (FAILED(video->GetVideoDecoderConfig(&desc, i, &config))) {
            incomplete = true;
            continue;
        }
        const bool compatible = config.ConfigBitstreamRaw == 1
            || (p.codec_id == AV_CODEC_ID_H264 && config.ConfigBitstreamRaw == 2);
        if (!compatible || config.guidConfigBitstreamEncryption != DXVA_NoEncrypt) {
            continue;
        }
        ComPtr<ID3D11VideoDecoder> decoder;
        if (SUCCEEDED(video->CreateVideoDecoder(&desc, &config, &decoder))) {
            result.decoder = Support::Supported;
            result.decoderReason = QStringLiteral("Sterownik utworzył dekoder D3D11VA dla %1, %2 × %3.")
                .arg(result.codec).arg(p.width).arg(p.height);
            return;
        }
        incomplete = true;
    }
    if (incomplete) {
        result.decoderReason = QStringLiteral("Nie udało się potwierdzić inicjalizacji dekodera D3D11VA.");
    } else {
        result.decoder = Support::Unsupported;
        result.decoderReason = QStringLiteral("Adapter nie udostępnia zgodnej konfiguracji dekodera dla tego strumienia.");
    }
}

} // namespace

RendererInfo inspectRenderer(QQuickWindow& window)
{
    const auto* rendererApi = window.rendererInterface();
    const auto api = rendererApi->graphicsApi();
    RendererInfo result{backendName(api)};
    if (api == QSGRendererInterface::Unknown) {
        return result;
    }
    if (api == QSGRendererInterface::Direct3D12) {
        if (auto* device = static_cast<ID3D12Device*>(
                rendererApi->getResource(&window, QSGRendererInterface::DeviceResource))) {
            result.adapter = AdapterInfo{.luid = luidValue(device->GetAdapterLuid())};
        }
    }
    if (api != QSGRendererInterface::Direct3D11) {
        result.d3d11 = Support::Unsupported;
        return result;
    }

    auto* device = static_cast<ID3D11Device*>(
        rendererApi->getResource(&window, QSGRendererInterface::DeviceResource));
    if (!device) {
        return result;
    }
    result.d3d11 = Support::Supported;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter1> adapter1;
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))
        && SUCCEEDED(dxgi->GetAdapter(&adapter))
        && SUCCEEDED(adapter.As(&adapter1))
        && SUCCEEDED(adapter1->GetDesc1(&desc))) {
        result.adapter = adapterInfo(desc);
    }
    return result;
}

DeviceInfo inspectDevice(RendererInfo renderer, const StreamInput& stream, const std::atomic_bool& cancelled)
{
    DeviceInfo result;
    result.renderer = std::move(renderer);
    result.nvencEncoderRegistered = avcodec_find_encoder_by_name("h264_nvenc") != nullptr;
    if (result.nvencEncoderRegistered) {
        result.nvencReason = QStringLiteral("FFmpeg udostępnia koder H.264 NVENC. Inicjalizacja sprzętowa należy do eksportu.");
    } else {
        result.nvenc = Support::Unsupported;
        result.nvencReason = QStringLiteral("FFmpeg nie udostępnia kodera H.264 NVENC.");
    }

    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> matched;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT index = 0; !cancelled.load(std::memory_order_relaxed); ++index) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(index, &adapter))) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                auto info = adapterInfo(desc);
                if (result.renderer.adapter && result.renderer.adapter->luid == info.luid) {
                    result.renderer.adapter = info;
                    result.decoderAdapter = info;
                    matched = adapter;
                }
                result.adapters.push_back(std::move(info));
            }
        }
    }

    if (stream.path.empty()) {
        result.decoderReason = QStringLiteral("Brak strumienia obrazu w podglądzie.");
    } else if (result.renderer.adapter && result.renderer.adapter->software) {
        result.decoder = Support::Unsupported;
        result.decoderReason = QStringLiteral("Qt używa adaptera programowego.");
    } else if (!matched) {
        result.decoderReason = QStringLiteral("Brak potwierdzonego adaptera DXGI zgodnego z urządzeniem Qt.");
    } else if (!cancelled.load(std::memory_order_relaxed)) {
        try {
            inspectStream(result, *matched.Get(), stream, cancelled);
        } catch (const std::exception& error) {
            result.decoderReason = QStringLiteral("Nie udało się sprawdzić strumienia D3D11VA. %1")
                .arg(QString::fromUtf8(error.what()));
        }
    }
    return result;
}

} // namespace montaz::gpu
