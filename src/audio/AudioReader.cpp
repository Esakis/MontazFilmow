#include "audio/AudioReader.h"
#include "media/ProbeInput.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <new>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <utility>

extern "C" {
#include <libavutil/avstring.h>
#include <libavutil/mathematics.h>
#include <libswresample/swresample.h>
}

namespace montaz::audio {
namespace {

using Sample = std::int64_t;
using media::avError;
using media::detail::relativeTime;

constexpr int blockFrames = 4096;
constexpr int maxFrameSamples = 65'536;
constexpr int maxChannels = 64;
constexpr int minInputRate = 1000;
constexpr int maxInputRate = 768'000;
constexpr Sample seekAhead = AudioReader::sampleRate;
constexpr Sample preroll = AudioReader::sampleRate / 2;
constexpr Sample minPreroll = AudioReader::sampleRate / 8;
constexpr Sample maxPreroll = 2 * AudioReader::sampleRate;
constexpr int seekPacketBudget = 4096;
constexpr int mp3ReservoirWarmupPackets = 8;
constexpr AVRational outputTimeBase{1, AudioReader::sampleRate};
constexpr const char* cancelledOpen = "Anulowano otwieranie dźwięku.";

struct Cancelled {};
struct UnverifiedLanding {};

enum class SeekKind { None, MovAac, WavPcm, Mp3 };

struct SeekAnchor {
    Sample pts;
    Sample sample;
    std::int64_t bytePosition;
    int packetSize;
};

struct SeekPreroll {
    Sample target;
    std::optional<SeekAnchor> mp3Anchor;
    int packetsLeft = seekPacketBudget;
    int mp3Packets = 0;
    bool firstPacket = true;

    [[nodiscard]] bool warmingMp3Reservoir() const noexcept
    {
        return mp3Anchor && mp3Packets > 0 && mp3Packets <= mp3ReservoirWarmupPackets;
    }
};

void checkAv(int result, std::string_view operation)
{
    if (result < 0) {
        throw std::runtime_error(avError(operation, result));
    }
}

Sample checkedAdd(Sample a, Sample b)
{
    if ((b > 0 && a > std::numeric_limits<Sample>::max() - b)
        || (b < 0 && a < std::numeric_limits<Sample>::min() - b)) {
        throw std::overflow_error("Pozycja próbki dźwięku przekracza zakres.");
    }
    return a + b;
}

Sample checkedRescale(Sample value, AVRational from, AVRational to, AVRounding rounding)
{
    if (value == AV_NOPTS_VALUE) {
        throw std::overflow_error("Znacznik czasu dźwięku przekracza zakres przeliczenia.");
    }
    const Sample scaled = av_rescale_q_rnd(value, from, to, rounding);
    if (scaled == AV_NOPTS_VALUE) {
        throw std::overflow_error("Nie można przeliczyć znacznika czasu dźwięku.");
    }
    return scaled;
}

struct SamplePosition {
    Sample whole;
    Sample remainder = 0;
    Sample denominator = 1;

    [[nodiscard]] Sample ceilAfter(Sample count, int rate) const
    {
        const Sample frames = checkedRescale(count, {1, rate}, outputTimeBase, AV_ROUND_DOWN);
        const Sample fraction = (count % rate * AudioReader::sampleRate) % rate;
        // denominator <= INT_MAX * 125, rate <= maxInputRate.
        const Sample extra = av_rescale_rnd(remainder * rate + fraction * denominator, 1,
                                           denominator * rate, AV_ROUND_UP);
        return checkedAdd(checkedAdd(whole, frames), extra);
    }

