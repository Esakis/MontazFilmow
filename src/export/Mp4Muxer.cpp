#include "export/Mp4Muxer.h"
#include "export/OutputTransaction.h"
#include "export/PacketCopier.h"
#include "media/AvSupport.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <exception>
#include <limits>
#include <numeric>
#include <optional>
#include <vector>

extern "C" {
#include <libavutil/intreadwrite.h>
#include <libavutil/macros.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
}

namespace montaz::exporting {
namespace {

struct FormatDeleter {
    void operator()(AVFormatContext* format) const noexcept { avformat_free_context(format); }
};

struct IoDeleter {
    void operator()(AVIOContext* io) const noexcept
    {
        av_freep(&io->buffer);
        avio_context_free(&io);
    }
};

} // namespace

struct Mp4Muxer::Impl {
    enum class Phase { Streams, Packets, Finished };
    struct StreamInput {
        AVRational timeBase;
        bool copied;
        bool awaitingAv1Configuration = false;
    };

    explicit Impl(OutputTransaction& transaction) : output(transaction)
    {
        if (output.size() != 0) {
            throw std::invalid_argument("Zapis MP4 wymaga pustego pliku tymczasowego.");
        }
        static_cast<void>(output.seek(0, SeekOrigin::Begin));
        constexpr int bufferSize = 64 * 1024;
        auto* buffer = static_cast<std::uint8_t*>(av_malloc(bufferSize));
        if (!buffer) {
            check(AVERROR(ENOMEM), "Przydzielanie bufora zapisu MP4");
        }
        io.reset(avio_alloc_context(buffer, bufferSize, 1, this, nullptr, write, seek));
        if (!io) {
            av_free(buffer);
            check(AVERROR(ENOMEM), "Tworzenie własnego AVIO");
        }
        io->seekable = AVIO_SEEKABLE_NORMAL;

        AVFormatContext* context = nullptr;
        const int result = avformat_alloc_output_context2(&context, nullptr, "mp4", nullptr);
        format.reset(context);
        check(result, "Tworzenie kontenera MP4 (avformat_alloc_output_context2)");
        if (!format) {
            check(AVERROR(ENOMEM), "Tworzenie kontenera MP4");
        }
        format->pb = io.get();
        format->flags |= AVFMT_FLAG_CUSTOM_IO;
        // MP4 zapisuje przesunięcie dekodowania w liście edycji. Nie przesuwaj
        // prezentacji od zera z powodu ujemnego DTS pierwszego pakietu.
        format->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;
        check(av_opt_set_int(format->priv_data, "use_editlist", 1, 0),
              "Włączanie listy edycji MP4");
    }

    static int write(void* opaque, const std::uint8_t* bytes, int size) noexcept
    {
        auto& self = *static_cast<Impl*>(opaque);
        if (self.ioFailure) {
            return AVERROR(EIO);
        }
        try {
            self.output.write({reinterpret_cast<const std::byte*>(bytes),
                               static_cast<std::size_t>(size)});
            return size;
        } catch (...) {
            self.ioFailure = std::current_exception();
            return AVERROR(EIO);
        }
    }

    static std::int64_t seek(void* opaque, std::int64_t offset, int whence) noexcept
    {
        auto& self = *static_cast<Impl*>(opaque);
        if (self.ioFailure) {
            return AVERROR(EIO);
        }
        whence &= ~AVSEEK_FORCE;
        try {
            switch (whence) {
            case AVSEEK_SIZE:
                return self.output.size();
            case SEEK_SET:
                return self.output.seek(offset, SeekOrigin::Begin);
            case SEEK_CUR:
                return self.output.seek(offset, SeekOrigin::Current);
            case SEEK_END:
                return self.output.seek(offset, SeekOrigin::End);
            default:
                return AVERROR(EINVAL);
            }
        } catch (...) {
            self.ioFailure = std::current_exception();
            return AVERROR(EIO);
        }
    }

    void check(int result, const char* operation) const
    {
        if (ioFailure) {
            std::rethrow_exception(ioFailure);
        }
        if (result < 0) {
            throw std::runtime_error(media::avError(operation, result));
        }
        if (io && io->error < 0) {
            throw std::runtime_error(media::avError(operation, io->error));
        }
    }

