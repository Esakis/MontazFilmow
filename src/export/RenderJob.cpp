#include "export/RenderJob.h"

#include "diagnostics/GpuExportTrace.h"
#include "storage/Srt.h"

#include "audio/AudioMixer.h"
#include "core/CueAnchor.h"
#include "core/Evaluate.h"
#include "core/Validate.h"
#include "export/AudioEncoder.h"
#include "export/Mp4Muxer.h"
#include "export/PacketCopier.h"
#include "export/VideoEncoder.h"
#include "gpu/CompositePass.h"
#include "gpu/EncoderSurface.h"
#include "gpu/VideoPass.h"
#include "media/AvSupport.h"
#include "media/HdrColor.h"
#include "media/Probe.h"
#include "media/ProbeInput.h"
#include "media/SourceFile.h"
#include "render/CaptionRaster.h"

#include <algorithm>
#include <deque>
#include <exception>
#include <limits>
#include <numeric>
#include <utility>

#include <QtCore/qtversion.h>
#include <QHash>
#include <QSet>

extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
}

namespace montaz::exporting {
namespace {

using Trace = diagnostics::GpuExportTrace;

using detail::D3D11ExportUnavailable;

void checkCancellation(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano eksport filmu.");
    }
}

bool muted(const core::Project& project, core::TrackKind kind)
{
    return std::ranges::find(project.tracks, kind, &core::Track::kind)->muted;
}

core::HdrTransfer checkHdrProject(const core::Project& project, CaptionMode captions, std::stop_token stop)
{
    if (project.hasVideoLayers() || !project.videoTransitions.empty()) {
        throw std::invalid_argument("HEVC HDR obsługuje V1 i proste cięcia. "
                                    "Usuń klipy V2/V3 i przejścia lub wybierz kodek SDR.");
    }
    if (muted(project, core::TrackKind::Video)) {
        throw std::invalid_argument("Ścieżka V1 jest wyciszona. Włącz V1 z klipami PQ lub HLG albo wybierz kodek SDR.");
    }
    if (captions == CaptionMode::BurnIn && !muted(project, core::TrackKind::Captions)) {
        const core::Rate fps(project.profile.fpsNum, project.profile.fpsDen);
        for (const auto& cue : project.cues) {
            checkCancellation(stop);
            if (render::captionHasInk(cue)) {
                const auto visible = core::visibleCueRange(project, cue);
                if (visible && core::frameIndexAtOrAfter(visible->start, fps)
                               < core::frameIndexAtOrAfter(visible->end, fps)) {
                    throw std::invalid_argument("HEVC HDR nie obsługuje wtapiania aktywnych napisów. "
                                                "Wybierz Osobny SRT albo Pomiń.");
                }
            }
        }
    }
    QHash<QString, const core::Source*> sources;
    for (const auto& source : project.sources) {
        sources.insert(QString::fromStdString(source.id).toLower(), &source);
    }
    QHash<QString, core::Source> probed;
    auto transfer = core::HdrTransfer::None;
    for (const auto& clip : project.clips) {
        checkCancellation(stop);
        if (clip.track != core::TrackKind::Video) {
            continue;
        }
        if (clip.effects.hasActiveEffects() || !clip.videoTransform.isIdentity()
            || !clip.transformKeyframes.empty() || clip.stabilization.curve || clip.backgroundRemoval.active()) {
            throw std::invalid_argument("HEVC HDR nie obsługuje aktywnych efektów, transformacji, stabilizacji ani "
                                        "usuwania tła. Wyłącz efekty i usuń te edycje albo wybierz kodek SDR.");
        }
        const auto key = QString::fromStdString(clip.sourceId).toLower();
        const auto* source = sources.value(key);
        if (source->isStill) {
            throw std::invalid_argument("HEVC HDR nie obsługuje zdjęć na V1. Usuń zdjęcia lub wybierz kodek SDR.");
        }
        auto stored = probed.constFind(key);
        if (stored == probed.cend()) {
            auto probe = media::probeInterruptibly(source->path, stop);
            checkCancellation(stop);
            if (!probe) {
                throw std::runtime_error("Nie można potwierdzić metadanych źródła HDR. " + probe.error);
            }
            stored = probed.insert(key, std::move(probe.source));
        }
        const auto stream = std::ranges::find(stored->streams, clip.streamIndex, &core::Stream::index);
        if (stream == stored->streams.end() || stream->kind != core::StreamKind::Video
            || media::hdrTransfer(stream->color) == core::HdrTransfer::None) {
            throw std::invalid_argument("HEVC HDR wymaga klipów PQ albo HLG na całej ścieżce V1. "
                                        "Usuń klipy SDR i klipy bez oznaczonego transferu lub wybierz kodek SDR.");
        }
        if (stream->color.primaries != AVCOL_PRI_BT2020 || stream->color.matrix != AVCOL_SPC_BT2020_NCL) {
            throw std::invalid_argument("HEVC HDR wymaga oznaczenia BT.2020 i macierzy BT.2020 NCL we wszystkich "
                                        "nagraniach. Sprawdź metadane źródeł lub wybierz kodek SDR.");
        }
        const auto current = media::hdrTransfer(stream->color);
        if (transfer != core::HdrTransfer::None && current != transfer) {
            throw std::invalid_argument("HEVC HDR wymaga jednolitego transferu. Rozdziel klipy PQ i HLG "
                                        "na osobne projekty lub wybierz kodek SDR.");
        }
        transfer = current;
    }
    if (transfer == core::HdrTransfer::None) {
        throw std::invalid_argument("Brak klipów PQ lub HLG na V1. Dodaj materiał HDR albo wybierz kodek SDR.");
    }
    return transfer;
}

bool hasTaggedHdr(const core::Project& project)
{
    QHash<QString, QSet<int>> hdrStreams;
    for (const auto& source : project.sources) {
        QSet<int> indices;
        for (const auto& stream : source.streams) {
            if (stream.kind == core::StreamKind::Video
                && media::hdrTransfer(stream.color) != core::HdrTransfer::None) {
                indices.insert(stream.index);
            }
        }
        if (media::hdrTransfer(source.color) != core::HdrTransfer::None) {
            if (const auto index = core::defaultStreamIndex(source, core::TrackKind::Video)) {
                indices.insert(*index);
            }
        }
        if (!indices.empty()) {
            hdrStreams.insert(QString::fromStdString(source.id).toLower(), std::move(indices));
        }
    }
    if (hdrStreams.empty()) {
        return false;
    }
    const auto hasHdr = [&](std::span<const core::Clip> clips) {
        return std::ranges::any_of(clips, [&](const core::Clip& clip) {
            const auto found = hdrStreams.constFind(QString::fromStdString(clip.sourceId).toLower());
            return clip.track == core::TrackKind::Video && found != hdrStreams.cend() && found->contains(clip.streamIndex);
        });
    };
    return (!muted(project, core::TrackKind::Video) && hasHdr(project.clips))
        || std::ranges::any_of(project.videoLayers, hasHdr);
}

bool measuredProject(const core::Project& project, CaptionMode captions)
{
    const auto& profile = project.profile;
    const auto fps = core::Rate(profile.fpsNum, profile.fpsDen);
    if (captions != CaptionMode::BurnIn || project.cues.empty()
        || profile.colorSpace != core::ColorSpace::SdrRec709
        || fps.denominator() != 1
        || !((profile.width == 1920 && profile.height == 1080 && fps.numerator() == 60)
             || (profile.width == 3840 && profile.height == 2160 && fps.numerator() == 30))) {
        return false;
    }
    if (std::ranges::any_of(project.tracks, [](const auto& track) {
            return track.muted && (track.kind == core::TrackKind::Video || track.kind == core::TrackKind::Captions);
        })) {
        return false;
    }
    std::vector<const core::Clip*> video;
    for (const auto& clip : project.clips) {
        if (clip.rateNum != clip.rateDen) {
            return false;
        }
        if (clip.track == core::TrackKind::Video) {
            if (!clip.effects.hasActiveEffects()) {
                return false;
            }
            video.push_back(&clip);
        }
    }
    if (video.size() != 2) {
        return false;
    }
    std::ranges::sort(video, {}, [](const auto* clip) { return clip->startUs; });
    const auto cut = core::clipEndTime(*video[0]);
    return core::PreciseTimeUs{video[0]->startUs, video[0]->startFraction} == core::PreciseTimeUs{}
        && cut == core::PreciseTimeUs{video[1]->startUs, video[1]->startFraction}
        && core::clipEndTime(*video[1]) == core::projectEndTime(project)
        && std::ranges::all_of(project.cues, [](const auto& cue) { return !cue.anchor; });
}

void checkMeasuredStream(const core::PlannedClip& clip, const core::Profile& profile, std::stop_token stop)
{
    const auto path = clip.sourcePath.u8string();
    const auto input = media::detail::openProbedInput(std::string(path.begin(), path.end()), {
        [](void* opaque) -> int { return static_cast<std::stop_token*>(opaque)->stop_requested(); }, &stop});
    checkCancellation(stop);
    if (input->pb && input->pb->error < 0) {
        throw media::AvInputError("Odczyt metadanych strumienia dla Auto D3D11/NVENC", input->pb->error);
    }
    if (clip.stream.index < 0 || static_cast<unsigned>(clip.stream.index) >= input->nb_streams) {
        throw D3D11ExportUnavailable("Brak wybranego strumienia obrazu dla Auto D3D11/NVENC.");
    }
    auto& stream = *input->streams[clip.stream.index];
    const auto& codec = *stream.codecpar;
    const auto sar = av_guess_sample_aspect_ratio(input.get(), &stream, nullptr);
    const auto fps = core::Rate(profile.fpsNum, profile.fpsDen);
    const AVRational expectedFps{static_cast<int>(fps.numerator()), static_cast<int>(fps.denominator())};
    if ((stream.disposition & AV_DISPOSITION_ATTACHED_PIC)
        || codec.codec_type != AVMEDIA_TYPE_VIDEO || codec.codec_id != AV_CODEC_ID_H264
        || codec.format != AV_PIX_FMT_YUV420P || codec.field_order != AV_FIELD_PROGRESSIVE
        || codec.width != profile.width || codec.height != profile.height
        || codec.color_range != AVCOL_RANGE_MPEG || codec.color_space != AVCOL_SPC_BT709
        || codec.color_trc != AVCOL_TRC_BT709 || codec.color_primaries != AVCOL_PRI_BT709
        || sar.num <= 0 || sar.num != sar.den || clip.stream.rotationDegrees != 0
        || clip.stream.color.hdr != core::HdrTransfer::None
        || av_packet_side_data_get(codec.coded_side_data, codec.nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX)
        || av_cmp_q(stream.avg_frame_rate, expectedFps) != 0
        || av_cmp_q(stream.r_frame_rate, expectedFps) != 0) {
        throw D3D11ExportUnavailable(
            "Auto D3D11/NVENC wymaga progresywnego H.264 YUV420p SDR Rec.709 w zakresie ograniczonym, "
            "z SAR 1:1, bez obrotu oraz z rozdzielczością i klatkażem profilu.");
    }
}

detail::VideoTiming movieTiming(const core::Profile& profile, core::PreciseTimeUs end)
{
    constexpr std::int64_t second = 1'000'000;
    constexpr auto maxScale = std::numeric_limits<int>::max();
    const auto fractionDen = std::int64_t{end.fraction.denominator()};
    const auto part = end.wholeUs % second * fractionDen + end.fraction.numerator();
    const auto divisor = std::gcd(part, second * fractionDen);
    const auto endDen = second * fractionDen / divisor;
    const auto fpsNum = core::Rate(profile.fpsNum, profile.fpsDen).numerator();
    const auto scaleFactor = endDen / std::gcd(endDen, fpsNum);
    if (fpsNum > maxScale / scaleFactor) {
        throw std::overflow_error("Podstawa czasu MP4 nie mieści dokładnego końca projektu.");
    }
    auto scale = fpsNum * scaleFactor;
    constexpr std::int64_t sampleRate = audio::AudioMixer::sampleRate;
    const auto audioFactor = sampleRate / std::gcd(scale, sampleRate);
    if (scale <= maxScale / audioFactor) {
        scale *= audioFactor;
    } else if (scale < 2 * sampleRate) {
        // Gdy pełna wspólna skala się nie mieści, zaokrąglenie długości
        // edycji w górę doda mniej niż pół próbki przy odczycie MP4.
        scale *= (2 * sampleRate + scale - 1) / scale;
    }
    const auto subsecond = part / divisor * (scale / endDen);
    const auto seconds = end.wholeUs / second;
    if (seconds > (std::numeric_limits<std::int64_t>::max() - subsecond) / scale) {
        throw std::overflow_error("Dokładny koniec projektu przekracza zakres czasu MP4.");
    }
    return {static_cast<int>(scale), seconds * scale + subsecond};
}

class PacketQueue {
public:
    void push(AVPacket& packet)
    {
        auto item = media::makePacket();
        av_packet_move_ref(item.get(), &packet);
        packets_.push_back(std::move(item));
    }