    [[nodiscard]] Sample ceil() const { return checkedAdd(whole, remainder != 0); }
};

Sample positiveRemainder(Sample value, int denominator)
{
    const Sample remainder = value % denominator;
    return remainder < 0 ? remainder + denominator : remainder;
}

// Zachowujemy ułamek PTS przy przenoszeniu znacznika na wspólną oś Probe.
SamplePosition samplePosition(Sample pts, AVRational timeBase, core::TimeUs offsetUs)
{
    const Sample ptsWhole = checkedRescale(pts, timeBase, outputTimeBase, AV_ROUND_DOWN);
    const Sample offsetWhole = checkedRescale(offsetUs, {1, AV_TIME_BASE}, outputTimeBase,
                                             AV_ROUND_DOWN);
    const Sample numerator = Sample{timeBase.num} * AudioReader::sampleRate;
    const Sample ptsFraction = positiveRemainder(pts, timeBase.den)
        * (numerator % timeBase.den) % timeBase.den;
    // 48 000 / 1 000 000 = 6 / 125.
    const Sample offsetFraction = positiveRemainder(offsetUs, 125) * 6 % 125;
    const Sample denominator = Sample{timeBase.den} * 125;
    const Sample fraction = ptsFraction * 125 + offsetFraction * timeBase.den;
    return {checkedAdd(checkedAdd(ptsWhole, offsetWhole), fraction / denominator),
            fraction % denominator, denominator};
}

bool validRange(Sample first, std::size_t count)
{
    return count <= static_cast<std::uint64_t>(std::numeric_limits<Sample>::max())
        && first <= std::numeric_limits<Sample>::max() - static_cast<Sample>(count);
}

struct Layout {
    AVChannelLayout value{};
    ~Layout() { av_channel_layout_uninit(&value); }
};

struct ResamplerDeleter {
    void operator()(SwrContext* context) const noexcept { swr_free(&context); }
};

using Resampler = std::unique_ptr<SwrContext, ResamplerDeleter>;

Resampler makeResampler(const AVFrame& frame)
{
    Layout input;
    if (frame.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
        av_channel_layout_default(&input.value, frame.ch_layout.nb_channels);
    } else {
        checkAv(av_channel_layout_copy(&input.value, &frame.ch_layout),
                "Kopiowanie układu kanałów (av_channel_layout_copy)");
    }
    const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    SwrContext* context = nullptr;
    checkAv(swr_alloc_set_opts2(&context, &stereo, AV_SAMPLE_FMT_FLT, AudioReader::sampleRate,
                               &input.value, static_cast<AVSampleFormat>(frame.format),
                               frame.sample_rate, 0, nullptr),
            "Ustawianie formatu dźwięku (swr_alloc_set_opts2)");
    Resampler resampler(context);
    if (frame.ch_layout.nb_channels == 1) {
        const double monoToStereo[] = {1., 1.};
        checkAv(swr_set_matrix(resampler.get(), monoToStereo, 1),
                "Ustawianie konwersji mono do stereo (swr_set_matrix)");
    }
    checkAv(swr_init(resampler.get()), "Inicjalizacja konwersji dźwięku (swr_init)");
    return resampler;
}

} // namespace

struct AudioReader::State {
    // Tokeny muszą żyć także podczas zamykania wejścia FFmpeg.
    std::stop_token shutdown;
    std::stop_token request;
    media::AvInput input;
    media::AvDecoder decoder;
    media::AvPacket packet;
    media::AvFrame frame;
    std::filesystem::path path;
    int streamIndex = -1;
    AVRational timeBase{};
    Sample rawStart = 0;
    core::TimeUs timeOffsetUs = 0;
    bool movAac = false;
    std::optional<Sample> movAacEndPts;
    std::optional<Sample> knownEnd;
    SeekKind seekKind = SeekKind::None;
    AudioReaderStats stats;
    std::optional<SeekPreroll> seeking;
    std::optional<SeekAnchor> wavOrigin;
    std::array<std::optional<SeekAnchor>, 256> mp3Anchors{};
    std::optional<Sample> originPts;
    int originRate = 0;
    bool originSeen = false;
    bool continuousGrid = true;

    bool packetPending = false;
    bool demuxEnded = false;
    bool flushSent = false;
    bool decoderEnded = false;
    bool restart = false;
    std::string error;

    Resampler resampler;
    Layout inputLayout;
    int inputRate = 0;
    int inputFormat = AV_SAMPLE_FMT_NONE;
    SamplePosition segmentStart{0};
    std::optional<Sample> anchorPts;
    Sample anchorInput = 0;
    Sample segmentInput = 0;
    Sample segmentOutput = 0;
    int frameOffset = 0;
    int frameLimit = 0;

    std::array<float, blockFrames * channelCount> block{};
    Sample blockBegin = 0;
    Sample blockEnd = 0;
    int blockOffset = 0;
    Sample discardedThrough = std::numeric_limits<Sample>::min();

    void open(const std::filesystem::path& sourcePath, std::optional<int> stream,
              bool allowMissingStream = false);
    void inspectSeekPacket();
    void resetAfterSeek();
    [[nodiscard]] AudioSeekFallback seek(Sample target, bool scanMp3Packets);
    void decodeFrame();
    [[nodiscard]] int usableFrameSamples(Sample pts) const;
    [[nodiscard]] SamplePosition position(Sample pts) const;
    [[nodiscard]] bool followsSegment(Sample pts);
    void startSegment(Sample pts);
    void convertFrame();
    void drainSegment();
    void publish(int frames);
    [[nodiscard]] bool advance();
    void read(Sample first, std::span<float> destination);

    [[nodiscard]] bool interrupted() const noexcept
    {
        return shutdown.stop_requested() || request.stop_requested();
    }

