#include "gpu/D3D11Reader.h"

#include "diagnostics/GpuExportTrace.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <utility>

#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/intreadwrite.h>
}

namespace montaz::gpu {
namespace {

using Trace = diagnostics::GpuExportTrace;

using Microsoft::WRL::ComPtr;
using namespace media;

constexpr std::size_t maxSurfaces = 8;
constexpr std::int64_t maxPixels = 4096LL * 2304;

void requireD3D(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(std::string(operation) + " (HRESULT "
                                 + std::to_string(static_cast<std::uint32_t>(result)) + ").");
    }
}

void requireAv(int result, const char* operation)
{
    if (result < 0) {
        throw std::runtime_error(avError(operation, result));
    }
}

AvFrame planarReadback(const AVFrame& source, const AVFrame& surface)
{
    const bool tenBit = source.format == AV_PIX_FMT_P010LE;
    if (!tenBit && source.format != AV_PIX_FMT_NV12) {
        requireAv(AVERROR(ENOSYS), "Rozplatanie formatu odczytu D3D11VA");
    }

    // Match the software decoder's layout before libswscale selects its RGB conversion.
    auto planar = makeFrame();
    planar->format = tenBit ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
    planar->width = source.width;
    planar->height = source.height;
    requireAv(av_frame_get_buffer(planar.get(), 0),
              "Przydzielanie planarnej klatki odczytu (av_frame_get_buffer)");
    requireAv(av_frame_copy_props(planar.get(), &surface),
              "Kopiowanie metadanych klatki (av_frame_copy_props)");

    const int sampleBytes = tenBit ? 2 : 1;
    for (int plane = 0; plane < 3; ++plane) {
        const bool chroma = plane != 0;
        const int width = chroma ? (source.width + 1) / 2 : source.width;
        const int height = chroma ? (source.height + 1) / 2 : source.height;
        const int sourceStep = chroma ? 2 * sampleBytes : sampleBytes;
        const int sourceOffset = chroma ? (plane - 1) * sampleBytes : 0;
        for (int row = 0; row < height; ++row) {
            const auto* input = source.data[chroma] + row * source.linesize[chroma] + sourceOffset;
            auto* output = planar->data[plane] + row * planar->linesize[plane];
            if (tenBit) {
                for (int x = 0; x < width; ++x) {
                    // P010 stores its 10 sample bits in the high bits of each word.
                    AV_WL16(output + x * sampleBytes, AV_RL16(input + x * sourceStep) >> 6);
                }
            } else if (chroma) {
                for (int x = 0; x < width; ++x) {
                    output[x] = input[x * sourceStep];
                }
            } else {
                std::memcpy(output, input, width);
            }
        }
    }
    return planar;
}

std::uint64_t luidValue(LUID luid) noexcept
{
    return (std::uint64_t{static_cast<std::uint32_t>(luid.HighPart)} << 32) | luid.LowPart;
}

ComPtr<ID3D11Device> openDevice(const D3D11Options& options, std::uint64_t& luid)
{
    luid = options.adapterLuid;
    ComPtr<ID3D11Device> device = options.device;
    ComPtr<IDXGIAdapter> adapter;
    if (device) {
        ComPtr<IDXGIDevice> dxgiDevice;
        requireD3D(device.As(&dxgiDevice), "Odczyt urządzenia DXGI");
        requireD3D(dxgiDevice->GetAdapter(&adapter), "Odczyt adaptera urządzenia D3D11");
        DXGI_ADAPTER_DESC desc{};
        requireD3D(adapter->GetDesc(&desc), "Odczyt LUID urządzenia D3D11");
        luid = luidValue(desc.AdapterLuid);
        if (options.adapterLuid && luid != options.adapterLuid) {
            throw std::runtime_error("Urządzenie D3D11 ma inny LUID niż wybrany adapter.");
        }
    } else {
        ComPtr<IDXGIFactory1> factory;
        requireD3D(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Utworzenie fabryki DXGI");
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> candidate;
            const auto result = factory->EnumAdapters1(index, &candidate);
            if (result == DXGI_ERROR_NOT_FOUND) {
                throw std::runtime_error("Wybrany adapter D3D11 jest niedostępny.");
            }
            requireD3D(result, "Wyliczanie adapterów DXGI");
            DXGI_ADAPTER_DESC1 desc{};
            requireD3D(candidate->GetDesc1(&desc), "Odczyt adaptera DXGI");
            if (luidValue(desc.AdapterLuid) == options.adapterLuid
                && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                adapter = candidate;
                break;
            }
        }
        requireD3D(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                       D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                       &device, nullptr, nullptr), "Utworzenie urządzenia wideo D3D11");
    }