    [[nodiscard]] bool empty() const noexcept { return packets_.empty(); }
    [[nodiscard]] AVPacket& front() { return *packets_.front(); }

    void writeNext(Mp4Muxer& muxer, int stream)
    {
        muxer.writePacket(stream, front());
        packets_.pop_front();
    }

private:
    std::deque<media::AvPacket> packets_;
};

struct AttemptEncoders {
    RenderResult& result;
    std::unique_ptr<VideoEncoder> video;
    std::unique_ptr<AudioEncoder> audio;

    ~AttemptEncoders()
    {
        if (video) {
            result.videoEncoderCalls += video->inputCalls();
            result.videoEncoder.encodedFrames = video->encodedFrames();
            if (result.videoEncoder.route == VideoEncodeRoute::D3D11Nvenc) {
                result.videoEncoder.gpu.hardwareFrames = video->encodedFrames();
            }
        }
        if (audio) {
            result.audioEncoderCalls += audio->inputCalls();
        }
    }
};

class GpuProjectVideoRenderer {
public:
    GpuProjectVideoRenderer(const core::ProjectEvaluator& project, const core::Profile& profile,
                            std::stop_token stop, bool automatic)
        : surface(QSize(profile.width, profile.height), automatic), project_(project), stop_(stop),
          automatic_(automatic),
          video_(surface.device()), composite_(surface.device())
    {
    }

