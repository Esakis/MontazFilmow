#include "export/AudioEncoder.h"

#include "audio/AudioReader.h"
#include "media/AvSupport.h"

#include <algorithm>
#include <cerrno>
#include <limits>
#include <vector>

extern "C" {
#include <libavutil/audio_fifo.h>
}

namespace montaz::exporting {
namespace {

constexpr int channels = audio::AudioReader::channelCount;
constexpr int sampleRate = audio::AudioReader::sampleRate;

void checkAv(int result, const char* operation)
{
    if (result < 0) {
        throw std::runtime_error(media::avError(operation, result));
    }
}

struct FifoDeleter {
    void operator()(AVAudioFifo* fifo) const noexcept { av_audio_fifo_free(fifo); }
};

} // namespace

struct AudioEncoder::Impl {
    Impl()
    {
        const auto* codec = media::findAacEncoder();
        if (!codec) {
            checkAv(AVERROR_ENCODER_NOT_FOUND, "Wyszukiwanie kodera AAC");
        }
        context.reset(avcodec_alloc_context3(codec));
        if (!context) {
            checkAv(AVERROR(ENOMEM), "Tworzenie kontekstu kodera AAC");
        }
        auto& encoder = *context;
        encoder.bit_rate = 192'000;
        encoder.profile = AV_PROFILE_AAC_LOW;
        encoder.sample_rate = sampleRate;
        encoder.sample_fmt = AV_SAMPLE_FMT_FLTP;
        encoder.time_base = {1, sampleRate};
        av_channel_layout_default(&encoder.ch_layout, channels);
        encoder.flags |= AV_CODEC_FLAG_GLOBAL_HEADER | AV_CODEC_FLAG_FRAME_DURATION;
        checkAv(avcodec_open2(&encoder, codec, nullptr), "Otwieranie kodera AAC (avcodec_open2)");
        if (encoder.frame_size <= 0 || !(codec->capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME)) {
            throw std::runtime_error("Koder AAC nie obsługuje wymaganego rozmiaru ostatniego bloku.");
        }
        nextPacketPts = -std::int64_t{encoder.initial_padding};

        fifo.reset(av_audio_fifo_alloc(encoder.sample_fmt, channels, encoder.frame_size));
        if (!fifo) {
            checkAv(AVERROR(ENOMEM), "Tworzenie kolejki próbek AAC (av_audio_fifo_alloc)");
        }
        planes.resize(static_cast<std::size_t>(encoder.frame_size) * channels);
        frame = media::makeFrame();
        frame->format = encoder.sample_fmt;
        frame->sample_rate = sampleRate;
        frame->time_base = encoder.time_base;
        frame->nb_samples = encoder.frame_size;
        checkAv(av_channel_layout_copy(&frame->ch_layout, &encoder.ch_layout),
                "Kopiowanie układu kanałów AAC");
        checkAv(av_frame_get_buffer(frame.get(), 0), "Przydzielanie bufora klatki AAC");
        packet = media::makePacket();
    }

    int receive(const PacketSink& sink, bool& emitted)
    {
        for (;;) {
            const int result = avcodec_receive_packet(context.get(), packet.get());
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
                return result;
            }
            checkAv(result, "Odbieranie pakietu AAC (avcodec_receive_packet)");
            const auto pts = packet->pts;
            if (pts != packet->dts || pts != nextPacketPts || pts >= submittedSamples) {
                throw std::runtime_error("Nieprawidłowa kolejność znaczników czasu pakietów AAC.");
            }
            // AAC dekoduje pełne ramki. W MP4 ujemny początek trafia do listy
            // edycji, a stts zapisuje wyłącznie rzeczywisty czas ostatniego bloku.
            const auto remaining = submittedSamples - std::max(pts, std::int64_t{0});
            const auto count = pts < 0 ? -pts
                : std::min<std::int64_t>(remaining, context->frame_size);
            if (count <= 0 || count > context->frame_size) {
                throw std::runtime_error("Nieprawidłowy czas trwania pakietu AAC.");
            }
            packet->duration = count;
            packet->time_base = context->time_base;
            nextPacketPts += count;
            sink(*packet);
            av_packet_unref(packet.get());
            emitted = true;
        }
    }