    if (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) {
        throw std::runtime_error("Urządzenie D3D11 nie obsługuje dostępu z wątku dekodera.");
    }
    ComPtr<ID3D11DeviceContext> immediate;
    device->GetImmediateContext(&immediate);
    ComPtr<ID3D11Multithread> threading;
    requireD3D(immediate.As(&threading), "Włączenie ochrony wielowątkowej D3D11");
    threading->SetMultithreadProtected(TRUE);
    requireD3D(device->GetDeviceRemovedReason(), "Sprawdzenie urządzenia D3D11");
    return device;
}

struct BufferDeleter {
    void operator()(AVBufferRef* buffer) const noexcept { av_buffer_unref(&buffer); }
};
using Buffer = std::unique_ptr<AVBufferRef, BufferDeleter>;

Buffer makeDeviceContext(ID3D11Device& device)
{
    Buffer context(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA));
    if (!context) {
        requireAv(AVERROR(ENOMEM), "Przydzielanie kontekstu D3D11VA (av_hwdevice_ctx_alloc)");
    }
    auto* hardware = reinterpret_cast<AVHWDeviceContext*>(context->data);
    auto* native = static_cast<AVD3D11VADeviceContext*>(hardware->hwctx);
    device.AddRef();
    native->device = &device;
    requireAv(av_hwdevice_ctx_init(context.get()), "Inicjalizacja D3D11VA (av_hwdevice_ctx_init)");
    return context;
}

struct HardwareContext {
    Buffer device;
    Buffer frames;
    int formatError = 0;
    bool independentPools = false;
    bool decoderOpenFailure = false;