    media::AvFrame renderFrame(std::int64_t index, bool drawCaptions)
    {
        checkCancellation(stop_);
        auto plan = project_.evaluateFrame(index);
        if (!plan) {
            throw std::logic_error("Brak planu obrazu dla klatki eksportu D3D11.");
        }
        if (!drawCaptions) {
            plan->captions.clear();
        }

        gpu::VideoSurface rgb;
        AVRational sar{0, 1};
        QString error;
        if (plan->video) {
            const auto& clip = plan->video->clip;
            Trace::event("source.check", "begin");
            media::checkPlannedVideoSource(clip);
            Trace::event("source.check", "end");
            openSource(clip, plan->profile);
            Trace::event("source.readPlanned", "begin");
            const auto read = reader_.readPlanned(clip, gpu::D3D11Output::Surface, stop_);
            Trace::value("source.readPlanned.status", static_cast<int>(read.status));
            checkCancellation(stop_);
            if (read.status == media::VideoReadStatus::BeforeFirstFrame
                || read.status == media::VideoReadStatus::EndOfStream) {
                plan->video.reset();
            } else {
                const auto decoded = read.frame ? gpu::d3d11Surface(*read.frame) : std::nullopt;
                if (!decoded) {
                    if (automatic_ && reader_.hardwareFailure()) {
                        throw D3D11ExportUnavailable("Dekodowanie D3D11VA. " + read.error);
                    }
                    throw std::runtime_error("Brak klatki D3D11VA do eksportu. " + read.error);
                }
                ++decodedSurfaces_;
                const auto& frame = *decoded->frame;
                const auto& color = clip.stream.color;
                if (automatic_) {
                    if ((frame.flags & AV_FRAME_FLAG_CORRUPT) || frame.decode_error_flags) {
                        throw std::runtime_error("Dekoder zwrócił uszkodzoną klatkę źródłową.");
                    }
                    const auto* pool = frame.hw_frames_ctx
                        ? reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data) : nullptr;
                    if (!pool || pool->sw_format != AV_PIX_FMT_NV12
                        || frame.width != plan->profile.width || frame.height != plan->profile.height
                        || (frame.flags & AV_FRAME_FLAG_INTERLACED)
                        || frame.sample_aspect_ratio.num <= 0
                        || frame.sample_aspect_ratio.num != frame.sample_aspect_ratio.den
                        || frame.color_range != AVCOL_RANGE_MPEG || frame.colorspace != AVCOL_SPC_BT709
                        || frame.color_trc != AVCOL_TRC_BT709 || frame.color_primaries != AVCOL_PRI_BT709
                        || frame.crop_left || frame.crop_top || frame.crop_right || frame.crop_bottom) {
                        throw D3D11ExportUnavailable("Klatka D3D11VA nie odpowiada sprawdzonemu formatowi Auto.");
                    }
                }
                const int transfer = frame.color_trc == AVCOL_TRC_UNSPECIFIED
                    ? color.transfer.value_or(AVCOL_TRC_UNSPECIFIED) : frame.color_trc;
                const int primaries = frame.color_primaries == AVCOL_PRI_UNSPECIFIED
                    ? color.primaries.value_or(AVCOL_PRI_UNSPECIFIED) : frame.color_primaries;
                const bool standardGamut = primaries == AVCOL_PRI_UNSPECIFIED || primaries == AVCOL_PRI_BT709
                    || primaries == AVCOL_PRI_BT470BG || primaries == AVCOL_PRI_SMPTE170M;
                if (color.hdr != core::HdrTransfer::None || transfer == AVCOL_TRC_SMPTE2084
                    || transfer == AVCOL_TRC_ARIB_STD_B67 || !standardGamut) {
                    throw D3D11ExportUnavailable("D3D11/NVENC nie obsługuje mapowania HDR ani szerokiej gamy. "
                                                 "Wybierz Auto lub CPU do eksportu SDR.");
                }
                if (frame.crop_left || frame.crop_top || frame.crop_right || frame.crop_bottom) {
                    throw std::runtime_error("Eksport D3D11/NVENC nie obsługuje kadrowania w metadanych klatki.");
                }
                auto matrix = frame.colorspace;
                if (matrix == AVCOL_SPC_UNSPECIFIED) {
                    const int streamMatrix = color.matrix.value_or(AVCOL_SPC_UNSPECIFIED);
                    matrix = streamMatrix >= AVCOL_SPC_BT709 && streamMatrix < AVCOL_SPC_NB
                        && streamMatrix != AVCOL_SPC_UNSPECIFIED && streamMatrix != AVCOL_SPC_RESERVED
                        ? static_cast<AVColorSpace>(streamMatrix)
                        : (frame.width >= 1280 || frame.height > 576 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M);
                }
                const auto range = frame.color_range != AVCOL_RANGE_UNSPECIFIED ? frame.color_range
                    : color.range == AVCOL_RANGE_JPEG ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
                Trace::event("convertRgb", "begin");
                rgb = video_.convertRgb(*decoded, matrix, range, error);
                Trace::value("convertRgb.ok", bool(rgb.texture));
                if (!rgb.texture) {
                    if (automatic_ && video_.hardwareFailure()) {
                        throw D3D11ExportUnavailable("Konwersja klatki D3D11. " + error.toStdString());
                    }
                    throw std::runtime_error("Konwersja klatki do kompozycji D3D11 nie powiodła się. "
                        + error.toStdString());
                }
                ++decoderSurfaceCopies_;
                sar = frame.sample_aspect_ratio;
            }
        }
        Trace::event("composite.renderForExport", "begin");
        const auto output = composite_.renderForExport(*plan, rgb, sar.num, sar.den, error);
        Trace::value("composite.renderForExport.ok", bool(output.texture));
        if (!output.texture) {
            if (automatic_ && composite_.hardwareFailure()) {
                throw D3D11ExportUnavailable("Kompozycja obrazu D3D11. " + error.toStdString());
            }
            throw std::runtime_error("Kompozycja obrazu eksportu D3D11 nie powiodła się. " + error.toStdString());
        }
        Trace::event("EncoderSurface.convert", "begin");
        auto converted = [&] {
            try {
                return surface.convert(output, stop_);
            } catch (const std::runtime_error& failure) {
                checkCancellation(stop_);
                if (automatic_) {
                    throw D3D11ExportUnavailable(failure.what());
                }
                throw;
            }
        }();
        Trace::event("EncoderSurface.convert", "end");
        return converted;
    }

