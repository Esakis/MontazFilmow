#pragma once

#include "core/Project.h"
#include "media/AvcPacket.h"
#include "media/ProbeInput.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

extern "C" {
#include <libavutil/intreadwrite.h>
#include <libavutil/macros.h>
#include <libavutil/mathematics.h>
}

namespace montaz::exporting::detail {

using namespace core;
using media::detail::AvcConfig;
using Tick = std::int64_t;
using Bytes = std::span<const std::uint8_t>;

inline constexpr AVRational samples{1, 48'000};
inline constexpr Tick aacFrame = 1024;

inline Tick sum(Tick a, Tick b)
{
    if ((b > 0 && a > std::numeric_limits<Tick>::max() - b)
        || (b < 0 && a < std::numeric_limits<Tick>::min() - b)) {
        throw std::overflow_error("Znaczniki czasu pakietów przekraczają zakres.");
    }
    return a + b;
}

inline bool validBase(AVRational base)
{
    return base.num > 0 && base.den > 0;
}

inline Bytes extradata(const AVCodecParameters& codec)
{
    if (!codec.extradata || codec.extradata_size <= 0) {
        return {};
    }
    return {codec.extradata, static_cast<std::size_t>(codec.extradata_size)};
}

struct TrackPackets {
    std::string error;
    bool timestampError = true;
    AVRational base{};
    Tick start = 0;
    Tick duration = 0;
    Tick expectedCount = 0;
    Tick count = 0;
    Tick firstDts = 0;
    Tick nextDts = 0;

    bool begin(const AVStream& stream)
    {
        base = stream.time_base;
        start = stream.start_time;
        duration = stream.duration;
        expectedCount = stream.nb_frames;
        if (!validBase(base) || start == AV_NOPTS_VALUE || duration <= 0) {
            error = "Brak dokładnego początku, czasu trwania lub podstawy czasu strumienia.";
            return false;
        }
        return true;
    }

    bool check(const AVPacket& packet)
    {
        if ((packet.flags & AV_PKT_FLAG_CORRUPT) || !packet.data || packet.size <= 0) {
            rejectInput("Kopiowany pakiet jest uszkodzony lub pusty.");
            return false;
        }
        if (packet.pts == AV_NOPTS_VALUE || packet.dts == AV_NOPTS_VALUE || packet.duration <= 0) {
            error = "Pakiet ma niepełne znaczniki czasu.";
            return false;
        }
        if (count == 0) {
            firstDts = packet.dts;
        } else if (packet.dts != nextDts) {
            error = "DTS pakietów mają lukę, nakładają się lub zmieniają kolejność.";
            return false;
        }
        nextDts = sum(packet.dts, packet.duration);
        ++count;
        return true;
    }

    bool finish()
    {
        if (!error.empty()) {
            return false;
        }
        if (count == 0 || (expectedCount > 0 && expectedCount != count)) {
            error = "Nie można potwierdzić kompletności pakietów strumienia.";
            return false;
        }
        return true;
    }

    void rejectInput(const char* reason)
    {
        error = reason;
        timestampError = false;
    }
};

inline bool square(AVRational sar)
{
    return sar.num == 0 || (validBase(sar) && sar.num == sar.den);
}

inline bool square(int num, int den) { return square({num, den}); }

inline bool rec709(const VideoColor& color)
{
    return color.hdr == HdrTransfer::None
        && color.primaries.value_or(AVCOL_PRI_BT709) == AVCOL_PRI_BT709
        && color.transfer.value_or(AVCOL_TRC_BT709) == AVCOL_TRC_BT709
        && color.matrix.value_or(AVCOL_SPC_BT709) == AVCOL_SPC_BT709
        && color.range.value_or(AVCOL_RANGE_MPEG) == AVCOL_RANGE_MPEG;
}

inline bool neutralDisplay(const AVCodecParameters& codec)
{
    constexpr std::array<std::int32_t, 9> identity{65536, 0, 0, 0, 65536, 0, 0, 0, 1 << 30};
    for (int i = 0; i < codec.nb_coded_side_data; ++i) {
        const auto& side = codec.coded_side_data[i];
        if (side.type == AV_PKT_DATA_CPB_PROPERTIES) {
            continue;
        }
        if (side.type != AV_PKT_DATA_DISPLAYMATRIX || side.size != sizeof(identity)
            || !side.data || std::memcmp(side.data, identity.data(), sizeof(identity)) != 0) {
            return false;
        }
    }
    return true;
}

struct VideoPackets : TrackPackets {
    AvcConfig config;
    std::vector<std::uint8_t> header;
    int profile = 0;
    int level = 0;
    int reorderDelay = 0;
    AVChromaLocation chroma{};
    Tick period = 0;
    Tick presentationEnd = 0;
    Tick nextPts = 0;
    std::set<Tick> pendingPts;

    void begin(const AVStream& stream, const Profile& output)
    {
        const auto& codec = *stream.codecpar;
        const auto bytes = extradata(codec);
        if (codec.codec_type != AVMEDIA_TYPE_VIDEO || codec.codec_id != AV_CODEC_ID_H264
            || (stream.disposition & (AV_DISPOSITION_ATTACHED_PIC | AV_DISPOSITION_DEPENDENT
                                      | AV_DISPOSITION_MULTILAYER))) {
            rejectInput("Wybrany strumień obrazu musi być ruchomym obrazem H.264.");
        } else if (codec.width != output.width || codec.height != output.height
                   || codec.width % 2 || codec.height % 2) {
            rejectInput("Rozdzielczość obrazu wymaga dopasowania do profilu.");
        } else if (!square(stream.sample_aspect_ratio) || !square(codec.sample_aspect_ratio)
                   || !neutralDisplay(codec)) {
            rejectInput("Proporcje piksela, obrót lub inne metadane wymagają przekształcenia obrazu.");
        } else if (codec.format != AV_PIX_FMT_YUV420P || codec.field_order != AV_FIELD_PROGRESSIVE
                   || codec.color_range != AVCOL_RANGE_MPEG || codec.color_space != AVCOL_SPC_BT709
                   || codec.color_primaries != AVCOL_PRI_BT709 || codec.color_trc != AVCOL_TRC_BT709) {
            rejectInput("Obraz musi być progresywny, 8-bitowy, 4:2:0, SDR Rec.709 w ograniczonym zakresie.");
        } else if (codec.codec_tag != MKTAG('a', 'v', 'c', '1') || codec.profile < 0 || codec.level <= 0
                   || bytes.size() > 2 * std::numeric_limits<std::uint16_t>::max() + 16) {
            rejectInput("Nie można potwierdzić stałej konfiguracji H.264 i danych extradata dla MP4.");
        } else if (TrackPackets::begin(stream)) {
            header.assign(bytes.begin(), bytes.end());
            if (!config.read(header)) {
                rejectInput("Nie można potwierdzić stałej konfiguracji H.264 i danych extradata dla MP4.");
                return;
            }
            const Rate fps(output.fpsNum, output.fpsDen);
            if (fps.numerator() > std::numeric_limits<int>::max()
                || fps.denominator() > std::numeric_limits<int>::max()) {
                error = "Klatkaż nie mieści się w podstawie czasu obrazu MP4.";
                return;
            }
            const AVRational frameTime{static_cast<int>(fps.denominator()),
                                       static_cast<int>(fps.numerator())};
            period = av_rescale_q(1, frameTime, base);
            if (period <= 0 || av_compare_ts(period, base, 1, frameTime) != 0
                || duration % period != 0) {
                error = "Czas obrazu nie odpowiada pełnym okresom klatkażu projektu.";
                return;
            }
            presentationEnd = sum(start, duration);
            nextPts = start;
            profile = codec.profile;
            level = codec.level;
            chroma = codec.chroma_location;
            reorderDelay = codec.video_delay;
        }
    }

    void read(const AVPacket& packet)
    {
        const bool first = count == 0;
        if (!check(packet)) {
            return;
        }
        if ((packet.flags & AV_PKT_FLAG_DISCARD) || packet.side_data_elems != 0
            || !config.checkPacket({packet.data, static_cast<std::size_t>(packet.size)}, first)
            || (first && !(packet.flags & AV_PKT_FLAG_KEY))) {
            rejectInput("Brak klatki kluczowej IDR na początku lub niepewna konfiguracja pakietów H.264.");
            return;
        }
        if ((first && packet.pts != start)
            || packet.duration != period || packet.pts < nextPts || packet.pts >= presentationEnd
            || packet.pts < packet.dts
            || media::detail::relativeTime(packet.pts, start) % period != 0
            || !pendingPts.insert(packet.pts).second) {
            error = "PTS lub DTS obrazu nie odpowiadają ciągłemu, stałemu klatkażowi projektu.";
            return;
        }
        // Pakiety z klatkami B przychodzą w kolejności dekodowania.
        while (!pendingPts.empty() && *pendingPts.begin() == nextPts) {
            pendingPts.erase(pendingPts.begin());
            nextPts = sum(nextPts, period);
        }
        if (pendingPts.size() > 64) {
            error = "Nie można potwierdzić kolejności prezentacji obrazu.";
        }
    }

    void finish()
    {
        if (TrackPackets::finish() && (nextPts != presentationEnd || count != duration / period)) {
            error = "Brak ciągłej siatki PTS obrazu do zadeklarowanego końca strumienia.";
        }
    }

    bool sameConfiguration(const VideoPackets& other) const
    {
        return header == other.header && profile == other.profile
            && level == other.level && chroma == other.chroma && reorderDelay == other.reorderDelay;
    }

    bool sameTiming(const VideoPackets& other) const
    {
        return av_cmp_q(base, other.base) == 0
            && media::detail::relativeTime(firstDts, start)
                == media::detail::relativeTime(other.firstDts, other.start);
    }

    bool compatibleWith(const VideoPackets& other) const
    {
        return sameConfiguration(other) && sameTiming(other);
    }
};

struct AudioPackets : TrackPackets {
    int initialPadding = 0;
    int trailingPadding = 0;
    Tick priming = 0;
    Tick discard = 0;
    Tick lastLength = 0;

    void begin(const AVStream& stream)
    {
        const auto& codec = *stream.codecpar;
        const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (codec.codec_type != AVMEDIA_TYPE_AUDIO || codec.codec_id != AV_CODEC_ID_AAC
            || codec.profile != AV_PROFILE_AAC_LOW || codec.sample_rate != 48'000
            || av_channel_layout_compare(&codec.ch_layout, &stereo) != 0
            || codec.codec_tag != MKTAG('m', 'p', '4', 'a')
            || (stream.disposition & AV_DISPOSITION_DEPENDENT)) {
            rejectInput("Dźwięk musi być zapisany jako AAC-LC stereo 48 kHz w konfiguracji dla MP4.");
            return;
        }
        constexpr std::array<std::uint8_t, 2> asc{0x11, 0x90};
        // Opcjonalne rozszerzenie syncExtensionType jawnie wyłącza SBR.
        constexpr std::array<std::uint8_t, 5> ascWithoutSbr{0x11, 0x90, 0x56, 0xe5, 0};
        const auto bytes = extradata(codec);
        // Preroll jednej ramki po skoku jest niezależny od primingu na początku.
        // Priming i dopełnienie sprawdzamy osobno według pakietów i ich PTS.
        if ((!std::ranges::equal(bytes, asc) && !std::ranges::equal(bytes, ascWithoutSbr))
            || (codec.frame_size != 0 && codec.frame_size != aacFrame)
            || codec.nb_coded_side_data != 0) {
            rejectInput("Nie można potwierdzić konfiguracji i długości ramek AAC.");
        } else if (codec.seek_preroll != 0 && codec.seek_preroll != aacFrame) {
            error = "Nieobsługiwane wyprzedzenie dekodowania AAC po skoku.";
        } else if (TrackPackets::begin(stream) && av_cmp_q(base, samples) != 0) {
            error = "Podstawa czasu AAC nie odpowiada dokładnej siatce próbek 48 kHz.";
        }
        initialPadding = codec.initial_padding;
        trailingPadding = codec.trailing_padding;
    }

    void read(const AVPacket& packet)
    {
        const bool first = count == 0;
        if (!check(packet)) {
            return;
        }
        if (packet.pts != packet.dts || packet.duration > aacFrame
            || (!first && (lastLength != aacFrame || discard != 0))) {
            error = "Ramki AAC mają zmieniony czas lub dopełnienie wewnątrz strumienia.";
            return;
        }
        if (packet.side_data_elems != 0) {
            std::size_t size = 0;
            const auto* side = av_packet_get_side_data(&packet, AV_PKT_DATA_SKIP_SAMPLES, &size);
            if (packet.side_data_elems != 1 || !side || size != 10 || side[8] != 0 || side[9] != 0) {
                rejectInput("Pakiet AAC ma nieobsługiwane informacje o pomijaniu próbek lub zmianie konfiguracji.");
                return;
            }
            const auto skip = AV_RL32(side);
            discard = AV_RL32(side + 4);
            if ((!first && skip != 0) || skip > aacFrame || discard >= aacFrame) {
                error = "Opóźnienie kodera lub dopełnienie AAC występuje poza bezpieczną granicą.";
                return;
            }
            if (first) {
                priming = skip;
            }
        }
        // MOV oznacza pakiet rozruchowy jako DISCARD mimo że dekoder
        // potrzebuje zawartych w nim danych. Dozwolony wyłącznie wtedy,
        // gdy skip_samples udowadnia, że cały pakiet poprzedza dźwięk.
        if ((packet.flags & AV_PKT_FLAG_DISCARD)
            && (!first || priming != aacFrame || packet.duration != aacFrame || discard != 0)) {
            error = "Znacznik pominięcia AAC nie odpowiada pełnej ramce opóźnienia kodera.";
            return;
        }
        lastLength = packet.duration;
    }

    void finish()
    {
        if (!TrackPackets::finish()) {
            return;
        }
        const Tick end = sum(start, duration);
        const Tick codedEnd = sum(sum(nextDts, -lastLength), aacFrame);
        const Tick padding = media::detail::relativeTime(codedEnd, end);
        if (sum(firstDts, priming) != start || (initialPadding != 0 && initialPadding != priming)
            || padding < 0 || padding >= aacFrame
            || (discard != 0 && discard != padding)
            || (trailingPadding != 0 && trailingPadding != padding)
            || (nextDts != end && nextDts != codedEnd)) {
            error = "Nie można uzgodnić początku AAC, opóźnienia kodera i końcowego dopełnienia z PTS.";
        }
    }
};

inline PreciseTimeUs startOf(const Clip& clip) { return {clip.startUs, clip.startFraction}; }

inline PreciseTimeUs sourceEndOf(const Clip& clip)
{
    return clip.metadataSourceEnd.value_or(PreciseTimeUs{clip.outUs, {}});
}

inline bool wholeUnchanged(const Clip& clip)
{
    return clip.inUs == 0 && !clip.frameRange && !clip.sourceAnchor && !clip.trimTiming
        && clip.rateNum == clip.rateDen;
}

inline const Stream& streamOf(const Source& source, int index)
{
    const auto stream = std::ranges::find(source.streams, index, &Stream::index);
    if (stream == source.streams.end()) {
        throw std::invalid_argument("Brak metadanych wybranego strumienia.");
    }
    return *stream;
}

inline bool timingMatches(const Stream& saved, const Stream& actual)
{
    return saved.kind == actual.kind
        && (saved.timeBaseNum == 0 || (saved.timeBaseDen > 0
            && av_cmp_q({saved.timeBaseNum, saved.timeBaseDen},
                        {actual.timeBaseNum, actual.timeBaseDen}) == 0))
        && (!saved.startUs || saved.startUs == actual.startUs)
        && (!saved.startPts || saved.startPts == actual.startPts)
        && (!saved.durationUs || saved.durationUs == actual.durationUs)
        && (!saved.durationTicks || saved.durationTicks == actual.durationTicks);
}

inline bool atCommonOrigin(const Source& timing, Tick pts, AVRational base)
{
    // Probe zaokrągla początek do µs. Dwa różne PTS mogą dać tę samą
    // mikrosekundę. Gdy tak jest, nie wolno wyzerować obu strumieni osobno.
    for (const auto& other : timing.streams) {
        if (other.kind != StreamKind::Other && other.startPts && other.startUs == 0
            && av_compare_ts(*other.startPts, {other.timeBaseNum, other.timeBaseDen}, pts, base) != 0) {
            return false;
        }
    }
    return true;
}

inline std::string idKey(Id id)
{
    for (char& digit : id) {
        if (digit >= 'A' && digit <= 'F') {
            digit = static_cast<char>(digit - 'A' + 'a');
        }
    }
    return id;
}

} // namespace montaz::exporting::detail