    static AVPixelFormat selectFormat(AVCodecContext* decoder, const AVPixelFormat* formats) noexcept
    {
        auto& self = *static_cast<HardwareContext*>(decoder->opaque);
        const auto* format = formats;
        while (*format != AV_PIX_FMT_NONE && *format != AV_PIX_FMT_D3D11) {
            ++format;
        }
        if (*format == AV_PIX_FMT_NONE) {
            if (!self.formatError) {
                self.formatError = AVERROR(ENOSYS);
            }
            return AV_PIX_FMT_NONE;
        }

        AVBufferRef* reference = nullptr;
        Trace::event("decoder.avcodec_get_hw_frames_parameters", "begin");
        self.formatError = avcodec_get_hw_frames_parameters(decoder, decoder->hw_device_ctx,
                                                             AV_PIX_FMT_D3D11, &reference);
        Trace::value("decoder.avcodec_get_hw_frames_parameters.status", self.formatError);
        if (self.formatError < 0) {
            return AV_PIX_FMT_NONE;
        }
        Buffer proposed(reference);
        const auto& wanted = *reinterpret_cast<const AVHWFramesContext*>(proposed->data);
        if (wanted.sw_format != AV_PIX_FMT_NV12 && wanted.sw_format != AV_PIX_FMT_P010LE) {
            self.formatError = AVERROR(ENOSYS);
            return AV_PIX_FMT_NONE;
        }
        if (self.frames && !self.independentPools) {
            // Ponowne otwarcie po skoku współdzieli teksturę i wolne warstwy z poprzednim przebiegiem.
            const auto& existing = *reinterpret_cast<const AVHWFramesContext*>(self.frames->data);
            if (existing.width != wanted.width || existing.height != wanted.height
                || existing.sw_format != wanted.sw_format
                || existing.initial_pool_size < wanted.initial_pool_size) {
                self.formatError = AVERROR(EINVAL);
                return AV_PIX_FMT_NONE;
            }
        } else {
            auto* native = static_cast<AVD3D11VAFramesContext*>(wanted.hwctx);
            native->BindFlags |= D3D11_BIND_DECODER;
            Trace::value("decoder.pool.initial_size", wanted.initial_pool_size);
            Trace::event("decoder.av_hwframe_ctx_init", "begin");
            self.formatError = av_hwframe_ctx_init(proposed.get());
            Trace::value("decoder.av_hwframe_ctx_init.status", self.formatError);
            if (self.formatError < 0) {
                return AV_PIX_FMT_NONE;
            }
            if (self.independentPools) {
                // Po skoku skaner indeksu może nadal mieć własny dekoder i DPB.
                // Każdy przebieg dostaje wówczas pulę należącą do swojego kodeka.
                decoder->hw_frames_ctx = proposed.release();
                return AV_PIX_FMT_D3D11;
            }
            self.frames = std::move(proposed);
        }
        decoder->hw_frames_ctx = av_buffer_ref(self.frames.get());
        if (!decoder->hw_frames_ctx) {
            self.formatError = AVERROR(ENOMEM);
            return AV_PIX_FMT_NONE;
        }
        return AV_PIX_FMT_D3D11;
    }
};

AvDecoder openHardwareDecoder(const AVCodecParameters& parameters, AVRational timeBase,
                             HardwareContext& hardware)
{
    if (parameters.codec_id != AV_CODEC_ID_H264 && parameters.codec_id != AV_CODEC_ID_HEVC) {
        throw std::runtime_error("Czytnik D3D11VA obsługuje strumienie H.264 i HEVC.");
    }
    const auto* codec = avcodec_find_decoder(parameters.codec_id);
    bool supported = false;
    if (codec) {
        for (int i = 0; const auto* config = avcodec_get_hw_config(codec, i); ++i) {
            if (config->device_type == AV_HWDEVICE_TYPE_D3D11VA && config->pix_fmt == AV_PIX_FMT_D3D11
                && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) {
                supported = true;
                break;
            }
        }
    }
    if (!supported) {
        throw std::runtime_error("FFmpeg nie udostępnia dekodera D3D11VA dla tego strumienia.");
    }
    AvDecoder decoder(avcodec_alloc_context3(codec));
    if (!decoder) {
        requireAv(AVERROR(ENOMEM), "Przydzielanie dekodera (avcodec_alloc_context3)");
    }
    requireAv(avcodec_parameters_to_context(decoder.get(), &parameters),
              "Ustawianie parametrów dekodera (avcodec_parameters_to_context)");
    decoder->pkt_timebase = timeBase;
    decoder->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
    decoder->thread_count = 1;
    decoder->extra_hw_frames = static_cast<int>(maxSurfaces) + 2;
    decoder->max_pixels = maxPixels;
    decoder->hw_device_ctx = av_buffer_ref(hardware.device.get());
    if (!decoder->hw_device_ctx) {
        requireAv(AVERROR(ENOMEM), "Zachowanie kontekstu D3D11VA (av_buffer_ref)");
    }
    decoder->opaque = &hardware;
    decoder->get_format = HardwareContext::selectFormat;
    Trace::event("decoder.avcodec_open2", "begin");
    const int opened = avcodec_open2(decoder.get(), codec, nullptr);
    Trace::value("decoder.avcodec_open2.status", opened);
    requireAv(opened, "Otwarcie dekodera D3D11VA (avcodec_open2)");
    return decoder;
}

} // namespace

