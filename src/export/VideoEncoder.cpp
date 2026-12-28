#include "export/VideoEncoder.h"

#include "diagnostics/GpuExportTrace.h"
#include "export/EncoderFactory.h"
#include "export/Mp4Muxer.h"

#include "core/Evaluate.h"
#include "media/VideoReader.h"
#include "media/SourceFile.h"
#include "render/HdrFrame.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

extern "C" {
#include <libavcodec/bsf.h>
#include <libavutil/imgutils.h>
#include <libavutil/hwcontext.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace montaz::exporting {
namespace {

using Trace = diagnostics::GpuExportTrace;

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

std::string nvencInitializationError(const std::string& description, int code)
{
    const char* reason = "Inicjalizacja NVIDIA NVENC nie powiodła się.";
    switch (code) {
    case AVERROR_ENCODER_NOT_FOUND: reason = "Biblioteka FFmpeg nie udostępnia kodera NVIDIA NVENC."; break;
    case AVERROR(ENODEV): reason = "Nie znaleziono dostępnego urządzenia NVIDIA dla tego profilu."; break;
    case AVERROR(ENOSYS): reason = "Wymagana funkcja NVIDIA NVENC jest niedostępna."; break;
    case AVERROR(EINVAL): reason = "NVIDIA NVENC odrzucił parametry inicjalizacji."; break;
    }
    return std::string(reason) + " " + description + " (kod " + std::to_string(code) + ").";
}

// FFmpeg przekazuje szczegóły sterownika przez globalny callback logowania.
// Zachowujemy domyślne logowanie i zbieramy diagnostykę tylko podczas otwarcia
// NVENC w bieżącym wątku, również przy kilku równoległych eksportach.
class NvencOpenLog {
public:
    NvencOpenLog()
        : previous_(active_)
    {
        static const bool installed = [] {
            av_log_set_callback(&NvencOpenLog::log);
            return true;
        }();
        (void)installed;
        active_ = this;
    }

    ~NvencOpenLog() { active_ = previous_; }

    [[nodiscard]] const char* text() const noexcept { return lines_; }

private:
    static void log(void* context, int level, const char* format, va_list args)
    {
        if (auto* capture = active_; capture && level <= AV_LOG_WARNING
            && capture->length_ < sizeof(capture->lines_) - 1) {
            auto* destination = capture->lines_ + capture->length_;
            const auto capacity = sizeof(capture->lines_) - capture->length_;
            va_list copy;
            va_copy(copy, args);
            av_log_format_line2(context, level, format, copy, destination,
                                static_cast<int>(capacity), &capture->printPrefix_);
            va_end(copy);
            destination[capacity - 1] = '\0';
            capture->length_ += std::strlen(destination);
        }
        av_log_default_callback(context, level, format, args);
    }

    static inline thread_local NvencOpenLog* active_ = nullptr;
    NvencOpenLog* previous_;
    char lines_[2048]{};
    std::size_t length_ = 0;
    int printPrefix_ = 1;
};

core::Rate videoRate(const core::Profile& profile)
{
    const core::Rate fps(profile.fpsNum, profile.fpsDen);
    constexpr int maxInt = std::numeric_limits<int>::max();
    if (fps.numerator() > maxInt || fps.denominator() > maxInt) {
        throw std::invalid_argument("Ułamek klatkażu przekracza zakres FFmpeg.");
    }
    return fps;
}

struct CodecDeleter {
    void operator()(AVCodecContext* codec) const noexcept
    {
        Trace::event("encoder.avcodec_free_context", "begin");
        avcodec_free_context(&codec);
        Trace::event("encoder.avcodec_free_context", "end");
    }
};

struct ScalerDeleter {
    void operator()(SwsContext* scaler) const noexcept { sws_free_context(&scaler); }
};

struct BitstreamFilterDeleter {
    void operator()(AVBSFContext* filter) const noexcept { av_bsf_free(&filter); }
};

bool hasAv1PacketConfiguration(const AVPacket& packet)
{
    std::size_t size = 0;
    return av_packet_get_side_data(&packet, AV_PKT_DATA_NEW_EXTRADATA, &size) && size > 0;
}

const char* encoderName(VideoCodec codec, bool nvenc)
{
    switch (codec) {
    case VideoCodec::H264: return nvenc ? "h264_nvenc" : "libx264";
    case VideoCodec::Hevc: return nvenc ? "hevc_nvenc" : "libx265";
    case VideoCodec::Av1: return nvenc ? "av1_nvenc" : "libaom-av1";
    }
    throw std::invalid_argument("Nieobsługiwany kodek obrazu.");
}

} // namespace

struct VideoEncoder::Impl {
    explicit Impl(const core::Profile& profile, std::optional<detail::VideoTiming> timing = {},
                  VideoCodec videoCodec = VideoCodec::H264, bool nvenc = false,
                  bool proxy = false, AVBufferRef* frames = nullptr,
                  core::HdrTransfer transfer = core::HdrTransfer::None)
        : usesNvenc(nvenc)
    {
        const bool hevc = videoCodec == VideoCodec::Hevc;
        const bool av1 = videoCodec == VideoCodec::Av1;
        const bool hdr = transfer != core::HdrTransfer::None;
        const auto fps = videoRate(profile);
        constexpr int maxInt = std::numeric_limits<int>::max();
        if (profile.width <= 0 || profile.width > maxInt / 4 || profile.height <= 0
            || profile.width % 2 != 0 || profile.height % 2 != 0
            || av_image_check_size(profile.width, profile.height, 0, nullptr) < 0) {
            throw std::invalid_argument("Wymiary obrazu wyjściowego 4:2:0 muszą być dodatnie i parzyste.");
        }
        if (profile.colorSpace != core::ColorSpace::SdrRec709) {
            throw std::invalid_argument("Profil eksportu wymaga koloru SDR Rec.709.");
        }

        if (timing && (timing->timescale <= 0 || timing->timescale % fps.numerator() != 0
            || timing->endTick <= 0)) {
            throw std::invalid_argument("Czas obrazu nie mieści się w podstawie MP4.");
        }
        const char* codecName = encoderName(videoCodec, nvenc);
        const auto checkInitialization = [nvenc, codecName](int result, std::string_view operation) {
            if (result >= 0) {
                return;
            }
            const auto description = media::avError(std::string(operation) + " " + codecName, result);
            if (nvenc) {
                throw NvidiaEncoderInitializationError(nvencInitializationError(description, result));
            }
            throw std::runtime_error(description);
        };
        const auto* codec = avcodec_find_encoder_by_name(codecName);
        if (hdr) {
            const void* formats = nullptr;
            int count = 0;
            if (!codec || avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_PIX_FORMAT,
                    0, &formats, &count) < 0 || !formats) {
                throw std::runtime_error("Brakuje kodera libx265 z obsługą Main10. "
                                         "Użyj wersji aplikacji obsługującej HEVC HDR lub wybierz kodek SDR.");
            }
            const auto* pixels = static_cast<const AVPixelFormat*>(formats);
            if (std::find(pixels, pixels + count, AV_PIX_FMT_YUV420P10LE) == pixels + count) {
                throw std::runtime_error("Koder libx265 nie obsługuje 10-bitowego YUV 4:2:0. "
                                         "Użyj wersji aplikacji obsługującej HEVC HDR lub wybierz kodek SDR.");
            }
        }
        if (!codec) {
            checkInitialization(AVERROR_ENCODER_NOT_FOUND, "Wyszukiwanie kodera");
        }
        context.reset(avcodec_alloc_context3(codec));
        if (!context) {
            throw std::runtime_error(media::avError(
                std::string("Tworzenie kontekstu kodera ") + codecName, AVERROR(ENOMEM)));
        }
        auto& encoder = *context;
        encoder.width = profile.width;
        encoder.height = profile.height;
        encoder.framerate = {static_cast<int>(fps.numerator()), static_cast<int>(fps.denominator())};
        encoder.time_base = {encoder.framerate.den, encoder.framerate.num};
        encoder.pix_fmt = frames ? AV_PIX_FMT_D3D11 : hdr ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
        if (frames) {
            const auto& pool = *reinterpret_cast<const AVHWFramesContext*>(frames->data);
            if (pool.format != AV_PIX_FMT_D3D11 || pool.sw_format != AV_PIX_FMT_NV12
                || !pool.device_ctx || pool.device_ctx->type != AV_HWDEVICE_TYPE_D3D11VA
                || pool.width != encoder.width || pool.height != encoder.height) {
                throw std::invalid_argument("NVENC wymaga puli D3D11 z NV12 o wymiarach profilu.");
            }
            const void* formats = nullptr;
            int count = 0;
            checkInitialization(avcodec_get_supported_config(&encoder, codec,
                AV_CODEC_CONFIG_PIX_FORMAT, 0, &formats, &count),
                "Sprawdzanie formatów wejściowych kodera");
            const auto* pixels = static_cast<const AVPixelFormat*>(formats);
            if (pixels && std::find(pixels, pixels + count, AV_PIX_FMT_D3D11) == pixels + count) {
                throw NvidiaEncoderInitializationError(
                    std::string("FFmpeg nie zgłasza wejścia D3D11 dla kodera ") + codecName + '.');
            }
            encoder.sw_pix_fmt = AV_PIX_FMT_NV12;
            encoder.hw_frames_ctx = av_buffer_ref(frames);
            if (!encoder.hw_frames_ctx) {
                checkInitialization(AVERROR(ENOMEM), "Zachowanie puli powierzchni kodera");
            }
        }
        encoder.sample_aspect_ratio = {1, 1};
        encoder.color_primaries = hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
        encoder.color_trc = hdr ? media::avHdrTransfer(transfer) : AVCOL_TRC_BT709;
        encoder.colorspace = hdr ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
        encoder.color_range = AVCOL_RANGE_MPEG;
        if (frames || hdr) {
            encoder.chroma_sample_location = AVCHROMA_LOC_LEFT;
        }
        if (hdr) {
            encoder.profile = AV_PROFILE_HEVC_MAIN_10;
        }
        // AV1 zachowuje jedną prezentację na próbkę MP4 w kolejności PTS.
        // Obsługa klatek B w HEVC zależy od generacji NVENC.
        encoder.max_b_frames = proxy || av1 || (hevc && nvenc) ? 0 : 3;
        if (av1) {
            encoder.profile = AV_PROFILE_AV1_MAIN;
            encoder.gop_size = 120;
        }
        if (proxy) {
            encoder.gop_size = 12;
        }
        encoder.flags |= AV_CODEC_FLAG_GLOBAL_HEADER | AV_CODEC_FLAG_FRAME_DURATION;

        if (timing) {
            const auto movieFrameTicks = timing->timescale / fps.numerator() * fps.denominator();
            if (av1) {
                // Koder AV1 dostaje okres nominalny. Dokładny czas próbki
                // końcowej ustala muxer po przeliczeniu do skali filmu.
                endTick = 1 + (timing->endTick - 1) / movieFrameTicks;
            } else {
                encoder.time_base = {1, timing->timescale};
                frameTicks = movieFrameTicks;
                endTick = timing->endTick;
                // Skrócona klatka musi być ostatnia także w kolejności DTS.
                if (*endTick % frameTicks != 0 || ((nvenc || hevc) && *endTick <= frameTicks)) {
                    encoder.max_b_frames = 0;
                }
            }
        }

        const auto setOption = [&](const char* key, const char* value) {
            checkInitialization(av_opt_set(encoder.priv_data, key, value, 0),
                                std::string("Ustawianie opcji ") + key + '=' + value + " kodera");
        };
        if (nvenc) {
            encoder.bit_rate = 0;
            if (!av1) {
                setOption("profile", hevc ? "main" : "high");
            }
            setOption("preset", "p4");
            setOption("tune", "hq");
            setOption("rc", "vbr");
            setOption("cq", "20");
            configuration = hevc || av1 ? "Main, P4, HQ, VBR CQ 20" : "High, P4, HQ, VBR CQ 20";
        } else if (av1) {
            encoder.bit_rate = 0;
            encoder.thread_count = 4;
            setOption("cpu-used", "8");
            setOption("crf", "30");
            setOption("row-mt", "1");
            setOption("lag-in-frames", "0");
            setOption("auto-alt-ref", "0");
            configuration = "Main, cpu-used 8, CRF 30, 4 wątki, GOP 120";
        } else if (hevc) {
            setOption("profile", hdr ? "main10" : "main");
            setOption("preset", "veryfast");
            setOption("crf", "22");
            // Punkty dostępu w MP4 muszą dać się zdekodować po skoku do końca.
            setOption("x265-params", "repeat-headers=0:open-gop=0");
            configuration = hdr ? "Main10, veryfast, CRF 22" : "Main, veryfast, CRF 22";
        } else {
            setOption("preset", "veryfast");
            setOption("crf", proxy ? "24" : "20");
            configuration = proxy ? "veryfast, CRF 24, GOP 12" : "veryfast, CRF 20";
        }
        const char* inputFormat = frames ? "D3D11 NV12" : hdr ? "YUV420p10" : "YUV420p";
        const char* color = !hdr ? "SDR Rec.709"
            : transfer == core::HdrTransfer::Pq ? "BT.2020 NCL PQ, zakres ograniczony"
                                                : "BT.2020 NCL HLG, zakres ograniczony";
        const auto opening = "Otwieranie (avcodec_open2, " + std::to_string(profile.width) + "×"
            + std::to_string(profile.height) + ", " + std::to_string(fps.numerator()) + "/"
            + std::to_string(fps.denominator()) + " kl./s, " + inputFormat + " " + color + ", " + configuration
            + ") kodera";
        if (nvenc) {
            NvencOpenLog diagnostics;
            Trace::event("encoder.avcodec_open2", "begin");
            const int result = avcodec_open2(&encoder, codec, nullptr);
            Trace::value("encoder.avcodec_open2.status", result);
            if (frames && Trace::enabled() && result >= 0) {
                Trace::value("encoder.max_b_frames", encoder.max_b_frames);
                Trace::value("encoder.has_b_frames", encoder.has_b_frames);
                Trace::value("encoder.delay", encoder.delay);
                for (const char* option : {"surfaces", "rc-lookahead", "delay"}) {
                    std::int64_t value = 0;
                    if (av_opt_get_int(encoder.priv_data, option, 0, &value) >= 0) {
                        Trace::value(option, value);
                    }
                }
            }
            if (result < 0) {
                auto message = nvencInitializationError(media::avError(opening + " " + codecName, result), result);
                if (*diagnostics.text()) {
                    message += "\nKomunikaty FFmpeg i sterownika:\n";
                    message += diagnostics.text();
                }
                throw NvidiaEncoderInitializationError(message);
            }
        } else {
            checkInitialization(avcodec_open2(&encoder, codec, nullptr), opening);
        }
        const bool hasGlobalConfiguration = encoder.extradata && encoder.extradata_size > 0;
        if (hevc && !hasGlobalConfiguration) {
            checkInitialization(AVERROR_INVALIDDATA,
                std::string("Brak globalnej konfiguracji ") + videoCodecName(videoCodec) + " w koderze");
        }
        awaitingAv1Configuration = av1 && !hasGlobalConfiguration;
        configuration += std::string(", ") + inputFormat + " " + color + ", maks. "
            + std::to_string(encoder.max_b_frames) + " kl. B";
        packet = media::makePacket();
        if (frames || hdr) {
            return;
        }

        // Bufor wejścia ma dopełnienie FFmpeg, niezależnie od układu wierszy CpuFrame.
        bgra = media::makeFrame();
        bgra->format = AV_PIX_FMT_BGRA;
        bgra->width = encoder.width;
        bgra->height = encoder.height;
        checkAv(av_frame_get_buffer(bgra.get(), 32), "Przydzielanie bufora BGRA dla kodera");

        yuv = media::makeFrame();
        yuv->format = encoder.pix_fmt;
        yuv->width = encoder.width;
        yuv->height = encoder.height;
        yuv->sample_aspect_ratio = encoder.sample_aspect_ratio;
        yuv->color_primaries = encoder.color_primaries;
        yuv->color_trc = encoder.color_trc;
        yuv->colorspace = encoder.colorspace;
        yuv->color_range = encoder.color_range;
        yuv->time_base = encoder.time_base;
        yuv->duration = 1;
        checkAv(av_frame_get_buffer(yuv.get(), 32), "Przydzielanie bufora YUV420p dla kodera");

        scaler.reset(sws_getContext(encoder.width, encoder.height, AV_PIX_FMT_BGRA,
                                    encoder.width, encoder.height, encoder.pix_fmt,
                                    SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (!scaler) {
            checkAv(AVERROR(EINVAL), "Tworzenie konwersji BGRA do YUV420p (sws_getContext)");
        }
        const auto* coefficients = sws_getCoefficients(SWS_CS_ITU709);
        checkAv(sws_setColorspaceDetails(scaler.get(), coefficients, 1, coefficients, 0,
                                        0, 1 << 16, 1 << 16),
                "Ustawianie konwersji Rec.709 (sws_setColorspaceDetails)");
    }

    void convert(const render::CpuFrame& frame)
    {
        const int rowSize = context->width * 4;
        if (frame.width != context->width || frame.height != context->height
            || frame.stride < rowSize) {
            throw std::invalid_argument("Rozmiar klatki BGRA nie odpowiada profilowi kodera.");
        }
        const auto required = static_cast<std::size_t>(frame.height - 1) * frame.stride + rowSize;
        if (frame.pixels.size() < required) {
            throw std::invalid_argument("Bufor klatki BGRA jest niepełny.");
        }
        for (int row = 0; row < frame.height; ++row) {
            std::memcpy(bgra->data[0] + static_cast<std::size_t>(row) * bgra->linesize[0],
                        frame.pixels.data() + static_cast<std::size_t>(row) * frame.stride,
                        rowSize);
        }
        checkAv(av_frame_make_writable(yuv.get()), "Udostępnianie klatki YUV420p do zapisu");
        const int lines = sws_scale(scaler.get(), bgra->data, bgra->linesize, 0, frame.height,
                                    yuv->data, yuv->linesize);
        checkAv(lines, "Konwersja klatki BGRA do YUV420p (sws_scale)");
        if (lines != frame.height) {
            throw std::runtime_error("Konwersja YUV420p zwróciła niepełną klatkę.");
        }
    }

    [[noreturn]] void codecFailure(const char* operation, int code) const
    {
        const auto message = media::avError(std::string(operation) + context->codec->name, code);
        if (usesNvenc && (context->codec_id == AV_CODEC_ID_HEVC || context->codec_id == AV_CODEC_ID_AV1)
            && code != AVERROR(ENOMEM)) {
            throw detail::NvencEncodeError(message);
        }
        if (context->pix_fmt == AV_PIX_FMT_D3D11
            && (code == AVERROR_EXTERNAL || code == AVERROR_UNKNOWN || code == AVERROR(ENODEV)
                || code == AVERROR(ENOSYS) || code == AVERROR(EINVAL))) {
            throw detail::D3D11ExportUnavailable(message);
        }
        throw std::runtime_error(message);
    }

    void extractAv1Configuration()
    {
        if (!av1ExtradataFilter) {
            const auto* filter = av_bsf_get_by_name("extract_extradata");
            if (!filter) {
                checkAv(AVERROR_BSF_NOT_FOUND, "Wyszukiwanie filtra extract_extradata dla AV1");
            }
            AVBSFContext* bsf = nullptr;
            checkAv(av_bsf_alloc(filter, &bsf), "Tworzenie filtra extract_extradata dla AV1");
            av1ExtradataFilter.reset(bsf);
            checkAv(avcodec_parameters_from_context(bsf->par_in, context.get()),
                    "Ustawianie parametrów AV1 dla filtra extract_extradata");
            bsf->time_base_in = context->time_base;
            checkAv(av_opt_set_int(bsf->priv_data, "remove", 0, 0), "Zachowanie nagłówków w pakiecie AV1");
            checkAv(av_bsf_init(bsf), "Inicjalizacja filtra extract_extradata dla AV1");
        }

        // extract_extradata zwraca jeden pakiet na wejście. Przy remove=0
        // zachowuje treść i znaczniki czasu, dodając znalezioną konfigurację jako side data.
        auto filtered = media::makePacket();
        checkAv(av_bsf_send_packet(av1ExtradataFilter.get(), packet.get()),
                "Przekazywanie pakietu AV1 do filtra extract_extradata");
        const int result = av_bsf_receive_packet(av1ExtradataFilter.get(), filtered.get());
        if (result < 0) {
            codecFailure("Odczyt pakietu AV1 po extract_extradata od ", result);
        }
        const int remaining = av_bsf_receive_packet(av1ExtradataFilter.get(), packet.get());
        if (remaining != AVERROR(EAGAIN)) {
            codecFailure("Nieprawidłowy stan filtra extract_extradata dla ",
                         remaining < 0 ? remaining : AVERROR_INVALIDDATA);
        }
        av_packet_move_ref(packet.get(), filtered.get());
    }

    void updateAv1Configuration()
    {
        if (!hasAv1PacketConfiguration(*packet)) {
            if (context->extradata && context->extradata_size > 0) {
                // Parametry strumienia MP4 skopiowano przed odebraniem pakietów.
                const auto size = static_cast<std::size_t>(context->extradata_size);
                auto* data = av_packet_new_side_data(packet.get(), AV_PKT_DATA_NEW_EXTRADATA, size);
                if (!data) {
                    checkAv(AVERROR(ENOMEM), "Przydzielanie konfiguracji AV1 w pakiecie");
                }
                std::memcpy(data, context->extradata, size);
            } else {
                extractAv1Configuration();
            }
        }
        if (hasAv1PacketConfiguration(*packet)) {
            awaitingAv1Configuration = false;
            av1ExtradataFilter.reset();
        }
    }

    int receive(const PacketSink& sink, bool& emitted)
    {
        for (;;) {
            Trace::event("encoder.avcodec_receive_packet", "begin");
            const int result = avcodec_receive_packet(context.get(), packet.get());
            Trace::value("encoder.avcodec_receive_packet.status", result);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
                return result;
            }
            if (result < 0) {
                codecFailure("Odbieranie pakietu (avcodec_receive_packet) od ", result);
            }
            if (awaitingAv1Configuration) {
                updateAv1Configuration();
            }
            // Jeden pakiet odpowiada jednemu obrazowi także po opróżnieniu kodera.
            if (packet->pts == AV_NOPTS_VALUE || packet->dts == AV_NOPTS_VALUE) {
                throw std::runtime_error(std::string("Brak PTS lub DTS w pakiecie od ") + context->codec->name);
            }
            if (context->codec_id == AV_CODEC_ID_AV1 && packet->dts != packet->pts) {
                codecFailure("Kolejność dekodowania AV1 nie zgadza się z prezentacją w pakiecie od ",
                             AVERROR_INVALIDDATA);
            }
            if (packet->pts < 0 || packet->pts % frameTicks != 0
                || (endTick && packet->pts >= *endTick)) {
                throw std::runtime_error(std::string("PTS poza siatką eksportu w pakiecie od ") + context->codec->name);
            }
            packet->duration = endTick
                ? std::min(frameTicks, *endTick - packet->pts) : frameTicks;
            packet->time_base = context->time_base;
            Trace::value("encoder.packet.pts", packet->pts);
            Trace::value("encoder.packet.dts", packet->dts);
            Trace::event("encoder.packetSink", "begin");
            sink(*packet);
            Trace::event("encoder.packetSink", "end");
            av_packet_unref(packet.get());
            emitted = true;
        }
    }

    void submit(const AVFrame* frame, const PacketSink& sink)
    {
        for (;;) {
            if (frame) {
                ++inputCalls;
            }
            Trace::event("encoder.avcodec_send_frame", frame ? "begin" : "begin flush");
            const int result = avcodec_send_frame(context.get(), frame);
            Trace::value("encoder.avcodec_send_frame.status", result);
            if (result != AVERROR(EAGAIN)) {
                if (result < 0) {
                    codecFailure("Przekazywanie klatki (avcodec_send_frame) do ", result);
                }
                if (frame) {
                    ++encodedFrames;
                }
                break;
            }
            bool emitted = false;
            const int status = receive(sink, emitted);
            if (status == AVERROR_EOF || !emitted) {
                throw std::runtime_error(std::string("Kolejna klatka została odrzucona przez ") + context->codec->name);
            }
        }
        bool emitted = false;
        const int status = receive(sink, emitted);
        if (status != (frame ? AVERROR(EAGAIN) : AVERROR_EOF)) {
            throw std::runtime_error(std::string("Nieprawidłowy stan po przekazaniu klatki do ") + context->codec->name);
        }
    }

    void submitTimed(AVFrame& frame, const PacketSink& sink)
    {
        if (finished || !sink) {
            throw std::logic_error("Kodowanie wymaga otwartego kodera i odbiorcy pakietów.");
        }
        if (endTick && nextPts >= *endTick) {
            throw std::out_of_range("Klatka zaczyna się po końcu filmu.");
        }
        const auto duration = endTick ? std::min(frameTicks, *endTick - nextPts) : frameTicks;
        if (nextPts > std::numeric_limits<std::int64_t>::max() - duration) {
            throw std::overflow_error("Przekroczono zakres PTS kodera obrazu.");
        }
        frame.pts = nextPts;
        frame.duration = duration;
        submit(&frame, sink);
        nextPts += duration;
    }

    std::unique_ptr<AVCodecContext, CodecDeleter> context;
    std::unique_ptr<SwsContext, ScalerDeleter> scaler;
    media::AvFrame bgra;
    media::AvFrame yuv;
    media::AvPacket packet;
    std::unique_ptr<AVBSFContext, BitstreamFilterDeleter> av1ExtradataFilter;
    std::uint64_t inputCalls = 0;
    std::uint64_t encodedFrames = 0;
    std::string configuration;
    std::int64_t nextPts = 0;
    std::int64_t frameTicks = 1;
    std::optional<std::int64_t> endTick;
    bool awaitingAv1Configuration = false;
    bool finished = false;
    const bool usesNvenc;
};

VideoEncoder::VideoEncoder(const core::Profile& profile) : impl_(std::make_unique<Impl>(profile)) {}
VideoEncoder::VideoEncoder(const core::Profile& profile, detail::VideoTiming timing)
    : VideoEncoder(profile, timing, VideoCodec::H264, false)
{
}
VideoEncoder::VideoEncoder(const core::Profile& profile, detail::VideoTiming timing, VideoCodec codec,
                           bool nvenc, AVBufferRef* frames, core::HdrTransfer transfer)
    : impl_(std::make_unique<Impl>(profile, timing, codec, nvenc, false, frames, transfer))
{
}
VideoEncoder::VideoEncoder(const core::Profile& profile, ProxyEncoding)
    : impl_(std::make_unique<Impl>(profile, std::nullopt, VideoCodec::H264, false, true)) {}

std::unique_ptr<VideoEncoder> VideoEncoder::forD3D11(const core::Profile& profile,
    detail::VideoTiming timing, AVBufferRef& frames, VideoCodec codec)
{
    return std::unique_ptr<VideoEncoder>(new VideoEncoder(profile, timing, codec, true, &frames));
}

VideoEncoder VideoEncoder::forProxy(const core::Profile& profile)
{
    return VideoEncoder(profile, ProxyEncoding{});
}

std::unique_ptr<VideoEncoder> VideoEncoder::forHdr(const core::Profile& profile,
    detail::VideoTiming timing, core::HdrTransfer transfer)
{
    if (media::avHdrTransfer(transfer) == AVCOL_TRC_UNSPECIFIED) {
        throw std::invalid_argument("HEVC HDR wymaga źródłowego transferu PQ lub HLG.");
    }
    return std::unique_ptr<VideoEncoder>(new VideoEncoder(profile, timing, VideoCodec::Hevc, false, nullptr, transfer));
}

VideoEncoder::~VideoEncoder() = default;

const AVCodecContext& VideoEncoder::context() const noexcept { return *impl_->context; }

std::string_view VideoEncoder::name() const noexcept { return impl_->context->codec->name; }

std::string_view VideoEncoder::parameters() const noexcept { return impl_->configuration; }

std::uint64_t VideoEncoder::inputCalls() const noexcept { return impl_->inputCalls; }

std::uint64_t VideoEncoder::encodedFrames() const noexcept { return impl_->encodedFrames; }

void VideoEncoder::encode(const render::CpuFrame& frame, const PacketSink& sink)
{
    auto& state = *impl_;
    if (state.finished || !sink || !state.yuv) {
        throw std::logic_error("Kodowanie wymaga otwartego kodera i odbiorcy pakietów.");
    }
    if (state.endTick && state.nextPts >= *state.endTick) {
        throw std::out_of_range("Klatka zaczyna się po końcu filmu.");
    }
    state.convert(frame);
    state.submitTimed(*state.yuv, sink);
}

void VideoEncoder::encodeHardware(AVFrame& frame, const PacketSink& sink)
{
    auto& state = *impl_;
    const auto& encoder = *state.context;
    if (!encoder.hw_frames_ctx || !frame.hw_frames_ctx
        || frame.hw_frames_ctx->data != encoder.hw_frames_ctx->data
        || frame.format != AV_PIX_FMT_D3D11 || !frame.data[0]
        || frame.width != encoder.width || frame.height != encoder.height) {
        throw std::invalid_argument("Klatka D3D11 nie pochodzi z puli powierzchni kodera.");
    }
    frame.sample_aspect_ratio = encoder.sample_aspect_ratio;
    frame.color_primaries = encoder.color_primaries;
    frame.color_trc = encoder.color_trc;
    frame.colorspace = encoder.colorspace;
    frame.color_range = encoder.color_range;
    frame.chroma_location = encoder.chroma_sample_location;
    frame.time_base = encoder.time_base;
    state.submitTimed(frame, sink);
}

void VideoEncoder::encodeHdr(AVFrame& frame, const PacketSink& sink)
{
    auto& state = *impl_;
    const auto& encoder = *state.context;
    if (encoder.pix_fmt != AV_PIX_FMT_YUV420P10LE || frame.format != encoder.pix_fmt
        || frame.width != encoder.width || frame.height != encoder.height
        || frame.color_primaries != encoder.color_primaries || frame.color_trc != encoder.color_trc
        || frame.colorspace != encoder.colorspace || frame.color_range != encoder.color_range) {
        throw std::invalid_argument("Klatka HEVC HDR nie odpowiada ustawieniom kodera Main10.");
    }
    frame.time_base = encoder.time_base;
    state.submitTimed(frame, sink);
}

void VideoEncoder::finish(const PacketSink& sink)
{
    auto& state = *impl_;
    if (state.finished || !sink) {
        throw std::logic_error("Opróżnianie wymaga otwartego kodera i odbiorcy pakietów.");
    }
    if (state.endTick && state.nextPts != *state.endTick) {
        throw std::logic_error("Brakuje klatek przed końcem filmu.");
    }
    state.finished = true;
    state.submit(nullptr, sink);
    if (state.awaitingAv1Configuration) {
        state.codecFailure("Brak konfiguracji sekwencji AV1 po opróżnieniu kodera ", AVERROR_INVALIDDATA);
    }
}

struct ProjectVideoRenderer::Impl {
    Impl(const core::ProjectEvaluator& project, const core::Profile& outputProfile,
         std::stop_token request)
        : evaluator(project), profile(outputProfile),
          count(core::frameIndexAtOrAfter(evaluator.endTime(), videoRate(profile))), stop(request)
    {
    }

    struct Input {
        media::VideoReader reader{true};
        std::filesystem::path path;
        int streamIndex = -1;
        std::optional<core::SourceFileStamp> stamp;
    };

    core::FramePlan planAt(std::int64_t index) const
    {
        checkCancellation(stop);
        if (index < 0 || index >= count) {
            throw std::out_of_range("Numer klatki leży poza zakresem eksportu.");
        }
        auto plan = evaluator.evaluateFrame(index);
        if (!plan) {
            throw std::logic_error("Brak planu obrazu dla klatki eksportu.");
        }
        return std::move(*plan);
    }

    std::optional<media::VideoFrame> readFrame(const core::PlannedClip& clip, std::size_t lane)
    {
        media::checkPlannedVideoSource(clip);
        auto& [reader, path, streamIndex, stamp] = inputs[lane];
        if (clip.sourcePath != path || clip.stream.index != streamIndex || stamp != clip.fileStamp) {
            streamIndex = -1;
            const auto file = clip.isStill ? media::checkSourceFile(clip.sourcePath, clip.fileStamp, true)
                                           : media::SourceFile{};
            if (clip.isStill && !file.stamp) {
                throw media::SourceFileError(file.error.toStdString());
            }
            if (!clip.isStill && clip.fileStamp) {
                media::requireSourceFile(clip.sourcePath, clip.availability, clip.fileStamp);
            }
            const auto opened = reader.openInterruptibly(clip.sourcePath, clip.stream.index, stop);
            checkCancellation(stop);
            if (!opened) {
                throw std::runtime_error(opened.error);
            }
            path = clip.sourcePath;
            streamIndex = clip.stream.index;
            stamp = clip.fileStamp;
        }
        auto read = media::readPlannedVideoFrame(reader, clip, stop);
        checkCancellation(stop);
        if (read.status == media::VideoReadStatus::Cancelled) {
            throw std::runtime_error("Anulowano odczyt obrazu do eksportu.");
        }
        return std::move(read.frame);
    }

    core::ProjectEvaluator evaluator;
    core::Profile profile;
    std::int64_t count;
    std::stop_token stop;
    std::array<Input, 4> inputs;
};

ProjectVideoRenderer::ProjectVideoRenderer(const core::Project& project, std::stop_token stop)
    : ProjectVideoRenderer(core::ProjectEvaluator(project), project.profile, stop)
{
}

ProjectVideoRenderer::ProjectVideoRenderer(const core::ProjectEvaluator& project,
                                           const core::Profile& profile, std::stop_token stop)
    : impl_(std::make_unique<Impl>(project, profile, stop))
{
}

ProjectVideoRenderer::~ProjectVideoRenderer() = default;

const core::Profile& ProjectVideoRenderer::profile() const noexcept { return impl_->profile; }
std::int64_t ProjectVideoRenderer::frameCount() const noexcept { return impl_->count; }

render::CpuFrame ProjectVideoRenderer::renderFrame(std::int64_t index)
{
    return renderFrame(index, true);
}

render::CpuFrame ProjectVideoRenderer::renderFrame(std::int64_t index, bool drawCaptions)
{
    auto& state = *impl_;
    auto plan = state.planAt(index);
    auto base = plan.video ? state.readFrame(plan.video->clip, 0) : std::nullopt;
    if (!base) {
        plan.video.reset();
    }
    auto frame = render::compositeDecodedCpuFrame(plan, base ? &*base : nullptr, drawCaptions,
        [&](const core::PlannedClip& clip, std::size_t layer) {
            return state.readFrame(clip, layer + 1);
        });
    if (frame.backgroundWarning) {
        throw std::runtime_error(std::string("Odmowa zapisu filmu bez zastosowanej maski usuwania tła. ")
            + frame.backgroundWarning);
    }
    return frame;
}

media::AvFrame ProjectVideoRenderer::renderHdrFrame(std::int64_t index, core::HdrTransfer transfer)
{
    auto& state = *impl_;
    auto plan = state.planAt(index);
    const auto& video = plan.video;
    if (plan.transition || std::ranges::any_of(plan.videoLayers, [](const auto& layer) { return bool(layer); })
        || (video && (video->effects.hasActiveEffects() || video->requiresTransformComposition()
                      || video->backgroundRemoval.active() || video->clip.isStill))) {
        throw std::invalid_argument("Plan klatki wymaga kompozycji niedostępnej w HEVC HDR. "
                                    "Usuń efekty lub wybierz kodek SDR.");
    }
    if (video) {
        const auto frame = state.readFrame(video->clip, 0);
        plan.profile.fit = video->fitOverride.value_or(plan.profile.fit);
        return render::renderHdrFrame(frame ? frame->image.get() : nullptr, video->clip.stream,
                                     plan.profile, video->geometry.rotationDegrees, transfer, state.stop);
    }
    return render::renderHdrFrame(nullptr, {}, plan.profile, 0, transfer, state.stop);
}

std::int64_t exportVideoOnly(const core::Project& project, const std::filesystem::path& target,
    const OutputTransaction::Verifier& verifier, std::span<const std::filesystem::path> protectedPaths,
    OutputOptions options, std::stop_token stop)
{
    checkCancellation(stop);
    if (!verifier) {
        throw std::invalid_argument("Eksport wymaga weryfikatora pliku wynikowego.");
    }
    ProjectVideoRenderer renderer(project, stop);
    const auto count = renderer.frameCount();
    if (count == 0) {
        throw std::invalid_argument("Projekt nie zawiera klatek do eksportu.");
    }
    std::vector<std::filesystem::path> paths(protectedPaths.begin(), protectedPaths.end());
    for (const auto& source : project.sources) {
        paths.push_back(source.path);
    }
    OutputTransaction output(target, paths, options);
    {
        VideoEncoder encoder(renderer.profile());
        Mp4Muxer muxer(output);
        const int stream = muxer.addStream(encoder.context());
        muxer.writeHeader();
        const VideoEncoder::PacketSink write = [&](AVPacket& packet) {
            checkCancellation(stop);
            muxer.writePacket(stream, packet);
        };
        for (std::int64_t index = 0; index < count; ++index) {
            encoder.encode(renderer.renderFrame(index), write);
        }
        checkCancellation(stop);
        encoder.finish(write);
        muxer.finish();
    }
    checkCancellation(stop);
    output.closeForVerification();
    checkCancellation(stop);
    output.verify(verifier);
    checkCancellation(stop);
    output.commit();
    return count;
}

} // namespace montaz::exporting