    [[nodiscard]] GpuExportReport report() const noexcept
    {
        const auto composite = composite_.counters();
        return {
            .adapterLuid = surface.adapterLuid(),
            .decodedSurfaces = decodedSurfaces_,
            .decoderSurfaceCopies = decoderSurfaceCopies_,
            .compositeFrames = composite.submittedFrames,
            .encoderSurfaceWrites = surface.writes(),
            .fullReadbacks = readbacksFromClosedReaders_ + reader_.readbackCount() + composite.fullReadbacks,
            .rgbUploads = composite.rgbUploads,
            .captionUploads = composite.captionUploads,
            .captionUploadBytes = composite.captionUploadBytes,
        };
    }

    gpu::EncoderSurface surface;

private:
    void openSource(const core::PlannedClip& clip, const core::Profile& profile)
    {
        if (clip.sourcePath == path_ && clip.stream.index == streamIndex_) {
            return;
        }
        if (automatic_) {
            checkMeasuredStream(clip, profile, stop_);
        }
        readbacksFromClosedReaders_ += reader_.readbackCount();
        const gpu::D3D11Options options{
            .adapterLuid = surface.adapterLuid(),
            .device = surface.device(),
            .primaryPreviewIndex = true,
            .openRequest = stop_,
            .requireHardware = true,
        };
        Trace::event("source.open", "begin");
        const auto opened = reader_.open(clip.sourcePath, clip.stream.index, options, stop_);
        Trace::value("source.open.ok", bool(opened));
        checkCancellation(stop_);
        if (!opened) {
            if (automatic_ && reader_.hardwareFailure()) {
                throw D3D11ExportUnavailable("Otwarcie dekodera D3D11VA. " + opened.error);
            }
            throw std::runtime_error("Otwieranie źródła eksportu D3D11VA. " + opened.error);
        }
        path_ = clip.sourcePath;
        streamIndex_ = clip.stream.index;
    }

    const core::ProjectEvaluator& project_;
    std::stop_token stop_;
    bool automatic_;
    gpu::D3D11Reader reader_;
    gpu::VideoPass video_;
    gpu::CompositePass composite_;
    std::filesystem::path path_;
    int streamIndex_ = -1;
    std::uint64_t decodedSurfaces_ = 0;
    std::uint64_t decoderSurfaceCopies_ = 0;
    std::uint64_t readbacksFromClosedReaders_ = 0;
};

ExportPlan fullRenderPlan(const std::string& reason)
{
    return {{ExportMode::Encode, reason}, {ExportMode::Encode, reason}};
}

} // namespace

RenderJob::RenderJob(core::Project project) : RenderJob(std::move(project), {}) {}

RenderJob::RenderJob(core::Project project, RenderSettings settings)
    : project_(std::move(project)), settings_(std::move(settings))
{
    if (settings_.preserveHdr && settings_.encoder.codec != VideoCodec::Hevc) {
        throw std::invalid_argument("Zachowanie HDR wymaga kodeka HEVC HDR. Wybierz HEVC HDR lub wyłącz zachowanie HDR.");
    }
    if (settings_.preserveHdr && (settings_.tryD3D11Nvenc
        || settings_.encoder.preference == EncoderPreference::Nvidia)) {
        throw std::invalid_argument("HEVC HDR wymaga kodowania Main10 przez libx265. Wybierz koder CPU lub Auto.");
    }
    if (!settings_.preserveHdr && settings_.mode == RenderMode::FullCpu
        && settings_.encoder.preference != EncoderPreference::Cpu) {
        throw std::invalid_argument("Tryb wzorcowy FullCpu wymaga kodera CPU.");
    }
    if (!videoCodecName(settings_.encoder.codec)) {
        throw std::invalid_argument("Nieobsługiwany kodek obrazu.");
    }
    if (settings_.tryD3D11Nvenc && (settings_.mode != RenderMode::FullRender
                                   || settings_.encoder.preference != EncoderPreference::Nvidia)) {
        throw std::invalid_argument("Próba D3D11/NVENC wymaga pełnego renderu i wyboru kodera NVIDIA.");
    }
}

RenderResult RenderJob::run(const std::filesystem::path& target, const Verifier& verifier,
                            std::span<const std::filesystem::path> protectedPaths,
                            OutputOptions options, std::stop_token stop,
                            const Progress& progress) const
{
    return run(target, verifier, protectedPaths, options, stop, progress, {});
}