std::optional<D3D11Surface> d3d11Surface(const media::VideoFrame& frame) noexcept
{
    if (!frame.image || frame.image->format != AV_PIX_FMT_D3D11 || !frame.image->data[0]) {
        return {};
    }
    return D3D11Surface{frame.image, reinterpret_cast<ID3D11Texture2D*>(frame.image->data[0]),
        static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(frame.image->data[1]))};
}

struct D3D11Reader::State {
    explicit State(bool sequential) : reader(sequential) {}

    std::filesystem::path path;
    std::optional<int> streamIndex;
    std::stop_token shutdown;
    ComPtr<ID3D11Device> device;
    std::optional<std::uint64_t> luid;
    std::shared_ptr<HardwareContext> hardware;
    VideoReader reader;
    std::array<std::weak_ptr<const AVFrame>, maxSurfaces> retained;
    std::uint64_t nextIndex = 0;
    std::optional<std::uint64_t> resumeCpuAt;
    std::uint64_t transfers = 0;
    bool lossRequested = false;
    bool cpuOpenPending = false;
    bool atEnd = false;
    bool primaryPreviewIndex = false;
    bool requireHardware = false;
    bool shareDelete = false;
    std::string fallback;

    VideoOpenResult useCpu(std::string reason, std::stop_token request = {})
    {
        fallback = std::move(reason);
        reader.close();
        hardware.reset();
        device.Reset();
        luid.reset();
        const auto opened = reader.openInterruptibly(path, streamIndex, shutdown, request,
                                                     primaryPreviewIndex, shareDelete);
        cpuOpenPending = !opened;
        return opened;
    }

    VideoReadResult read(std::optional<std::int64_t> time, D3D11Output output, std::stop_token request,
                         const core::PlannedClip* clip = nullptr, std::optional<std::uint64_t> index = {},
                         media::SeekPreroll preroll = media::SeekPreroll::Full)
    {
        if (request.stop_requested() || shutdown.stop_requested()) {
            return {VideoReadStatus::Cancelled, {}, {}};
        }
        if (!time && !clip && !index && atEnd) {
            return {VideoReadStatus::EndOfStream, {}, {}};
        }
        if (cpuOpenPending) {
            const auto opened = reader.openInterruptibly(path, streamIndex, shutdown, request,
                                                         primaryPreviewIndex, shareDelete);
            if (!opened) {
                return request.stop_requested() || shutdown.stop_requested()
                    ? VideoReadResult{VideoReadStatus::Cancelled, {}, {}}
                    : VideoReadResult{VideoReadStatus::Error, {}, opened.error};
            }
            cpuOpenPending = false;
        }
        const auto freeSlot = std::ranges::find_if(retained, [](const auto& frame) { return frame.expired(); });
        const auto decode = [&] {
            if (clip) {
                const bool previewSurface = primaryPreviewIndex && device && output == D3D11Output::Surface;
                return readPlannedVideoFrame(reader, *clip, request,
                    previewSurface ? preroll : media::SeekPreroll::Full);
            }
            if (index) {
                return reader.seekByIndex(*index, request);
            }
            if (time) {
                return reader.seekForPreview(*time, request);
            }
            if (resumeCpuAt) {
                return reader.seekByIndex(*resumeCpuAt, request);
            }
            if (primaryPreviewIndex) {
                return reader.seekByIndex(nextIndex, request);
            }
            return reader.next();
        };

        VideoReadResult result{VideoReadStatus::Error, {}, {}};
        if (device) {
            try {
                Trace::event("decoder.checkDevice", "begin");
                checkDevice();
                Trace::event("decoder.checkDevice", "end");
                if (output == D3D11Output::Surface && freeSlot == retained.end()) {
                    return {VideoReadStatus::NoData, {}, {}};
                }
                Trace::event("decoder.read", "begin");
                result = decode();
                Trace::value("decoder.read.status", static_cast<int>(result.status));
                if (result.status == VideoReadStatus::Cancelled) {
                    return result;
                }
                checkDevice();
                requireAv(hardware->formatError, "Konfiguracja powierzchni dekodera D3D11VA");
                if (result.status == VideoReadStatus::Error) {
                    throw std::runtime_error(result.error);
                }
                if (result.frame) {
                    const auto surface = d3d11Surface(*result.frame);
                    if (!surface) {
                        hardware->formatError = AVERROR(ENOSYS);
                        throw std::runtime_error("Dekoder nie zwrócił powierzchni D3D11VA.");
                    }
                    if (output == D3D11Output::Readback) {
                        auto image = makeFrame();
                        requireAv(av_hwframe_transfer_data(image.get(), surface->frame.get(), 0),
                                  "Odczyt klatki do RAM (av_hwframe_transfer_data)");
                        ++transfers;
                        checkDevice();
                        result.frame->image = std::shared_ptr<const AVFrame>(
                            planarReadback(*image, *surface->frame));
                    } else if (std::ranges::none_of(retained,
                                   [&](const auto& frame) { return frame.lock() == surface->frame; })) {
                        *freeSlot = surface->frame;
                    }
                }
            } catch (const std::runtime_error& error) {
                // Przed ponownym odczytem zwalniamy tymczasową klatkę sprzętową.
                result.frame.reset();
                if (request.stop_requested() || shutdown.stop_requested()) {
                    return {VideoReadStatus::Cancelled, {}, {}};
                }
                if (requireHardware) {
                    return {VideoReadStatus::Error, {}, error.what()};
                }
                resumeCpuAt = nextIndex;
                const auto opened = useCpu(error.what(), request);
                if (!opened) {
                    return request.stop_requested() || shutdown.stop_requested()
                        ? VideoReadResult{VideoReadStatus::Cancelled, {}, {}}
                        : VideoReadResult{VideoReadStatus::Error, {}, opened.error};
                }
                result = decode();
            }
        } else {
            result = decode();
        }
        if (result.frame) {
            atEnd = false;
            nextIndex = result.frame->presentationIndex + 1;
            resumeCpuAt.reset();
        } else if (result.status == VideoReadStatus::EndOfStream) {
            atEnd = true;
            resumeCpuAt.reset();
        }
        return result;
    }

