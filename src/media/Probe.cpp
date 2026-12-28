#include "media/Probe.h"
#include "media/HdrColor.h"
#include "media/StillImage.h"
#include <QFileInfo>
#include "media/ProbeInput.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

extern "C" {
#include <libavutil/avstring.h>
#include <libavutil/display.h>
#include <libavutil/mathematics.h>
}

namespace montaz::media {
namespace {

bool validRatio(AVRational ratio) noexcept
{
    return ratio.num > 0 && ratio.den > 0;
}

AVRational videoRate(AVFormatContext& input, AVStream& stream)
{
    const auto fallback = validRatio(stream.avg_frame_rate)
        ? stream.avg_frame_rate : av_guess_frame_rate(&input, &stream, nullptr);
    if (stream.index != 0 || stream.codecpar->codec_id != AV_CODEC_ID_H264
        || !av_match_name("mov", input.iformat->name)
        || stream.nb_frames <= 0 || stream.duration <= 0 || !validRatio(stream.time_base)) {
        return fallback;
    }

    const auto* tag = av_dict_get(input.metadata, detail::mp4VideoRateTag, nullptr, 0);
    if (!tag) {
        return fallback;
    }
    const std::string_view value(tag->value);
    const auto separator = value.find('/');
    if (separator == value.npos) {
        return fallback;
    }
    const auto* slash = value.data() + separator;
    const auto* end = value.data() + value.size();
    AVRational rate{};
    const auto numerator = std::from_chars(value.data(), slash, rate.num);
    const auto denominator = std::from_chars(slash + 1, end, rate.den);
    if (numerator.ec != std::errc{} || numerator.ptr != slash
        || denominator.ec != std::errc{} || denominator.ptr != end || !validRatio(rate)) {
        return fallback;
    }
    // Ostatnia klatka może być skrócona. Jej początek musi leżeć
    // przed końcem strumienia, a następny takt siatki na końcu lub za nim.
    const AVRational period{rate.den, rate.num};
    if (av_compare_ts(stream.nb_frames - 1, period, stream.duration, stream.time_base) >= 0
        || av_compare_ts(stream.nb_frames, period, stream.duration, stream.time_base) < 0) {
        return fallback;
    }
    return rate;
}

std::optional<core::TimeUs> timestampUs(std::int64_t timestamp, AVRational timeBase)
{
    if (timestamp == AV_NOPTS_VALUE || !validRatio(timeBase)) {
        return std::nullopt;
    }

    const auto value = av_rescale_q(timestamp, timeBase, AVRational{1, AV_TIME_BASE});
    if (value == AV_NOPTS_VALUE) {
        throw std::overflow_error("Czas strumienia przekracza zakres mikrosekund.");
    }
    return value;
}

core::TimeUs endTime(core::TimeUs start, core::TimeUs duration)
{
    if (start > std::numeric_limits<core::TimeUs>::max() - duration) {
        throw std::overflow_error("Koniec źródła przekracza zakres czasu.");
    }
    return start + duration;
}

int rotationDegrees(const AVCodecParameters& codec)
{
    const auto* sideData = av_packet_side_data_get(
        codec.coded_side_data, codec.nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    std::int32_t matrix[9];
    if (!sideData || !sideData->data || sideData->size < sizeof(matrix)) {
        return 0;
    }

    std::memcpy(matrix, sideData->data, sizeof(matrix));
    const double counterclockwise = av_display_rotation_get(matrix);
    if (!std::isfinite(counterclockwise)) {
        return 0;
    }
    const int clockwise = static_cast<int>(std::lround(-counterclockwise));
    return (clockwise + 360) % 360;
}

core::VideoColor videoColor(const AVCodecParameters& codec)
{
    core::VideoColor color;
    if (codec.color_primaries != AVCOL_PRI_UNSPECIFIED) {
        color.primaries = codec.color_primaries;
    }
    if (codec.color_trc != AVCOL_TRC_UNSPECIFIED) {
        color.transfer = codec.color_trc;
    }
    if (codec.color_space != AVCOL_SPC_UNSPECIFIED) {
        color.matrix = codec.color_space;
    }
    if (codec.color_range != AVCOL_RANGE_UNSPECIFIED) {
        color.range = codec.color_range;
    }
    color.hdr = hdrTransfer(codec.color_trc);
    return color;
}

core::Stream readStream(AVFormatContext& input, AVStream& stream)
{
    core::Stream metadata;
    const auto& codec = *stream.codecpar;
    metadata.index = stream.index;
    metadata.isDefault = (stream.disposition & AV_DISPOSITION_DEFAULT) != 0;
    metadata.isAttachedPicture = (stream.disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
    if (validRatio(stream.time_base)) {
        metadata.timeBaseNum = stream.time_base.num;
        metadata.timeBaseDen = stream.time_base.den;
        metadata.startUs = timestampUs(stream.start_time, stream.time_base);
        if (metadata.startUs) {
            metadata.startPts = stream.start_time;
        }
        if (stream.duration >= 0) {
            metadata.durationUs = timestampUs(stream.duration, stream.time_base);
            metadata.durationTicks = stream.duration;
        }
    }

    if (codec.codec_type == AVMEDIA_TYPE_AUDIO) {
        metadata.kind = core::StreamKind::Audio;
        metadata.sampleRate = codec.sample_rate;
        metadata.channels = codec.ch_layout.nb_channels;
    } else if (codec.codec_type == AVMEDIA_TYPE_VIDEO) {
        metadata.width = codec.width;
        metadata.height = codec.height;
        metadata.rotationDegrees = rotationDegrees(codec);
        metadata.color = videoColor(codec);
        const auto sar = av_guess_sample_aspect_ratio(&input, &stream, nullptr);
        if (validRatio(sar)) {
            metadata.sarNum = sar.num;
            metadata.sarDen = sar.den;
        }
        if (!metadata.isAttachedPicture) {
            metadata.kind = core::StreamKind::Video;
            const auto fps = videoRate(input, stream);
            if (validRatio(fps)) {
                metadata.fpsNum = fps.num;
                metadata.fpsDen = fps.den;
            }
        }
    }
    return metadata;
}

} // namespace

namespace detail {

AvInput openProbedInput(const std::string& utf8Path, AVIOInterruptCB interrupt, bool shareDelete)
{
    auto input = openInterruptibleInput(utf8Path, interrupt, shareDelete);
    const int streamInfo = avformat_find_stream_info(input.get(), nullptr);
    if (streamInfo < 0) {
        throw AvInputError("Nie udało się odczytać metadanych strumieni (avformat_find_stream_info) "
                           "pliku „" + utf8Path + "”", streamInfo);
    }
    return input;
}

void readStreams(core::Source& source, AVFormatContext& input)
{
    source.streams.reserve(input.nb_streams);
    for (unsigned i = 0; i < input.nb_streams; ++i) {
        source.streams.push_back(readStream(input, *input.streams[i]));
    }
}

core::TimeUs relativeTime(core::TimeUs time, core::TimeUs origin)
{
    if ((origin < 0 && time > std::numeric_limits<core::TimeUs>::max() + origin)
        || (origin > 0 && time < std::numeric_limits<core::TimeUs>::min() + origin)) {
        throw std::overflow_error("Przesunięcie względem początku źródła przekracza zakres czasu.");
    }
    return time - origin;
}

void readTiming(core::Source& source, const AVFormatContext& input)
{
    if (input.start_time != AV_NOPTS_VALUE) {
        source.containerStartUs = input.start_time;
    }
    if (input.duration >= 0) {
        source.containerDurationUs = input.duration;
    }

    auto origin = source.containerStartUs;
    for (const auto& stream : source.streams) {
        if (stream.kind != core::StreamKind::Other && stream.startUs
            && (!origin || *stream.startUs < *origin)) {
            origin = stream.startUs;
        }
    }
    source.ptsOriginUs = origin.value_or(0);

    if (source.containerDurationUs) {
        const auto containerOffset = relativeTime(
            source.containerStartUs.value_or(source.ptsOriginUs), source.ptsOriginUs);
        source.durationUs = endTime(containerOffset, *source.containerDurationUs);
    }
    for (auto& stream : source.streams) {
        if (stream.startUs) {
            stream.startUs = relativeTime(*stream.startUs, source.ptsOriginUs);
        }
        if (stream.kind != core::StreamKind::Other && stream.durationUs) {
            source.durationUs = std::max(source.durationUs,
                                        endTime(stream.startUs.value_or(0), *stream.durationUs));
        }
    }
}

} // namespace detail

namespace {

void readVideoSummary(core::Source& source, std::vector<std::string>& warnings)
{
    const auto defaultVideo = core::defaultStreamIndex(source, core::TrackKind::Video);
    for (const auto& stream : source.streams) {
        if (stream.kind != core::StreamKind::Video) {
            continue;
        }
        if (defaultVideo == stream.index) {
            source.width = stream.width;
            source.height = stream.height;
            source.rotationDegrees = stream.rotationDegrees;
            source.fpsNum = stream.fpsNum;
            source.fpsDen = stream.fpsDen;
            source.sarNum = stream.sarNum;
            source.sarDen = stream.sarDen;
            source.color = stream.color;
        }
        auto warning = hdrWarning(stream.color);
        if (!warning.empty() && std::find(warnings.begin(), warnings.end(), warning) == warnings.end()) {
            warnings.push_back(std::move(warning));
        }
    }
}

} // namespace

std::string hdrWarning(const core::VideoColor& color)
{
    const auto transfer = hdrTransfer(color);
    if (transfer == core::HdrTransfer::None) {
        return {};
    }
    const std::string name = transfer == core::HdrTransfer::Pq ? "PQ" : "HLG";
    const std::string prefix = "Wykryto HDR (" + name + "). ";
    const int primaries = color.primaries.value_or(AVCOL_PRI_UNSPECIFIED);
    const int matrix = color.matrix.value_or(AVCOL_SPC_UNSPECIFIED);
    if ((primaries != AVCOL_PRI_BT2020 && primaries != AVCOL_PRI_UNSPECIFIED)
        || (matrix != AVCOL_SPC_BT2020_NCL && matrix != AVCOL_SPC_UNSPECIFIED && matrix != AVCOL_SPC_RGB)) {
        return prefix + "Sprawdź metadane. Podgląd HDR wymaga barw BT.2020 oraz macierzy BT.2020 NCL dla YUV.";
    }
    return prefix + "Podgląd i domyślny eksport mapują obraz do SDR Rec.709. "
        + (primaries == AVCOL_PRI_BT2020 && matrix == AVCOL_SPC_BT2020_NCL
            ? "Aby zachować " + name + ", wybierz HEVC HDR."
            : "HEVC HDR wymaga źródła z oznaczeniem BT.2020 NCL.");
}

ProbeResult probe(const std::filesystem::path& path)
{
    return probeInterruptibly(path, {});
}

ProbeResult probeInterruptibly(const std::filesystem::path& path, std::stop_token stop)
{
    ProbeResult result;
    result.source.path = path;
    if (isStillImagePath(path)) {
        try {
            const auto image = readStillImage(path, stop);
            auto& source = result.source;
            source.isStill = true;
            source.durationUs = core::defaultStillDurationUs;
            source.width = image.width();
            source.height = image.height();
            source.streams.push_back(core::Stream{
                .index = 0, .kind = core::StreamKind::Video, .isDefault = true,
                .startUs = 0, .durationUs = core::defaultStillDurationUs,
                .timeBaseNum = 1, .timeBaseDen = 1'000'000,
                .width = image.width(), .height = image.height(), .startPts = 0
            });
            source.availability = core::SourceAvailability::Available;
        } catch (const std::exception& error) {
            result.source.availability = QFileInfo::exists(QString::fromStdWString(path.wstring()))
                ? core::SourceAvailability::Unreadable : core::SourceAvailability::Missing;
            result.error = error.what();
        }
        return result;
    }
    std::string utf8Path;
    try {
        const auto encoded = path.u8string();
        utf8Path.assign(encoded.begin(), encoded.end());
        const AVIOInterruptCB interrupt{
            [](void* opaque) -> int { return static_cast<std::stop_token*>(opaque)->stop_requested(); },
            &stop
        };
        const auto input = detail::openProbedInput(utf8Path, interrupt);

        core::Source source{.id = result.source.id, .path = path};
        detail::readStreams(source, *input);
        if (!core::defaultStreamIndex(source, core::TrackKind::Video)
            && !core::defaultStreamIndex(source, core::TrackKind::Original)) {
            result.source.availability = core::SourceAvailability::Unreadable;
            result.error = "Plik „" + utf8Path + "” nie zawiera strumienia obrazu ani dźwięku.";
            return result;
        }

        detail::readTiming(source, *input);
        readVideoSummary(source, result.warnings);
        source.availability = core::SourceAvailability::Available;
        result.source = std::move(source);
    } catch (const AvInputError& error) {
        result.source.availability = error.code() == AVERROR(ENOENT)
            ? core::SourceAvailability::Missing : core::SourceAvailability::Unreadable;
        result.error = error.what();
    } catch (const std::filesystem::filesystem_error&) {
        result.source.availability = core::SourceAvailability::Unreadable;
        result.error = "Nie można odczytać ścieżki pliku jako poprawnego tekstu Unicode.";
    } catch (const std::overflow_error& error) {
        result.source.availability = core::SourceAvailability::Unreadable;
        result.error = "Nie udało się odczytać czasu źródła „" + utf8Path + "”. " + error.what();
    }
    return result;
}

} // namespace montaz::media