    void checkInterrupted() const
    {
        if (interrupted()) {
            throw Cancelled{};
        }
    }
};

void AudioReader::State::open(const std::filesystem::path& sourcePath, std::optional<int> selected,
                              bool allowMissingStream)
{
    checkInterrupted();
    const auto encoded = sourcePath.u8string();
    const std::string utf8Path(encoded.begin(), encoded.end());
    const AVIOInterruptCB interrupt{[](void* opaque) -> int {
        return static_cast<const State*>(opaque)->interrupted();
    }, this};
    input = media::detail::openProbedInput(utf8Path, interrupt);
    path = std::filesystem::u8path(input->url);

    core::Source source{.id = {}};
    media::detail::readStreams(source, *input);
    if (!selected) {
        selected = core::defaultStreamIndex(source, core::TrackKind::Original);
    }
    if (!selected) {
        return;
    }
    const auto metadata = std::find_if(source.streams.begin(), source.streams.end(),
        [selected](const core::Stream& stream) {
            return selected == stream.index && stream.kind == core::StreamKind::Audio;
        });
    if (metadata == source.streams.end()) {
        if (allowMissingStream) {
            return;
        }
        throw std::runtime_error("Brak strumienia dźwięku o indeksie " + std::to_string(*selected)
                                 + " w pliku „" + utf8Path + "”.");
    }

    media::detail::readTiming(source, *input);
    streamIndex = metadata->index;
    const auto& stream = *input->streams[streamIndex];
    timeBase = stream.time_base;
    if (timeBase.num <= 0 || timeBase.den <= 0) {
        throw std::runtime_error("Strumień dźwięku ma nieprawidłową podstawę czasu.");
    }
    if (metadata->startUs == 0) {
        // Gdy audio wyznacza początek źródła, jego pierwszy PTS ma pozycję 0
        // również wtedy, gdy Probe zaokrągliło ten PTS do mikrosekund.
        rawStart = stream.start_time;
    } else {
        timeOffsetUs = relativeTime(0, source.ptsOriginUs);
    }
    if (metadata->startUs) {
        segmentStart = position(stream.start_time);
    }

    // MOV może zapisać końcowe dopełnienie AAC jako skrócony czas strumienia
    // albo skrócony czas ostatniego pakietu. FFmpeg usuwa skip/discard side data
    // podczas dekodowania, w tym priming AAC i dopełnienie MP3 z nagłówka Xing/LAME.
    movAac = stream.codecpar->codec_id == AV_CODEC_ID_AAC
        && av_match_name("mov", input->iformat->name);
    if (movAac && stream.start_time != AV_NOPTS_VALUE && stream.duration > 0) {
        movAacEndPts = checkedAdd(stream.start_time, stream.duration);
        knownEnd = position(*movAacEndPts).ceil();
    }
    if (input->pb && (input->pb->seekable & AVIO_SEEKABLE_NORMAL)) {
        const auto codec = stream.codecpar->codec_id;
        const int bits = av_get_exact_bits_per_sample(codec);
        if (movAac && stream.codecpar->profile == AV_PROFILE_AAC_LOW) {
            seekKind = SeekKind::MovAac;
        } else if (av_match_name("wav", input->iformat->name) && bits > 0 && bits % 8 == 0
                   && stream.codecpar->block_align > 0
                   && Sample{bits / 8} * stream.codecpar->ch_layout.nb_channels
                       == stream.codecpar->block_align) {
            seekKind = SeekKind::WavPcm;
            if (stream.duration > 0) {
                const Sample start = stream.start_time == AV_NOPTS_VALUE ? 0 : stream.start_time;
                knownEnd = position(checkedAdd(start, stream.duration)).ceil();
            }
        } else if (av_match_name("mp3", input->iformat->name) && codec == AV_CODEC_ID_MP3) {
            seekKind = SeekKind::Mp3;
            input->flags &= ~AVFMT_FLAG_FAST_SEEK;
        }
    }
    decoder = media::openDecoder(*stream.codecpar, timeBase);
    decoder->err_recognition |= AV_EF_EXPLODE;
    decoder->max_samples = Sample{maxFrameSamples} * maxChannels;
    frame = media::makeFrame();
    packet = media::makePacket();
    checkInterrupted();
}

void AudioReader::State::inspectSeekPacket()
{
    if (seeking && seeking->firstPacket) {
        seeking->firstPacket = false;
        const Sample pts = packet->pts;
        const auto& mp3 = seeking->mp3Anchor;
        if (pts == AV_NOPTS_VALUE || (mp3 && (pts != mp3->pts
            || packet->pos != mp3->bytePosition || packet->size != mp3->packetSize))) {
            throw UnverifiedLanding{};
        }
        const Sample at = position(pts).ceil();
        if (at < seeking->target - maxPreroll || at > seeking->target - minPreroll) {
            throw UnverifiedLanding{};
        }
        if (seekKind == SeekKind::MovAac) {
            const auto* entry = packet->dts == AV_NOPTS_VALUE ? nullptr
                : avformat_index_get_entry_from_timestamp(input->streams[streamIndex], packet->dts,
                                                          AVSEEK_FLAG_BACKWARD);
            if (!entry || entry->timestamp != packet->dts
                || entry->pos != packet->pos) {
                throw UnverifiedLanding{};
            }
        }
        if (seekKind == SeekKind::WavPcm) {
            const auto& codec = *input->streams[streamIndex]->codecpar;
            if (!wavOrigin || packet->pos < wavOrigin->bytePosition || pts < wavOrigin->pts) {
                throw UnverifiedLanding{};
            }
            const auto bytes = packet->pos - wavOrigin->bytePosition;
            const auto ticks = relativeTime(pts, wavOrigin->pts);
            if (bytes % codec.block_align != 0
                || av_compare_ts(bytes / codec.block_align, {1, originRate}, ticks, timeBase) != 0) {
                throw UnverifiedLanding{};
            }
        }
    }
    if (seeking || packet->pos < 0 || packet->pts == AV_NOPTS_VALUE) {
        return;
    }
    if (seekKind == SeekKind::WavPcm && !wavOrigin) {
        wavOrigin = SeekAnchor{packet->pts, 0, packet->pos, packet->size};
    }
    if (seekKind == SeekKind::Mp3) {
        const Sample at = position(packet->pts).ceil();
        const Sample interval = at / preroll;
        auto& entry = mp3Anchors[positiveRemainder(interval, static_cast<int>(mp3Anchors.size()))];
        if (!entry || entry->sample / preroll != interval || at < entry->sample) {
            entry = SeekAnchor{packet->pts, at, packet->pos, packet->size};
        }
    }
}

void AudioReader::State::resetAfterSeek()
{
    avcodec_flush_buffers(decoder.get());
    av_packet_unref(packet.get());
    av_frame_unref(frame.get());
    resampler.reset();
    packetPending = demuxEnded = flushSent = decoderEnded = false;
    frameOffset = frameLimit = blockOffset = 0;
    blockBegin = blockEnd = 0;
    discardedThrough = std::numeric_limits<Sample>::min();
}

AudioSeekFallback AudioReader::State::seek(Sample target, bool scanMp3Packets)
{
    if (seekKind == SeekKind::None) {
        return AudioSeekFallback::UnsupportedInput;
    }
    // Pierwsza ramka z odczytu ciągłego uwzględnia rzeczywisty priming i edit list.
    if (!originSeen && !restart) {
        static_cast<void>(advance());
    }
    if (!originPts || !continuousGrid || originRate < minInputRate || originRate > maxInputRate
        || timeBase.den % (Sample{timeBase.num} * originRate) != 0) {
        return AudioSeekFallback::UnverifiedTimestamp;
    }
    try {
        const Sample origin = position(*originPts).ceil();
        if (target < std::numeric_limits<Sample>::min() + maxPreroll
            || target - preroll <= origin) {
            return AudioSeekFallback::NearStart;
        }
        const Sample delta = relativeTime(target - preroll, origin);
        Sample ticks = checkedAdd(*originPts, checkedRescale(delta, outputTimeBase, timeBase,
                                                          AV_ROUND_DOWN));
        std::optional<SeekAnchor> mp3;
        bool scannedMp3 = false;
        if (seekKind == SeekKind::Mp3) {
            // PTS przybliżonego TOC Xing może wyglądać poprawnie po lądowaniu
            // w innej ramce. Używamy tylko punktów odczytanych z pliku.
            for (const auto& entry : mp3Anchors) {
                if (entry && entry->sample >= target - maxPreroll && entry->sample <= target - preroll
                    && (!mp3 || entry->pts > mp3->pts)) {
                    mp3 = entry;
                }
            }
            if (!mp3 && scanMp3Packets && !restart && target - preroll > blockEnd) {
                // Dla zimnego odczytu MP3 zachowaj prawdziwe PTS demuksera.
                // Przejdź do kotwicy bez dekodowania pomijanych pakietów.
                resetAfterSeek();
                restart = true;
                for (;;) {
                    checkInterrupted();
                    const int read = av_read_frame(input.get(), packet.get());
                    checkInterrupted();
                    if (read < 0) {
                        return AudioSeekFallback::MissingMp3Anchor;
                    }
                    if (packet->stream_index == streamIndex && packet->pts != AV_NOPTS_VALUE
                        && packet->size > 0 && !(packet->flags & AV_PKT_FLAG_CORRUPT)
                        && packet->pos >= 0 && position(packet->pts).ceil() >= target - preroll) {
                        mp3 = SeekAnchor{packet->pts, position(packet->pts).ceil(),
                                         packet->pos, packet->size};
                        seeking = SeekPreroll{target, mp3};
                        inspectSeekPacket();
                        ++seeking->mp3Packets;
                        packetPending = true;
                        scannedMp3 = true;
                        break;
                    }
                    av_packet_unref(packet.get());
                }
            }
            if (!mp3) {
                return AudioSeekFallback::MissingMp3Anchor;
            }
            ticks = mp3->pts;
        }
        if (!scannedMp3) {
            if (mp3 && av_add_index_entry(input->streams[streamIndex], mp3->bytePosition,
                                         mp3->pts, mp3->packetSize, 0, AVINDEX_KEYFRAME) < 0) {
                return AudioSeekFallback::MissingMp3Anchor;
            }
            restart = true;
            ++stats.seekCalls;
            const int result = av_seek_frame(input.get(), streamIndex, ticks, AVSEEK_FLAG_BACKWARD);
            checkInterrupted();
            if (result < 0) {
                return AudioSeekFallback::DemuxSeekFailed;
            }
            resetAfterSeek();
            seeking = SeekPreroll{target, mp3};
        }
        while (advance()) {
            if (blockBegin > target) {
                break;
            }
            if (blockEnd > target) {
                seeking.reset();
                restart = false;
                ++stats.verifiedSeeks;
                return AudioSeekFallback::None;
            }
        }
    } catch (const UnverifiedLanding&) {
        seeking.reset();
        return AudioSeekFallback::UnverifiedLanding;
    } catch (const std::overflow_error&) {
        seeking.reset();
        return AudioSeekFallback::UnverifiedTimestamp;
    } catch (const std::runtime_error&) {
        checkInterrupted();
        seeking.reset();
        return AudioSeekFallback::PrerollDecodeFailed;
    }
    seeking.reset();
    return AudioSeekFallback::UnverifiedLanding;
}

void AudioReader::State::decodeFrame()
{
    bool sendBlocked = false;
    for (;;) {
        checkInterrupted();
        const bool warmingReservoir = seeking && seeking->warmingMp3Reservoir();
        const int received = avcodec_receive_frame(decoder.get(), frame.get());
        if (received == 0) {
            ++stats.decodedFrames;
            stats.decodedInputSamples += static_cast<std::uint64_t>(std::max(0, frame->nb_samples));
            if ((frame->flags & AV_FRAME_FLAG_CORRUPT) || frame->decode_error_flags) {
                if (warmingReservoir) {
                    av_frame_unref(frame.get());
                    sendBlocked = false;
                    continue;
                }
                checkAv(AVERROR_INVALIDDATA, "Uszkodzona ramka dźwięku (avcodec_receive_frame)");
            }
            if ((frame->flags & AV_FRAME_FLAG_DISCARD) || frame->nb_samples == 0) {
                av_frame_unref(frame.get());
                sendBlocked = false;
                continue;
            }
            return;
        }
        if (received == AVERROR_EOF && flushSent) {
            decoderEnded = true;
            return;
        }
        if ((received != AVERROR(EAGAIN) && !(warmingReservoir && received == AVERROR_INVALIDDATA))
            || flushSent || sendBlocked) {
            checkAv(received, "Dekodowanie dźwięku (avcodec_receive_frame)");
        }

        while (!demuxEnded && !packetPending) {
            checkInterrupted();
            if (seeking && seeking->packetsLeft-- == 0) {
                throw UnverifiedLanding{};
            }
            int result = av_read_frame(input.get(), packet.get());
            checkInterrupted();
            if (result == AVERROR_EOF && input->pb && input->pb->error < 0) {
                result = input->pb->error;
            }
            if (result == AVERROR_EOF) {
                demuxEnded = true;
                break;
            }
            checkAv(result, "Odczyt pakietu dźwięku (av_read_frame)");
            if (packet->stream_index == streamIndex) {
                if (packet->flags & AV_PKT_FLAG_CORRUPT) {
                    checkAv(AVERROR_INVALIDDATA, "Uszkodzony pakiet dźwięku (av_read_frame)");
                }
                if (packet->size > 0 || packet->side_data_elems > 0) {
                    inspectSeekPacket();
                    if (seeking && seeking->mp3Anchor) {
                        ++seeking->mp3Packets;
                    }
                    packetPending = true;
                    break;
                }
            }
            av_packet_unref(packet.get());
        }

        const int sent = avcodec_send_packet(decoder.get(), demuxEnded ? nullptr : packet.get());
        if (sent == AVERROR(EAGAIN)) {
            sendBlocked = true;
            continue;
        }
        // Pierwsze ramki MP3 mogą odwoływać się do bajtów sprzed kotwicy.
        // Dopuszczamy błąd dekodera wyłącznie w początkowych pakietach prerollu.
        if (sent != AVERROR_INVALIDDATA || !seeking || !seeking->warmingMp3Reservoir() || demuxEnded) {
            checkAv(sent, demuxEnded ? "Opróżnianie dekodera dźwięku (avcodec_send_packet)"
                                     : "Przekazanie pakietu dźwięku (avcodec_send_packet)");
        }
        flushSent = demuxEnded;
        packetPending = false;
        av_packet_unref(packet.get());
    }
}

SamplePosition AudioReader::State::position(Sample pts) const
{
    return samplePosition(relativeTime(pts, rawStart), timeBase, timeOffsetUs);
}

bool AudioReader::State::followsSegment(Sample pts)
{
    if (pts == AV_NOPTS_VALUE) {
        return true;
    }
    // Przy grubej podstawie czasu dwa znaczniki mogą się różnić od dokładnej
    // długości o ułamek jednego taktu. Nie resetuj wtedy filtra w każdej ramce.
    const Sample tolerance = checkedRescale(1, timeBase, {1, inputRate}, AV_ROUND_UP) - 1;
    if (anchorPts) {
        const Sample actual = checkedRescale(relativeTime(pts, *anchorPts), timeBase,
                                             {1, inputRate}, AV_ROUND_NEAR_INF);
        const Sample difference = relativeTime(actual, segmentInput - anchorInput);
        return difference >= -tolerance && difference <= tolerance;
    }
    const Sample expected = segmentStart.ceilAfter(segmentInput, inputRate);
    const Sample difference = relativeTime(position(pts).ceil(), expected);
    const Sample outputTolerance = checkedRescale(tolerance, {1, inputRate}, outputTimeBase,
                                                   AV_ROUND_UP);
    if (difference < -outputTolerance || difference > outputTolerance) {
        return false;
    }
    anchorPts = pts;
    anchorInput = segmentInput;
    return true;
}

void AudioReader::State::startSegment(Sample pts)
{
    if (pts != AV_NOPTS_VALUE) {
        segmentStart = position(pts);
        anchorPts = pts;
    } else {
        anchorPts.reset();
    }
    anchorInput = segmentInput = segmentOutput = 0;
    inputRate = frame->sample_rate;
    inputFormat = frame->format;
    av_channel_layout_uninit(&inputLayout.value);
    checkAv(av_channel_layout_copy(&inputLayout.value, &frame->ch_layout),
            "Kopiowanie formatu ramki dźwięku (av_channel_layout_copy)");
    resampler = makeResampler(*frame);
    if (!originSeen) {
        originSeen = true;
        originPts = anchorPts;
        originRate = inputRate;
    }
    if (!seeking) {
        return;
    }

    if (pts == AV_NOPTS_VALUE || !originPts || inputRate != originRate) {
        throw UnverifiedLanding{};
    }
    const Sample landing = position(pts).ceil();
    const Sample ticks = relativeTime(pts, *originPts);
    const Sample inputSample = checkedRescale(ticks, timeBase, {1, inputRate}, AV_ROUND_DOWN);
    const int divisor = std::gcd(inputRate, sampleRate);
    const int period = inputRate / divisor;
    if (landing < seeking->target - maxPreroll || landing > seeking->target - minPreroll
        || inputSample < 0 || av_compare_ts(inputSample, {1, inputRate}, ticks, timeBase) != 0
        || sampleRate / divisor > 1024 || period > 1024) {
        throw UnverifiedLanding{};
    }

    // Filtr zaczyna na siatce odczytu ciągłego, na pełnym okresie stosunku
    // częstotliwości. Krótkie dopełnienie ustawia fazę, a rzeczywisty preroll
    // zastępuje jego wpływ w historii filtra przed udostępnieniem próbek.
    const int phase = static_cast<int>(inputSample % period);
    segmentStart = position(*originPts);
    anchorPts = originPts;
    segmentInput = inputSample;
    segmentOutput = checkedRescale(inputSample - phase, {1, inputRate}, outputTimeBase,
                                   AV_ROUND_DOWN);
    if (phase != 0) {
        checkAv(swr_inject_silence(resampler.get(), phase),
                "Ustawianie fazy konwertera dźwięku (swr_inject_silence)");
    }
}

int AudioReader::State::usableFrameSamples(Sample pts) const
{
    if (!movAac) {
        return frame->nb_samples;
    }
    std::optional<Sample> duration;
    if (movAacEndPts && pts != AV_NOPTS_VALUE) {
        duration = std::max(Sample{0}, relativeTime(*movAacEndPts, pts));
    }
    if (frame->duration > 0 && Sample{timeBase.num} * frame->sample_rate <= timeBase.den) {
        duration = std::min(duration.value_or(frame->duration), frame->duration);
    }
    return duration ? static_cast<int>(std::min(Sample{frame->nb_samples},
        checkedRescale(*duration, timeBase, {1, frame->sample_rate}, AV_ROUND_UP))) : frame->nb_samples;
}

void AudioReader::State::convertFrame()
{
    const auto format = static_cast<AVSampleFormat>(frame->format);
    const int bytesPerSample = av_get_bytes_per_sample(format);
    const int channels = frame->ch_layout.nb_channels;
    if (frameOffset == 0) {
        if (frame->nb_samples < 0 || frame->nb_samples > maxFrameSamples
            || frame->sample_rate < minInputRate || frame->sample_rate > maxInputRate
            || channels < 1 || channels > maxChannels || !bytesPerSample
            || !av_channel_layout_check(&frame->ch_layout) || !frame->extended_data) {
            checkAv(AVERROR_INVALIDDATA, "Nieprawidłowy lub zbyt duży format ramki dźwięku");
        }
        // FFmpeg może skorygować pts po odcięciu primingu. best_effort służy
        // jako zapas, gdy ramka nie ma własnego PTS.
        const Sample pts = frame->pts != AV_NOPTS_VALUE ? frame->pts : frame->best_effort_timestamp;
        if (seeking && pts == AV_NOPTS_VALUE) {
            throw UnverifiedLanding{};
        }
        frameLimit = usableFrameSamples(pts);
        if (frameLimit == 0) {
            av_frame_unref(frame.get());
            return;
        }
        if (resampler && (inputRate != frame->sample_rate || inputFormat != frame->format
            || av_channel_layout_compare(&inputLayout.value, &frame->ch_layout) != 0
            || !followsSegment(pts))) {
            if (seeking) {
                throw UnverifiedLanding{};
            }
            continuousGrid = false;
            drainSegment();
            return;
        }
        if (!resampler) {
            startSegment(pts);
        }
    }

    const bool planar = av_sample_fmt_is_planar(format) != 0;
    const int planes = planar ? channels : 1;
    const int stride = bytesPerSample * (planar ? 1 : channels);
    std::array<const std::uint8_t*, maxChannels> data{};
    for (int plane = 0; plane < planes; ++plane) {
        if (!frame->extended_data[plane]) {
            checkAv(AVERROR_INVALIDDATA, "Brak danych kanału w ramce dźwięku");
        }
        data[plane] = frame->extended_data[plane] + static_cast<std::size_t>(frameOffset) * stride;
    }
    // Porcja wytwarza najwyżej pół bloku, z miejscem na opóźnienie filtra.
    const int step = std::min(blockFrames, blockFrames / 2 * inputRate / sampleRate);
    const int count = std::min(step, frameLimit - frameOffset);
    auto* out = reinterpret_cast<std::uint8_t*>(block.data());
    const int produced = swr_convert(resampler.get(), &out, blockFrames, data.data(), count);
    checkAv(produced, "Konwersja próbek dźwięku (swr_convert)");
    segmentInput = checkedAdd(segmentInput, count);
    frameOffset += count;
    if (frameOffset == frameLimit) {
        frameOffset = 0;
        av_frame_unref(frame.get());
    }
    publish(produced);
}

void AudioReader::State::drainSegment()
{
    // Bardzo krótki odcinek może nie wystarczyć do rozruchu filtra. Dopełnienie
    // zapewnia jego rozruch, a publish przycina wynik do rzeczywistej długości.
    const Sample end = segmentStart.ceilAfter(segmentInput, inputRate);
    if (segmentOutput == 0 && inputRate != sampleRate) {
        const int filterInput = std::max(64, 64 * inputRate / sampleRate);
        if (segmentInput < filterInput) {
            checkAv(swr_inject_silence(resampler.get(), filterInput),
                    "Dopełnianie krótkiego odcinka dźwięku (swr_inject_silence)");
        }
    }
    auto* out = reinterpret_cast<std::uint8_t*>(block.data());
    const int produced = swr_convert(resampler.get(), &out, blockFrames, nullptr, 0);
    checkAv(produced, "Opróżnianie konwertera dźwięku (swr_convert)");
    publish(produced);
    if (produced == 0 || checkedAdd(segmentStart.ceil(), segmentOutput) >= end) {
        resampler.reset();
        segmentStart = {end};
    }
}

void AudioReader::State::publish(int frames)
{
    if (frames == 0) {
        return;
    }
    const Sample start = checkedAdd(segmentStart.ceil(), segmentOutput);
    segmentOutput = checkedAdd(segmentOutput, frames);
    const Sample end = std::min(checkedAdd(start, frames),
                                segmentStart.ceilAfter(segmentInput, inputRate));
    // Po cofnięciu PTS pierwsza emisja na danej pozycji ma pierwszeństwo.
    const Sample visibleStart = std::max(start, discardedThrough);
    if (visibleStart < end) {
        blockBegin = visibleStart;
        blockEnd = end;
        blockOffset = static_cast<int>(visibleStart - start);
    }
}

bool AudioReader::State::advance()
{
    if (blockBegin < blockEnd) {
        discardedThrough = blockEnd;
        blockBegin = blockEnd;
    }
    while (blockBegin == blockEnd) {
        checkInterrupted();
        if (frame->nb_samples != 0) {
            convertFrame();
        } else if (!decoderEnded) {
            decodeFrame();
        } else if (resampler) {
            drainSegment();
        } else {
            return false;
        }
    }
    return true;
}

void AudioReader::State::read(Sample first, std::span<float> destination)
{
    const Sample last = first + static_cast<Sample>(destination.size() / channelCount);
    for (auto tail = destination; !tail.empty();) {
        checkInterrupted();
        const auto count = std::min(tail.size(), block.size());
        std::fill_n(tail.data(), count, 0.f);
        tail = tail.subspan(count);
    }
    if (!decoder || (knownEnd && first >= *knownEnd)) {
        return;
    }
    for (;;) {
        checkInterrupted();
        while (blockBegin == blockEnd || blockEnd <= first) {
            if (!advance()) {
                return;
            }
        }
        if (blockBegin >= last) {
            return;
        }
        const Sample begin = std::max(first, blockBegin);
        const Sample end = std::min(last, blockEnd);
        const auto from = static_cast<std::size_t>(begin - blockBegin + blockOffset) * channelCount;
        const auto to = static_cast<std::size_t>(begin - first) * channelCount;
        const auto count = static_cast<std::size_t>(end - begin) * channelCount;
        if (from > block.size() || count > block.size() - from
            || to > destination.size() || count > destination.size() - to) {
            throw std::runtime_error("Blok dźwięku wykracza poza granice bufora.");
        }
        std::copy_n(block.data() + from, count, destination.data() + to);
        if (blockEnd >= last) {
            return;
        }
        first = blockEnd;
        destination = destination.last(static_cast<std::size_t>(last - first) * channelCount);
    }
}

AudioReader::AudioReader() = default;
AudioReader::~AudioReader() = default;

AudioOpenResult AudioReader::open(const std::filesystem::path& path, std::optional<int> streamIndex)
{
    return openInterruptibly(path, streamIndex, {});
}

AudioOpenResult AudioReader::openInterruptibly(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request)
{
    return openImpl(path, streamIndex, shutdown, request, false);
}

AudioOpenResult AudioReader::openForMixing(const std::filesystem::path& path,
    int streamIndex, std::stop_token shutdown, std::stop_token request)
{
    return openImpl(path, streamIndex, shutdown, request, true);
}

AudioOpenResult AudioReader::openImpl(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
    bool allowMissingStream)
{
    close();
    try {
        auto state = std::make_unique<State>();
        state->shutdown = shutdown;
        state->request = request;
        state->open(path, streamIndex, allowMissingStream);
        state->checkInterrupted();
        state->request = {};
        state_ = std::move(state);
        return {};
    } catch (const Cancelled&) {
        return {cancelledOpen};
    } catch (const std::filesystem::filesystem_error&) {
        return {"Nie można odczytać ścieżki pliku jako poprawnego tekstu Unicode."};
    } catch (const std::runtime_error& error) {
        return {shutdown.stop_requested() || request.stop_requested() ? cancelledOpen : error.what()};
    } catch (const std::bad_alloc&) {
        return {"Brak pamięci na otwarcie czytnika dźwięku."};
    }
}

bool AudioReader::hasAudio() const noexcept
{
    return state_ && state_->streamIndex >= 0;
}

AudioReaderStats AudioReader::stats() const noexcept
{
    return state_ ? state_->stats : AudioReaderStats{};
}

AudioTimelineResult AudioReader::inspectTimeline(const std::filesystem::path& path, int streamIndex,
                                                std::stop_token stop)
{
    AudioReader reader;
    const auto opened = reader.openInterruptibly(path, streamIndex, stop);
    if (!opened) {
        return {0, 0, opened.error};
    }
    try {
        auto& state = *reader.state_;
        std::optional<Sample> first;
        std::optional<Sample> end;
        std::optional<Sample> previousPts;
        for (;;) {
            state.decodeFrame();
            if (state.decoderEnded) {
                break;
            }
            const auto& frame = *state.frame;
            const auto pts = frame.pts != AV_NOPTS_VALUE ? frame.pts : frame.best_effort_timestamp;
            if (pts == AV_NOPTS_VALUE || frame.sample_rate < minInputRate
                || frame.sample_rate > maxInputRate || frame.nb_samples > maxFrameSamples
                || (previousPts && pts < *previousPts)) {
                checkAv(AVERROR_INVALIDDATA, "Nie można potwierdzić PTS zdekodowanej ramki dźwięku");
            }
            previousPts = pts;
            const auto count = state.usableFrameSamples(pts);
            if (count > 0) {
                const auto position = state.position(pts);
                const auto start = position.ceil();
                const auto after = position.ceilAfter(count, frame.sample_rate);
                first = std::min(first.value_or(start), start);
                end = std::max(end.value_or(after), after);
            }
            av_frame_unref(state.frame.get());
        }
        if (!first || !end || *end <= *first) {
            return {0, 0, "Nie znaleziono próbek w wymaganym strumieniu dźwięku."};
        }
        return {*first, *end, {}};
    } catch (const Cancelled&) {
        return {0, 0, "Anulowano sprawdzanie dźwięku."};
    } catch (const std::exception& error) {
        return {0, 0, error.what()};
    }
}

AudioBlock AudioReader::read(Sample firstSample, std::size_t sampleCount, std::stop_token request)
{
    if (!state_) {
        return {AudioReadStatus::Error, {}, "Czytnik dźwięku jest zamknięty."};
    }
    std::vector<float> samples;
    if (!validRange(firstSample, sampleCount) || sampleCount > samples.max_size() / channelCount) {
        return {AudioReadStatus::Error, {}, "Nieprawidłowy zakres próbek dźwięku."};
    }
    if (state_->shutdown.stop_requested() || request.stop_requested()) {
        return {AudioReadStatus::Cancelled, {}, {}};
    }
    if (!state_->error.empty()) {
        return {AudioReadStatus::Error, {}, state_->error};
    }
    try {
        samples.resize(sampleCount * channelCount);
    } catch (const std::bad_alloc&) {
        return {AudioReadStatus::Error, {}, "Brak pamięci na żądany zakres próbek dźwięku."};
    }
    auto result = readInto(firstSample, samples, request);
    if (!result) {
        return {result.status, {}, std::move(result.error)};
    }
    return {AudioReadStatus::Ok, std::move(samples), {}};
}

AudioReadResult AudioReader::readInto(Sample firstSample, std::span<float> destination,
                                     std::stop_token request)
{
    return readIntoImpl(firstSample, destination, request, false);
}

AudioReadResult AudioReader::readPreviewInto(Sample firstSample, std::span<float> destination,
                                            std::stop_token request)
{
    return readIntoImpl(firstSample, destination, request, true);
}

AudioReadResult AudioReader::readIntoImpl(Sample firstSample, std::span<float> destination,
                                         std::stop_token request, bool bounded)
{
    if (!state_) {
        return {AudioReadStatus::Error, "Czytnik dźwięku jest zamknięty."};
    }
    if (destination.size() % channelCount || !validRange(firstSample, destination.size() / channelCount)) {
        return {AudioReadStatus::Error, "Nieprawidłowy zakres próbek dźwięku."};
    }
    if (state_->shutdown.stop_requested() || request.stop_requested()) {
        return {AudioReadStatus::Cancelled, {}};
    }
    if (!state_->error.empty()) {
        return {AudioReadStatus::Error, state_->error};
    }
    if (destination.empty()) {
        return {AudioReadStatus::Ok, {}};
    }
    try {
        state_->request = request;
        if (hasAudio() && (!state_->knownEnd || firstSample < *state_->knownEnd)) {
            const bool rewind = firstSample < state_->discardedThrough;
            const bool forward = firstSample >= std::numeric_limits<Sample>::min() + seekAhead
                && firstSample - seekAhead > state_->blockEnd
                && (!state_->decoderEnded || state_->resampler);
            if (state_->restart || rewind || forward) {
                const auto fallback = state_->seek(firstSample, bounded);
                if (fallback != AudioSeekFallback::None) {
                    ++state_->stats.fallbacks;
                    state_->stats.lastFallback = fallback;
                    if (bounded && fallback != AudioSeekFallback::NearStart) {
                        state_->request = {};
                        return {AudioReadStatus::Error,
                            "Nie można potwierdzić przewinięcia dźwięku do widocznego zakresu."};
                    }
                    if (state_->restart || rewind) {
                        auto replacement = std::make_unique<State>();
                        replacement->shutdown = state_->shutdown;
                        replacement->request = request;
                        replacement->stats = state_->stats;
                        replacement->open(state_->path, state_->streamIndex);
                        replacement->mp3Anchors = state_->mp3Anchors;
                        state_ = std::move(replacement);
                    }
                }
            }
        }
        state_->read(firstSample, destination);
        state_->checkInterrupted();
        state_->request = {};
        return {AudioReadStatus::Ok, {}};
    } catch (const Cancelled&) {
        state_->request = {};
        state_->restart = true;
        return {AudioReadStatus::Cancelled, {}};
    } catch (const std::runtime_error& error) {
        state_->request = {};
        if (state_->shutdown.stop_requested() || request.stop_requested()) {
            state_->restart = true;
            return {AudioReadStatus::Cancelled, {}};
        }
        state_->error = error.what();
        return {AudioReadStatus::Error, state_->error};
    } catch (const std::bad_alloc&) {
        state_->request = {};
        state_->restart = true;
        return {AudioReadStatus::Error, "Brak pamięci podczas odczytu próbek dźwięku."};
    }
}

void AudioReader::close() noexcept
{
    state_.reset();
}

} // namespace montaz::audio