RenderResult RenderJob::run(const std::filesystem::path& target, const Verifier& verifier,
                            std::span<const std::filesystem::path> protectedPaths,
                            OutputOptions options, std::stop_token stop,
                            const Progress& progress, const PlanChanged& planChanged) const
{
    return run(target, verifier, protectedPaths, options, stop, progress, planChanged, {});
}

RenderResult RenderJob::run(const std::filesystem::path& target, const Verifier& verifier,
                            std::span<const std::filesystem::path> protectedPaths,
                            OutputOptions options, std::stop_token stop, const Progress& progress,
                            const PlanChanged& planChanged, const EncoderChanged& encoderChanged) const
{
    const auto startedAt = diagnostics::MetricsClock::now();
    checkCancellation(stop);
    if (!verifier) {
        throw std::invalid_argument("Eksport wymaga weryfikatora pliku wynikowego.");
    }
    if (progress) {
        progress(0);
    }
    checkCancellation(stop);

    if (const auto validation = core::validateForExport(project_); !validation) {
        throw std::invalid_argument(validation.error);
    }
    const core::ProjectEvaluator project(project_);
    const bool stills = hasStillClips(project_);
    const bool transitioning = !project_.videoTransitions.empty();
    const bool layered = project_.hasVideoLayers();
    const bool removesBackground = std::ranges::any_of(project_.clipLanes(), [](const auto lane) {
        return std::ranges::any_of(lane, [](const auto& clip) { return clip.backgroundRemoval.active(); });
    });
    const bool usesLut = std::ranges::any_of(project_.clipLanes(), [](const auto lane) {
        return std::ranges::any_of(lane, [](const auto& clip) { return clip.effects.hasActiveLut(); });
    });
    const bool transformed = std::ranges::any_of(project_.clips, [](const core::Clip& clip) {
        return clip.track == core::TrackKind::Video
            && (!clip.transformKeyframes.empty() || !clip.videoTransform.isIdentity());
    });
    const bool stabilized = std::ranges::any_of(project_.clipLanes(), [](const auto lane) {
        return std::ranges::any_of(lane, [](const auto& clip) { return bool(clip.stabilization.curve); });
    });
    const bool omitAudio = (stills || layered) && std::ranges::none_of(project_.clips, [&](const core::Clip& clip) {
        return core::streamKindForTrack(clip.track) == core::StreamKind::Audio
            && !std::ranges::find(project_.tracks, clip.track, &core::Track::kind)->muted;
    });
    RenderResult result{
        project.endTime(),
        core::frameIndexAtOrAfter(project.endTime(), core::Rate(project_.profile.fpsNum, project_.profile.fpsDen)),
        omitAudio ? 0 : core::frameIndexAtOrAfter(project.endTime(), core::Rate(audio::AudioMixer::sampleRate, 1))
    };
    if (result.videoFrames <= 0 || (!omitAudio && result.audioSamples <= 0)) {
        throw std::invalid_argument("Projekt nie ma dodatniego czasu do eksportu.");
    }
    result.mode = settings_.mode;
    result.videoCodec = settings_.encoder.codec;
    const bool hdrToSdr = !settings_.preserveHdr && hasTaggedHdr(project_);
    if (hdrToSdr && settings_.tryD3D11Nvenc) {
        throw std::invalid_argument("D3D11/NVENC nie obsługuje mapowania HDR do SDR Rec.709. "
                                    "Wybierz Auto, CPU lub NVIDIA (NVENC z RAM).");
    }
    QSet<QString> used;
    for (const auto lane : project_.clipLanes()) {
        for (const auto& clip : lane) {
            used.insert(QString::fromStdString(clip.sourceId).toLower());
        }
    }
    std::vector<std::filesystem::path> paths(protectedPaths.begin(), protectedPaths.end());
    std::vector<std::shared_ptr<void>> sourceLeases;
    for (const auto& source : project_.sources) {
        checkCancellation(stop);
        const bool needed = used.contains(QString::fromStdString(source.id).toLower());
        const auto stamp = source.fileStamp ? source.fileStamp : source.stillFileStamp;
        const auto file = media::checkSourceFile(source.path, needed ? stamp : std::nullopt, needed);
        if (needed && !file.lease) {
            throw media::SourceFileError(file.error.toStdString());
        }
        if (needed) {
            sourceLeases.push_back(file.lease);
        }
        if (file.stamp) {
            paths.push_back(source.path);
        } else if (QString::fromStdWString(target.lexically_normal().generic_wstring()).compare(
                       QString::fromStdWString(source.path.lexically_normal().generic_wstring()),
                       Qt::CaseInsensitive) == 0) {
            throw OutputError("Cel wskazuje chroniony plik źródła. Wybierz inną nazwę.");
        }
    }
    if (settings_.preserveHdr) {
        result.hdrTransfer = checkHdrProject(project_, settings_.captions, stop);
    }
    std::unique_ptr<OutputTransaction> subtitles;
    if (settings_.captions == CaptionMode::SeparateSrt) {
        auto srtTarget = target;
        srtTarget.replace_extension(L".srt");
        auto srtProtected = paths;
        srtProtected.push_back(target);
        subtitles = storage::Srt::stage(project_, srtTarget, srtProtected, settings_.srtOutputOptions, stop);
        result.srtPath = subtitles->targetPath();
        paths.push_back(*result.srtPath);
    }
    int lastProgress = 0;
    bool reporting = false;
    Progress report;
    if (progress) {
        report = [&](int percent) {
            if (percent > lastProgress) {
                reporting = true;
                progress(percent);
                reporting = false;
                lastProgress = percent;
            }
        };
    }
    EncoderChanged reportEncoder;
    if (encoderChanged) {
        reportEncoder = [&](const EncoderReport& encoder) {
            reporting = true;
            encoderChanged(encoder);
            reporting = false;
        };
    }

    diagnostics::ExportMetrics metrics;
    metrics.profile = project_.profile;
    auto encoderSettings = settings_.encoder;
    bool automaticD3D11 = false;
    std::string gpuFallback;
    for (;;) {
        const auto attemptStartedAt = diagnostics::MetricsClock::now();
        const diagnostics::ExportWorkCounts before{
            result.videoEncoderCalls, result.audioEncoderCalls, result.videoCopiedPackets, result.audioCopiedPackets};
        checkCancellation(stop);
        OutputTransaction output(target, paths, options);
        result.attemptPaths.push_back(output.partialPath());
        if (result.attemptPaths.size() == 1) {
            result.plan = settings_.mode == RenderMode::Automatic
                ? ExportPlanner::plan(project_, settings_.captions, stop, encoderSettings.codec)
                : fullRenderPlan("Wybrano pełny render obrazu i dźwięku.");
            if (settings_.preserveHdr) {
                const char* transfer = result.hdrTransfer == core::HdrTransfer::Pq ? "PQ" : "HLG";
                result.plan.video = {ExportMode::Encode, std::string("HEVC Main10 na CPU, BT.2020 NCL, transfer ")
                    + transfer + ". Statyczne metadane masteringowe i poziomów światła źródeł nie są przenoszone."};
            } else if (hdrToSdr) {
                result.plan.video = {ExportMode::Encode, "Mapowanie HDR do SDR Rec.709 przez CPU."};
            }
            if (omitAudio) {
                result.plan.audio = {ExportMode::Omit, layered
                    ? "Projekt nie zawiera aktywnych klipów dźwięku."
                    : "Projekt ze zdjęciami bez aktywnych klipów dźwięku."};
            }
            if (removesBackground) {
                gpuFallback = "Usuwanie tła wymaga kompozycji CPU.";
            } else if (usesLut) {
                gpuFallback = "LUT 3D jest nakładana podczas kompozycji CPU.";
            } else if (transitioning) {
                gpuFallback = "Przejścia wymagają kompozycji CPU.";
            } else if (layered) {
                gpuFallback = "Ścieżki V2 i V3 są komponowane przez CPU.";
            } else if (stabilized) {
                gpuFallback = "Stabilizacja obrazu wymaga kompozycji CPU.";
            } else if (transformed) {
                gpuFallback = "Transformacja klipu wymaga kompozycji CPU.";
            } else if (stills && settings_.tryD3D11Nvenc) {
                gpuFallback = "Zdjęcia wymagają programowej kompozycji obrazu.";
            }
            automaticD3D11 = !settings_.preserveHdr && !hdrToSdr
                && !removesBackground && !usesLut && !transitioning && !layered && !stills
                && !transformed && !stabilized
                && settings_.mode == RenderMode::Automatic
                && settings_.encoder.preference == EncoderPreference::Auto && settings_.encoder.allowNvenc
                && !result.plan.video.canCopy() && !result.plan.audio.canCopy()
                && measuredProject(project_, settings_.captions);
            checkCancellation(stop);
            if (planChanged) {
                planChanged(result.plan, result.fallbackReason);
            }
            checkCancellation(stop);
        }
        Trace trace(settings_.tryD3D11Nvenc || automaticD3D11);
        try {
            Trace::frame(-1);
            Trace::event("renderAttempt", "begin");
            renderAttempt(output, project, result, stop, report, reportEncoder, automaticD3D11,
                          gpuFallback, encoderSettings);
            Trace::event("renderAttempt", "end");
        } catch (const D3D11ExportUnavailable& error) {
            if (reporting || !automaticD3D11) {
                throw;
            }
            checkCancellation(stop);
            output.rollback();
            gpuFallback = "Auto D3D11/NVENC: " + std::string(error.what());
            automaticD3D11 = false;
            if (encoderSettings.codec != VideoCodec::H264) {
                encoderSettings.preference = EncoderPreference::Cpu;
            }
            continue;
        } catch (const detail::NvencEncodeError& error) {
            if (reporting || encoderSettings.preference != EncoderPreference::Auto) {
                throw;
            }
            checkCancellation(stop);
            output.rollback();
            if (!gpuFallback.empty()) {
                gpuFallback += ' ';
            }
            gpuFallback += std::string("Kodowanie ") + videoCodecName(encoderSettings.codec)
                + " przez NVIDIA NVENC przerwano. " + error.what();
            automaticD3D11 = false;
            encoderSettings.preference = EncoderPreference::Cpu;
            continue;
        } catch (const CopyTimestampError& error) {
            if (reporting || (!result.plan.video.canCopy() && !result.plan.audio.canCopy())) {
                throw;
            }
            checkCancellation(stop);
            output.rollback();
            ++metrics.copyRetries;
            if (!result.videoEncoder.fallbackReason.empty()) {
                metrics.encoderFallbackReasons.push_back(result.videoEncoder.fallbackReason);
            }
            result.fallbackReason = error.what();
            const StreamDecision encodeAfterCopy{ExportMode::Encode,
                "Podczas kopiowania wykryto niezgodność czasu pakietów. Eksport ponowiono z kodowaniem."};
            if (result.plan.video.canCopy()) {
                result.plan.video = encodeAfterCopy;
            }
            if (result.plan.audio.canCopy()) {
                result.plan.audio = encodeAfterCopy;
            }
            if (planChanged) {
                planChanged(result.plan, result.fallbackReason);
            }
            continue;
        }

        checkCancellation(stop);
        Trace::event("output.closeForVerification", "begin");
        output.closeForVerification();
        Trace::event("output.closeForVerification", "end");
        checkCancellation(stop);
        result.outputPath = output.targetPath();
        Trace::event("output.verify", "begin");
        output.verify([&](const std::filesystem::path& path) { return verifier(path, result); });
        Trace::event("output.verify", "end");
        metrics.audioCopied = result.plan.audio.canCopy();
        if (result.plan.video.canCopy()) {
            metrics.videoPath = diagnostics::ExportVideoPath::PacketCopy;
        } else if (result.videoEncoder.route == VideoEncodeRoute::D3D11Nvenc) {
            metrics.videoPath = diagnostics::ExportVideoPath::FullD3D11Nvenc;
        } else if (result.videoEncoder.route == VideoEncodeRoute::NvencRam) {
            metrics.videoPath = diagnostics::ExportVideoPath::FullNvenc;
        } else {
            metrics.videoPath = diagnostics::ExportVideoPath::FullCpu;
        }
        if (!result.videoEncoder.fallbackReason.empty()) {
            metrics.encoderFallbackReasons.push_back(result.videoEncoder.fallbackReason);
        }
        metrics.totalWork = {
            result.videoEncoderCalls, result.audioEncoderCalls, result.videoCopiedPackets, result.audioCopiedPackets
        };
        metrics.successfulAttempt = {
            result.videoEncoderCalls - before.videoEncoderCalls,
            result.audioEncoderCalls - before.audioEncoderCalls,
            result.videoCopiedPackets - before.videoCopiedPackets,
            result.audioCopiedPackets - before.audioCopiedPackets
        };
        metrics.ffmpegVersion = av_version_info();
        metrics.qtVersion = qVersion();
        result.metrics.emplace(std::move(metrics));
        checkCancellation(stop);
        Trace::event("output.commit", "begin");
        if (subtitles) {
            output.commitWith(*subtitles);
        } else {
            output.commit();
        }
        Trace::event("output.commit", "end");
        const auto committedAt = diagnostics::MetricsClock::now();
        result.metrics->totalElapsed =
            std::chrono::duration_cast<diagnostics::MetricsDuration>(committedAt - startedAt);
        result.metrics->successfulAttemptElapsed =
            std::chrono::duration_cast<diagnostics::MetricsDuration>(committedAt - attemptStartedAt);
        break;
    }
    if (progress) {
        try {
            progress(100);
        } catch (...) {
            // Plik został już zatwierdzony.
        }
    }
    return result;
}