    [[nodiscard]] const AVStream& stream(int index) const
    {
        if (phase != Phase::Packets || index < 0
            || static_cast<std::size_t>(index) >= streams.size()) {
            throw std::logic_error("Pakiety MP4 wymagają otwartego strumienia.");
        }
        return *format->streams[index];
    }

    struct Box {
        std::int64_t data;
        std::int64_t end;
        std::uint32_t type;
    };

    [[noreturn]] static void invalidBoxes()
    {
        throw std::runtime_error("Nie można ustawić dokładnego końca w metadanych MP4.");
    }

    template <int Size>
    auto read(std::int64_t position)
    {
        std::array<std::byte, Size> bytes{};
        output.readWritten(position, bytes);
        return bytes;
    }

    Box readBox(std::int64_t position, std::int64_t limit)
    {
        if (limit - position < 8) {
            invalidBoxes();
        }
        const auto header = read<8>(position);
        std::uint64_t size = AV_RB32(header.data());
        std::int64_t headerSize = 8;
        if (size == 1) {
            if (limit - position < 16) {
                invalidBoxes();
            }
            const auto extended = read<8>(position + 8);
            size = AV_RB64(extended.data());
            headerSize = 16;
        }
        if (size == 0) {
            size = static_cast<std::uint64_t>(limit - position);
        }
        if (size < static_cast<std::uint64_t>(headerSize)
            || size > static_cast<std::uint64_t>(limit - position)) {
            invalidBoxes();
        }
        return {position + headerSize, position + static_cast<std::int64_t>(size),
                AV_RB32(header.data() + 4)};
    }

    Box child(Box parent, std::uint32_t type)
    {
        for (auto position = parent.data; position < parent.end;) {
            const auto box = readBox(position, parent.end);
            if (box.type == type) {
                return box;
            }
            position = box.end;
        }
        invalidBoxes();
    }

    int version(Box box)
    {
        if (box.data == box.end) {
            invalidBoxes();
        }
        const auto bytes = read<1>(box.data);
        const auto value = std::to_integer<int>(bytes[0]);
        if (value > 1) {
            invalidBoxes();
        }
        return value;
    }

    void writeDuration(Box box, int offset, std::int64_t duration)
    {
        const bool wide = version(box) == 1;
        const auto width = wide ? 8 : 4;
        if (box.end - box.data < offset + width || duration <= 0
            || (!wide && duration > UINT32_MAX)) {
            invalidBoxes();
        }
        const auto position = box.data + offset;
        const auto desired = static_cast<std::uint64_t>(duration);
        if (wide) {
            auto bytes = read<8>(position);
            if (AV_RB64(bytes.data()) != desired) {
                AV_WB64(bytes.data(), desired);
                static_cast<void>(output.seek(position, SeekOrigin::Begin));
                output.write(bytes);
            }
        } else {
            auto bytes = read<4>(position);
            if (AV_RB32(bytes.data()) != desired) {
                AV_WB32(bytes.data(), static_cast<std::uint32_t>(desired));
                static_cast<void>(output.seek(position, SeekOrigin::Begin));
                output.write(bytes);
            }
        }
    }

    void writePresentationEnds(int sampleRate)
    {
        // Film i obraz kończą się dokładnie na osi. Edycja AAC obejmuje
        // wszystkie próbki, których początek jest przed tą granicą.
        // Ustawienie elst na ułamkowy koniec filmu może odciąć ostatnią
        // próbkę przy przeliczeniu na zegar AAC przez demukser.
        const auto samples = av_rescale_rnd(*endTick, sampleRate, movieTimescale, AV_ROUND_UP);
        const auto audioEnd = av_rescale_rnd(samples, movieTimescale, sampleRate, AV_ROUND_UP);
        const auto movie = child({0, output.size(), 0}, MKBETAG('m', 'o', 'o', 'v'));
        const auto header = child(movie, MKBETAG('m', 'v', 'h', 'd'));
        writeDuration(header, version(header) == 1 ? 24 : 16, *endTick);
        for (auto position = movie.data; position < movie.end;) {
            const auto track = readBox(position, movie.end);
            position = track.end;
            if (track.type != MKBETAG('t', 'r', 'a', 'k')) {
                continue;
            }
            const auto mediaBox = child(track, MKBETAG('m', 'd', 'i', 'a'));
            const auto handler = child(mediaBox, MKBETAG('h', 'd', 'l', 'r'));
            if (handler.end - handler.data < 12) {
                invalidBoxes();
            }
            if (AV_RB32(read<4>(handler.data + 8).data()) != MKBETAG('s', 'o', 'u', 'n')) {
                continue;
            }
            const auto trackHeader = child(track, MKBETAG('t', 'k', 'h', 'd'));
            const auto edit = child(child(track, MKBETAG('e', 'd', 't', 's')),
                                    MKBETAG('e', 'l', 's', 't'));
            // Jedna edycja od zera prezentacji. media_time zachowuje
            // priming, a ten koniec odcina wyłącznie dopełnienie AAC.
            if (edit.end - edit.data < 8 || AV_RB32(read<4>(edit.data + 4).data()) != 1) {
                invalidBoxes();
            }
            writeDuration(trackHeader, version(trackHeader) == 1 ? 28 : 20, audioEnd);
            writeDuration(edit, 8, audioEnd);
            return;
        }
        invalidBoxes();
    }