    void submit(const AVFrame* input, const PacketSink& sink)
    {
        for (;;) {
            if (input) {
                ++inputCalls;
            }
            const int result = avcodec_send_frame(context.get(), input);
            if (result != AVERROR(EAGAIN)) {
                checkAv(result, "Przekazywanie próbek do AAC (avcodec_send_frame)");
                if (input) {
                    submittedSamples += input->nb_samples;
                }
                break;
            }
            bool emitted = false;
            if (receive(sink, emitted) == AVERROR_EOF || !emitted) {
                throw std::runtime_error("Koder AAC nie może przyjąć kolejnego bloku.");
            }
        }
        bool emitted = false;
        if (receive(sink, emitted) != (input ? AVERROR(EAGAIN) : AVERROR_EOF)) {
            throw std::runtime_error("Nieprawidłowy stan kodera AAC po przekazaniu bloku.");
        }
    }

    void sendFromFifo(int count, const PacketSink& sink)
    {
        if (submittedSamples > std::numeric_limits<std::int64_t>::max() - count) {
            throw std::overflow_error("Przekroczono zakres czasu kodera AAC.");
        }
        checkAv(av_frame_make_writable(frame.get()), "Udostępnianie klatki AAC do zapisu");
        void* output[channels]{frame->extended_data[0], frame->extended_data[1]};
        const int read = av_audio_fifo_read(fifo.get(), output, count);
        checkAv(read, "Odczyt kolejki próbek AAC (av_audio_fifo_read)");
        if (read != count) {
            throw std::runtime_error("Kolejka AAC zwróciła niepełny blok.");
        }
        frame->nb_samples = count;
        frame->pts = submittedSamples;
        frame->duration = count;
        submit(frame.get(), sink);
    }

    media::AvDecoder context;
    std::unique_ptr<AVAudioFifo, FifoDeleter> fifo;
    media::AvFrame frame;
    media::AvPacket packet;
    std::vector<float> planes;
    std::uint64_t inputCalls = 0;
    std::int64_t submittedSamples = 0;
    std::int64_t nextPacketPts = 0;
    bool finished = false;
};

AudioEncoder::AudioEncoder() : impl_(std::make_unique<Impl>()) {}

AudioEncoder::~AudioEncoder() = default;

const AVCodecContext& AudioEncoder::context() const noexcept { return *impl_->context; }

std::uint64_t AudioEncoder::inputCalls() const noexcept { return impl_->inputCalls; }

int AudioEncoder::frameSize() const noexcept { return context().frame_size; }

void AudioEncoder::encode(std::span<const float> samples, const PacketSink& sink)
{
    auto& state = *impl_;
    if (state.finished || !sink || samples.size() % channels != 0) {
        throw std::invalid_argument("Kodowanie AAC wymaga otwartego kodera, próbek stereo i odbiorcy.");
    }
    while (!samples.empty()) {
        const int room = frameSize() - av_audio_fifo_size(state.fifo.get());
        const auto count = static_cast<int>(std::min(samples.size() / channels,
                                                     static_cast<std::size_t>(room)));
        auto* left = state.planes.data();
        auto* right = left + frameSize();
        for (int i = 0; i < count; ++i) {
            left[i] = samples[channels * i];
            right[i] = samples[channels * i + 1];
        }
        void* input[channels]{left, right};
        const int written = av_audio_fifo_write(state.fifo.get(), input, count);
        checkAv(written, "Uzupełnianie kolejki AAC (av_audio_fifo_write)");
        if (written != count) {
            throw std::runtime_error("Kolejka AAC nie przyjęła pełnego bloku.");
        }
        samples = samples.subspan(static_cast<std::size_t>(count) * channels);
        if (av_audio_fifo_size(state.fifo.get()) == frameSize()) {
            state.sendFromFifo(frameSize(), sink);
        }
    }
}

void AudioEncoder::finish(const PacketSink& sink)
{
    auto& state = *impl_;
    if (state.finished || !sink) {
        throw std::logic_error("Opróżnianie AAC wymaga otwartego kodera i odbiorcy pakietów.");
    }
    state.finished = true;
    if (const int tail = av_audio_fifo_size(state.fifo.get()); tail > 0) {
        state.sendFromFifo(tail, sink);
    }
    state.submit(nullptr, sink);
    if (state.nextPacketPts != state.submittedSamples && state.submittedSamples != 0) {
        throw std::runtime_error("Koder AAC zwrócił niepełny zakres próbek.");
    }
}

} // namespace montaz::exporting