void RenderJob::renderAttempt(OutputTransaction& output, const core::ProjectEvaluator& project,
                              RenderResult& result, std::stop_token stop, const Progress& progress,
                              const EncoderChanged& encoderChanged, bool automaticD3D11,
                              const std::string& gpuFallback, const EncoderSettings& encoderSettings) const
{
    const auto timing = movieTiming(project_.profile, result.endTime);
    const std::string codecName = settings_.preserveHdr ? "HEVC HDR" : videoCodecName(encoderSettings.codec);
    result.videoEncoder = {.preference = settings_.encoder.preference};
    if (encoderSettings.codec != VideoCodec::H264 && settings_.tryD3D11Nvenc && !gpuFallback.empty()) {
        throw NvidiaEncoderInitializationError(
            "Trasa D3D11/NVENC dla " + codecName + " jest niedostępna. " + gpuFallback);
    }
    std::unique_ptr<GpuProjectVideoRenderer> gpuRenderer;
    AttemptEncoders encoders{result};
    std::unique_ptr<PacketCopier> copyVideo, copyAudio;
    std::unique_ptr<ProjectVideoRenderer> renderer;
    std::unique_ptr<audio::AudioMixer> mixer;
    if (result.plan.video.canCopy()) {
        copyVideo.reset(new PacketCopier(project_, PacketCopier::Kind::Video, result.endTime, stop));
    }
    if (result.plan.audio.canCopy()) {
        copyAudio.reset(new PacketCopier(project_, PacketCopier::Kind::Audio, result.endTime, stop));
    } else if (result.audioSamples > 0) {
        mixer = std::make_unique<audio::AudioMixer>(project, stop);
        if (mixer->endSample() != result.audioSamples) {
            throw std::logic_error("Koniec miksu nie zgadza się z osią eksportu.");
        }
        encoders.audio = std::make_unique<AudioEncoder>();
    }
    if (!copyVideo) {
        if (settings_.preserveHdr) {
            renderer = std::make_unique<ProjectVideoRenderer>(project, project_.profile, stop);
            encoders.video = VideoEncoder::forHdr(renderer->profile(), timing, result.hdrTransfer);
            result.videoEncoder.name = encoders.video->name();
            result.videoEncoder.parameters = encoders.video->parameters();
        } else if ((settings_.tryD3D11Nvenc && gpuFallback.empty()) || automaticD3D11) {
            if (!encoderSettings.allowNvenc) {
                throw NvidiaEncoderInitializationError("Dostęp do NVIDIA NVENC wyłączono dla tego zadania.");
            }
            try {
                Trace::event("GpuProjectVideoRenderer.open", "begin");
                gpuRenderer = std::make_unique<GpuProjectVideoRenderer>(project, project_.profile, stop, automaticD3D11);
                Trace::event("GpuProjectVideoRenderer.open", "end");
                encoders.video = VideoEncoder::forD3D11(project_.profile, timing, gpuRenderer->surface.frames(),
                                                        encoderSettings.codec);
            } catch (const std::runtime_error& error) {
                checkCancellation(stop);
                const auto message = "Inicjalizacja eksportu " + codecName + " przez D3D11/NVENC. " + error.what();
                if (automaticD3D11) {
                    throw D3D11ExportUnavailable(message);
                }
                throw NvidiaEncoderInitializationError(message);
            }
            result.videoEncoder.route = VideoEncodeRoute::D3D11Nvenc;
            result.videoEncoder.name = encoders.video->name();
            result.videoEncoder.parameters = encoders.video->parameters();
            result.videoEncoder.gpu = gpuRenderer->report();
        } else {
            renderer = std::make_unique<ProjectVideoRenderer>(project, project_.profile, stop);
            auto opened = [&] {
                try {
                    return EncoderFactory::open(renderer->profile(), timing, encoderSettings, stop);
                } catch (const std::runtime_error&) {
                    checkCancellation(stop);
                    if (settings_.encoder.preference == EncoderPreference::Auto
                        && encoderSettings.preference == EncoderPreference::Cpu) {
                        std::throw_with_nested(std::runtime_error(
                            "Nie udało się uruchomić kodera " + codecName
                            + " na CPU po przełączeniu z NVIDIA. " + gpuFallback));
                    }
                    throw;
                }
            }();
            result.videoEncoder = std::move(opened.report);
            result.videoEncoder.preference = settings_.encoder.preference;
            if (!gpuFallback.empty() && (encoderSettings.codec == VideoCodec::H264
                                         || settings_.encoder.preference == EncoderPreference::Auto)) {
                auto& reason = result.videoEncoder.fallbackReason;
                reason = reason.empty() ? gpuFallback : gpuFallback + " " + reason;
            }
            encoders.video = std::move(opened.encoder);
        }
        if (encoderChanged) {
            Trace::event("encoderChanged", "begin");
            encoderChanged(result.videoEncoder);
            Trace::event("encoderChanged", "end");
        }
    }
    checkCancellation(stop);
    Mp4Muxer muxer(output, timing.timescale, timing.endTick);
    const int videoStream = copyVideo ? copyVideo->addStream(muxer) : muxer.addStream(encoders.video->context());
    const int audioStream = copyAudio ? copyAudio->addStream(muxer)
        : encoders.audio ? muxer.addStream(encoders.audio->context()) : -1;
    Trace::event("muxer.writeHeader", "begin");
    muxer.writeHeader();
    Trace::event("muxer.writeHeader", "end");

    PacketQueue videoPackets, audioPackets;
    const VideoEncoder::PacketSink saveVideo = [&](AVPacket& packet) {
        checkCancellation(stop);
        videoPackets.push(packet);
    };
    const AudioEncoder::PacketSink saveAudio = [&](AVPacket& packet) {
        checkCancellation(stop);
        audioPackets.push(packet);
    };
    constexpr auto channels = audio::AudioMixer::channelCount;
    std::vector<float> pcm(encoders.audio ? static_cast<std::size_t>(encoders.audio->frameSize()) * channels : 0);
    auto incoming = (copyVideo || copyAudio) ? media::makePacket() : media::AvPacket{};
    std::int64_t frame = 0;
    std::int64_t sample = 0;
    bool videoFinished = false;
    bool audioFinished = audioStream < 0;
    const auto writeNext = [&](PacketQueue& packets, int stream, bool copied, std::uint64_t& count) {
        if (copied && settings_.rejectCopyAfterPackets
            && result.videoCopiedPackets + result.audioCopiedPackets == *settings_.rejectCopyAfterPackets) {
            packets.front().dts = AV_NOPTS_VALUE;
        }
        Trace::value("muxer.writePacket.stream", stream);
        Trace::event("muxer.writePacket", "begin");
        packets.writeNext(muxer, stream);
        Trace::event("muxer.writePacket", "end");
        if (copied) {
            ++count;
        }
    };
    for (;;) {
        // Napełniamy kolejkę tylko do najbliższego pakietu albo EOF.
        // Przeplatanie porównuje DTS z ostatecznymi podstawami czasu MP4.
        while (videoPackets.empty() && !videoFinished) {
            checkCancellation(stop);
            if (copyVideo) {
                videoFinished = !copyVideo->next(*incoming);
                if (!videoFinished) {
                    if (frame == result.videoFrames) {
                        throw CopyTimestampError("Pakiety H.264 wykraczają poza siatkę klatek filmu.");
                    }
                    saveVideo(*incoming);
                    ++frame;
                } else if (frame != result.videoFrames) {
                    throw CopyTimestampError("Liczba pakietów H.264 nie pokrywa siatki klatek filmu.");
                }
            } else if (frame == result.videoFrames) {
                Trace::frame(frame);
                Trace::event("video.finish", "begin");
                encoders.video->finish(saveVideo);
                Trace::event("video.finish", "end");
                videoFinished = true;
            } else if (gpuRenderer) {
                Trace::frame(frame);
                Trace::event("renderFrame", "begin");
                auto image = gpuRenderer->renderFrame(frame, settings_.captions == CaptionMode::BurnIn);
                Trace::event("renderFrame", "end");
                checkCancellation(stop);
                Trace::event("encodeHardware", "begin");
                encoders.video->encodeHardware(*image, saveVideo);
                Trace::event("encodeHardware", "end");
                ++frame;
            } else if (settings_.preserveHdr) {
                auto image = renderer->renderHdrFrame(frame, result.hdrTransfer);
                checkCancellation(stop);
                encoders.video->encodeHdr(*image, saveVideo);
                ++frame;
            } else {
                const auto image = renderer->renderFrame(frame, settings_.captions == CaptionMode::BurnIn);
                checkCancellation(stop);
                encoders.video->encode(image, saveVideo);
                ++frame;
            }
        }
        while (audioPackets.empty() && !audioFinished) {
            checkCancellation(stop);
            if (copyAudio) {
                audioFinished = !copyAudio->next(*incoming);
                if (!audioFinished) {
                    sample = std::min(result.audioSamples, incoming->pts + incoming->duration);
                    saveAudio(*incoming);
                }
            } else if (sample == result.audioSamples) {
                Trace::event("audio.finish", "begin");
                encoders.audio->finish(saveAudio);
                Trace::event("audio.finish", "end");
                audioFinished = true;
            } else {
                // Próbki pochodzą z osi projektu, niezależnie od DTS obrazu.
                // Mikser zachowuje fazę źródeł i dopełnia zakresy ciszą.
                const auto count = std::min<std::int64_t>(encoders.audio->frameSize(),
                                                          result.audioSamples - sample);
                const auto block = std::span(pcm).first(static_cast<std::size_t>(count) * channels);
                Trace::value("audio.sample", sample);
                Trace::event("audio.mix", "begin");
                const auto mix = mixer->readInto(sample, block, stop);
                Trace::value("audio.mix.ok", bool(mix));
                checkCancellation(stop);
                if (!mix) {
                    throw std::runtime_error(mix.error.empty() ? "Nie można zmiksować dźwięku." : mix.error);
                }
                Trace::event("audio.encode", "begin");
                encoders.audio->encode(block, saveAudio);
                Trace::event("audio.encode", "end");
                sample += count;
            }
        }
        checkCancellation(stop);
        if (videoPackets.empty() && audioPackets.empty()) {
            break;
        }
        if (audioPackets.empty() || (!videoPackets.empty()
            && muxer.compareDts(videoStream, videoPackets.front(), audioStream, audioPackets.front()) <= 0)) {
            writeNext(videoPackets, videoStream, bool(copyVideo), result.videoCopiedPackets);
        } else {
            writeNext(audioPackets, audioStream, bool(copyAudio), result.audioCopiedPackets);
        }
        if (progress) {
            const double imageFraction = static_cast<double>(frame) / static_cast<double>(result.videoFrames);
            const double audioFraction = audioStream < 0 ? 1.0
                : static_cast<double>(sample) / static_cast<double>(result.audioSamples);
            Trace::event("progress", "begin");
            progress(static_cast<int>(99 * std::clamp(std::min(imageFraction, audioFraction), 0.0, 1.0)));
            Trace::event("progress", "end");
        }
    }
    Trace::event("muxer.finish", "begin");
    muxer.finish();
    Trace::event("muxer.finish", "end");
    if (gpuRenderer) {
        result.videoEncoder.gpu = gpuRenderer->report();
    }
}

} // namespace montaz::exporting