    OutputTransaction& output;
    std::exception_ptr ioFailure;
    std::unique_ptr<AVIOContext, IoDeleter> io;
    std::unique_ptr<AVFormatContext, FormatDeleter> format;
    std::vector<StreamInput> streams;
    int movieTimescale = 0;
    std::optional<std::int64_t> endTick;
    bool copiedAudioPadding = false;
    Phase phase = Phase::Streams;
};

Mp4Muxer::Mp4Muxer(OutputTransaction& output) : impl_(std::make_unique<Impl>(output)) {}
Mp4Muxer::Mp4Muxer(OutputTransaction& output, int movieTimescale, std::int64_t endTick)
    : Mp4Muxer(output)
{
    if (movieTimescale <= 0 || endTick <= 0) {
        throw std::invalid_argument("Nieprawidłowa podstawa czasu lub koniec filmu MP4.");
    }
    impl_->movieTimescale = movieTimescale;
    impl_->endTick = endTick;
}
Mp4Muxer::~Mp4Muxer() = default;

int Mp4Muxer::addStream(const AVCodecContext& encoder)
{
    auto& state = *impl_;
    if (state.phase != Impl::Phase::Streams) {
        throw std::logic_error("Strumienie MP4 dodaje się przed zapisaniem nagłówka.");
    }
    if (encoder.time_base.num <= 0 || encoder.time_base.den <= 0) {
        throw std::invalid_argument("Nieprawidłowa podstawa czasu kodera.");
    }
    const bool av1 = encoder.codec_id == AV_CODEC_ID_AV1;
    if (av1 && !(encoder.flags & AV_CODEC_FLAG_GLOBAL_HEADER)) {
        throw std::runtime_error("AV1 w MP4 wymaga flagi GLOBAL_HEADER do utworzenia av1C.");
    }
    auto* stream = avformat_new_stream(state.format.get(), nullptr);
    if (!stream) {
        state.check(AVERROR(ENOMEM), "Dodawanie strumienia MP4 (avformat_new_stream)");
    }
    state.check(avcodec_parameters_from_context(stream->codecpar, &encoder),
                "Kopiowanie parametrów strumienia MP4 (avcodec_parameters_from_context)");
    stream->codecpar->codec_tag = 0;
    if (encoder.codec_id == AV_CODEC_ID_HEVC && (encoder.flags & AV_CODEC_FLAG_GLOBAL_HEADER)
        && stream->codecpar->extradata_size > 0) {
        // libx265 i hevc_nvenc przekazują globalne VPS/SPS/PPS. Muxer MOV
        // tworzy z nich hvcC i usuwa zestawy parametrów z pakietów Annex B dla hvc1.
        stream->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
    } else if (av1) {
        // MOV tworzy av1C z parametrów strumienia lub AV_PKT_DATA_NEW_EXTRADATA
        // przekazanego w pakiecie przed zapisem moov w trailerze.
        stream->codecpar->codec_tag = MKTAG('a', 'v', '0', '1');
    }
    // Przed nagłówkiem podajemy preferowaną bazę. Muxer może zmienić jej wartość.
    stream->time_base = encoder.time_base;
    stream->avg_frame_rate = encoder.framerate;
    stream->sample_aspect_ratio = encoder.sample_aspect_ratio;
    state.streams.push_back({encoder.time_base, false, av1
        && (!stream->codecpar->extradata || stream->codecpar->extradata_size <= 0)});
    return stream->index;
}

int Mp4Muxer::addCopiedStream(const AVStream& source)
{
    auto& state = *impl_;
    if (state.phase != Impl::Phase::Streams || !state.endTick) {
        throw std::logic_error("Kopiowany strumień wymaga otwartego przebiegu A/V przed nagłówkiem.");
    }
    if (source.time_base.num <= 0 || source.time_base.den <= 0) {
        throw CopyTimestampError("Kopiowany strumień nie ma prawidłowej podstawy czasu.");
    }
    auto* stream = avformat_new_stream(state.format.get(), nullptr);
    if (!stream) {
        state.check(AVERROR(ENOMEM), "Dodawanie kopiowanego strumienia MP4 (avformat_new_stream)");
    }
    state.check(avcodec_parameters_copy(stream->codecpar, source.codecpar),
                "Kopiowanie konfiguracji kodeka MP4 (avcodec_parameters_copy)");
    stream->codecpar->codec_tag = 0;
    stream->time_base = source.time_base;
    stream->sample_aspect_ratio = source.sample_aspect_ratio;
    state.streams.push_back({source.time_base, true});
    return stream->index;
}

void Mp4Muxer::writeHeader()
{
    auto& state = *impl_;
    if (state.phase != Impl::Phase::Streams || state.streams.empty()) {
        throw std::logic_error("Nagłówek MP4 wymaga co najmniej jednego strumienia.");
    }
    if (state.endTick) {
        state.check(av_opt_set_int(state.format->priv_data, "movie_timescale",
                                  state.movieTimescale, 0),
                    "Ustawianie podstawy czasu filmu MP4");
        const auto& stream = *state.format->streams[0];
        const auto& source = state.streams.front();
        // Zegar filmu opisuje oś projektu, a zegar ścieżki zachowuje
        // każdy takt kopiowanego obrazu, także pomiędzy okresami klatek.
        const auto videoScale = source.copied
            ? source.timeBase.den / std::gcd(source.timeBase.num, source.timeBase.den)
            : state.movieTimescale;
        state.check(av_opt_set_int(state.format->priv_data, "video_track_timescale", videoScale, 0),
                    "Ustawianie podstawy czasu obrazu MP4");
        if (stream.codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !source.copied) {
            // Skrócona ostatnia klatka zmienia avg_frame_rate przy
            // odczycie pliku. Zapisz osobno okres siatki prezentacji.
            const auto fps = std::to_string(stream.avg_frame_rate.num) + '/'
                + std::to_string(stream.avg_frame_rate.den);
            state.check(av_dict_set(&state.format->metadata, media::detail::mp4VideoRateTag,
                                    fps.c_str(), 0),
                        "Zapisywanie nominalnego klatkażu MP4");
            state.check(av_opt_set(state.format->priv_data, "movflags", "+use_metadata_tags", 0),
                        "Włączanie zapisu metadanych MP4");
        }
    } else if (state.streams.size() == 1
        && state.format->streams[0]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
        // Czasy filmu i listy edycji również mieszczą całe okresy klatek CFR,
        // na przykład pojedyncze 1001 taktów w podstawie 1/30000.
        state.check(av_opt_set_int(state.format->priv_data, "movie_timescale",
                                  state.streams.front().timeBase.den, 0),
                    "Ustawianie podstawy czasu filmu MP4");
    }
    state.check(avformat_write_header(state.format.get(), nullptr),
                "Zapis nagłówka MP4 (avformat_write_header)");
    state.phase = Impl::Phase::Packets;
    for (unsigned index = 0; index < state.format->nb_streams; ++index) {
        const auto& source = state.streams[index];
        const auto destination = state.format->streams[index]->time_base;
        if (source.copied
            && av_compare_ts(av_rescale_q(1, source.timeBase, destination), destination,
                             1, source.timeBase) != 0) {
            throw CopyTimestampError("Podstawa czasu muxera nie zachowuje taktów kopiowanego strumienia.");
        }
    }
}

int Mp4Muxer::compareDts(int leftStream, const AVPacket& left,
                        int rightStream, const AVPacket& right) const
{
    const auto& state = *impl_;
    const auto leftBase = state.stream(leftStream).time_base;
    const auto rightBase = state.stream(rightStream).time_base;
    const auto leftDts = av_rescale_q(left.dts, state.streams[leftStream].timeBase, leftBase);
    const auto rightDts = av_rescale_q(right.dts, state.streams[rightStream].timeBase, rightBase);
    return av_compare_ts(leftDts, leftBase, rightDts, rightBase);
}

void Mp4Muxer::writePacket(int streamIndex, AVPacket& packet)
{
    auto& state = *impl_;
    const auto& stream = state.stream(streamIndex);
    const auto timeBase = stream.time_base;
    auto& source = state.streams[streamIndex];
    if (source.awaitingAv1Configuration) {
        std::size_t size = 0;
        const auto* data = av_packet_get_side_data(&packet, AV_PKT_DATA_NEW_EXTRADATA, &size);
        source.awaitingAv1Configuration = !data || size == 0;
    }
    av_packet_rescale_ts(&packet, source.timeBase, timeBase);
    if (state.endTick && !source.copied && stream.codecpar->codec_id == AV_CODEC_ID_AV1) {
        const auto end = av_rescale_q(*state.endTick, {1, state.movieTimescale}, timeBase);
        if (packet.pts < 0 || packet.pts >= end || packet.duration <= 0) {
            throw std::runtime_error("Pakiet AV1 wykracza poza siatkę czasu MP4.");
        }
        packet.duration = std::min(packet.duration, end - packet.pts);
    }
    if (source.copied) {
        if (packet.dts == AV_NOPTS_VALUE || packet.pts == AV_NOPTS_VALUE) {
            throw CopyTimestampError("Brak znacznika DTS lub PTS w kopiowanym pakiecie.");
        }
        constexpr auto maxOffset = std::numeric_limits<std::int32_t>::max();
        if (packet.duration <= 0 || packet.duration > maxOffset
            || (packet.pts >= std::numeric_limits<std::int64_t>::min() + maxOffset
                && packet.dts < packet.pts - maxOffset)) {
            throw CopyTimestampError("Znaczniki kopiowanego pakietu przekraczają zakres zapisu MP4.");
        }
        if (stream.codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            std::size_t size = 0;
            const auto* side = av_packet_get_side_data(&packet, AV_PKT_DATA_SKIP_SAMPLES, &size);
            state.copiedAudioPadding |= side && size == 10 && AV_RL32(side + 4) != 0;
        }
    }
    packet.time_base = timeBase;
    packet.stream_index = streamIndex;
    packet.pos = -1;
    if (state.endTick) {
        // RenderJob scala uporządkowane strumienie, czekając na następny DTS
        // lub EOF każdego kodera. Muxer nie potrzebuje drugiej kolejki.
        state.check(av_write_frame(state.format.get(), &packet),
                    "Zapis przeplecionego pakietu MP4 (av_write_frame)");
        av_packet_unref(&packet);
    } else {
        state.check(av_interleaved_write_frame(state.format.get(), &packet),
                    "Zapis pakietu MP4 (av_interleaved_write_frame)");
    }
}

void Mp4Muxer::finish()
{
    auto& state = *impl_;
    if (state.phase != Impl::Phase::Packets) {
        throw std::logic_error("Zakończenie MP4 wymaga otwartego strumienia pakietów.");
    }
    state.phase = Impl::Phase::Finished;
    if (std::any_of(state.streams.begin(), state.streams.end(),
                    [](const auto& source) { return source.awaitingAv1Configuration; })) {
        throw std::runtime_error("Brak konfiguracji sekwencji AV1 potrzebnej do zapisania av1C w MP4.");
    }
    state.check(av_write_trailer(state.format.get()), "Zapis zakończenia MP4 (av_write_trailer)");
    avio_flush(state.io.get());
    state.check(0, "Opróżnianie bufora MP4 (avio_flush)");
    if (state.endTick) {
        for (unsigned index = 0; index < state.format->nb_streams; ++index) {
            const auto& parameters = *state.format->streams[index]->codecpar;
            if (parameters.codec_type == AVMEDIA_TYPE_AUDIO
                && (state.copiedAudioPadding
                    || (*state.endTick % state.movieTimescale) * parameters.sample_rate
                        % state.movieTimescale != 0)) {
                state.writePresentationEnds(parameters.sample_rate);
                break;
            }
        }
    }
}

} // namespace montaz::exporting