    void checkDevice() const
    {
        if (lossRequested) {
            throw std::runtime_error("Wymuszono utratę urządzenia D3D11.");
        }
        requireD3D(device->GetDeviceRemovedReason(), "Utrata urządzenia D3D11");
    }
};

D3D11Reader::D3D11Reader() = default;
D3D11Reader::~D3D11Reader() = default;

media::VideoOpenResult D3D11Reader::open(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::optional<D3D11Options> hardware, std::stop_token shutdown)
{
    Trace::event("decoder.closePrevious", "begin");
    close();
    Trace::event("decoder.closePrevious", "end");
    auto state = std::make_unique<State>(hardware && hardware->primaryPreviewIndex);
    state->path = path;
    state->streamIndex = streamIndex;
    state->shutdown = shutdown;
    VideoOpenResult opened;
    if (hardware) {
        state->requireHardware = hardware->requireHardware;
        state->shareDelete = hardware->shareDelete;
        state->primaryPreviewIndex = hardware->primaryPreviewIndex;
        try {
            std::uint64_t luid = 0;
            Trace::event("decoder.openDevice", "begin");
            state->device = openDevice(*hardware, luid);
            Trace::event("decoder.openDevice", "end");
            auto context = std::make_shared<HardwareContext>();
            Trace::event("decoder.makeDeviceContext", "begin");
            context->device = makeDeviceContext(*state->device.Get());
            Trace::event("decoder.makeDeviceContext", "end");
            context->independentPools = hardware->primaryPreviewIndex;
            state->hardware = context;
            opened = state->reader.openWithDecoder(path, streamIndex, shutdown, hardware->openRequest,
                [context](const AVCodecParameters& parameters, AVRational timeBase) {
                    try {
                        return openHardwareDecoder(parameters, timeBase, *context);
                    } catch (const std::runtime_error&) {
                        context->decoderOpenFailure = true;
                        throw;
                    }
                }, hardware->shareDelete);
            hardwareOpenFailure_ = !opened && context->decoderOpenFailure;
            if (opened) {
                state->luid = luid;
                if (state->primaryPreviewIndex) {
                    state->reader.usePrimaryPreviewIndex();
                }
            } else if (!state->requireHardware && !shutdown.stop_requested()
                       && !hardware->openRequest.stop_requested()) {
                opened = state->useCpu(opened.error, hardware->openRequest);
            }
        } catch (const std::runtime_error& error) {
            hardwareOpenFailure_ = !state->hardware;
            opened = state->requireHardware ? VideoOpenResult{error.what()}
                : state->useCpu(error.what(), hardware->openRequest);
        }
    } else {
        opened = state->reader.openInterruptibly(path, streamIndex, shutdown, {});
    }
    if (opened) {
        state_ = std::move(state);
    }
    return opened;
}

bool D3D11Reader::hardwareFailure() const noexcept
{
    return hardwareOpenFailure_ || (state_ && state_->device && state_->hardware
        && (FAILED(state_->device->GetDeviceRemovedReason())
            || (state_->hardware->formatError < 0 && state_->hardware->formatError != AVERROR(ENOMEM))
            || state_->hardware->decoderOpenFailure));
}

media::VideoReadResult D3D11Reader::seek(std::int64_t timeUs, D3D11Output output,
                                       std::stop_token request)
{
    return state_ ? state_->read(timeUs, output, request)
                  : VideoReadResult{VideoReadStatus::Error, {}, "Czytnik obrazu jest zamknięty."};
}

media::VideoReadResult D3D11Reader::next(D3D11Output output)
{
    return state_ ? state_->read({}, output, {})
                  : VideoReadResult{VideoReadStatus::Error, {}, "Czytnik obrazu jest zamknięty."};
}

media::VideoReadResult D3D11Reader::readPlanned(const core::PlannedClip& clip,
    D3D11Output output, std::stop_token request, media::SeekPreroll preroll)
{
    return state_ ? state_->read({}, output, request, &clip, {}, preroll)
                  : VideoReadResult{VideoReadStatus::Error, {}, "Czytnik obrazu jest zamknięty."};
}

media::VideoReadResult D3D11Reader::seekByIndex(std::uint64_t index, D3D11Output output,
                                              std::stop_token request)
{
    return state_ ? state_->read({}, output, request, nullptr, index)
                  : VideoReadResult{VideoReadStatus::Error, {}, "Czytnik obrazu jest zamknięty."};
}

std::optional<std::int64_t> D3D11Reader::indexedFrameCount() const noexcept
{
    return state_ ? state_->reader.indexedFrameCount() : std::nullopt;
}

std::optional<std::int64_t> D3D11Reader::indexedEndUs() const noexcept
{
    return state_ ? state_->reader.indexedEndUs() : std::nullopt;
}

void D3D11Reader::close() noexcept
{
    state_.reset();
    hardwareOpenFailure_ = false;
}

DecodeBackend D3D11Reader::backend() const noexcept
{
    return state_ && state_->device ? DecodeBackend::D3D11VA : DecodeBackend::Cpu;
}

std::optional<std::uint64_t> D3D11Reader::adapterLuid() const noexcept
{
    return state_ ? state_->luid : std::nullopt;
}

std::uint64_t D3D11Reader::readbackCount() const noexcept { return state_ ? state_->transfers : 0; }

const std::string& D3D11Reader::fallbackReason() const noexcept
{
    static const std::string empty;
    return state_ ? state_->fallback : empty;
}

void D3D11Reader::simulateDeviceLoss() noexcept
{
    if (state_ && state_->device) {
        state_->lossRequested = true;
    }
}

} // namespace montaz::gpu
