#include "audio/TempoFilter.h"

#include "media/AvSupport.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/error.h>
}

namespace montaz::audio {
namespace {

void check(int status, std::string_view operation)
{
    if (status < 0) {
        throw std::runtime_error(media::avError(operation, status));
    }
}

struct GraphDeleter {
    void operator()(AVFilterGraph* graph) const noexcept { avfilter_graph_free(&graph); }
};

std::string tempoOption(double rate)
{
    std::array<char, 64> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), rate,
        std::chars_format::general, std::numeric_limits<double>::max_digits10);
    if (result.ec != std::errc{}) {
        throw std::runtime_error("Nie można zapisać ustawienia filtra tempa.");
    }
    return {buffer.data(), result.ptr};
}

} // namespace

struct TempoFilter::State {
    explicit State(double rate)
        : graph(avfilter_graph_alloc()), frame(media::makeFrame())
    {
        if (!graph) {
            throw std::runtime_error("Brak pamięci na graf filtra tempa.");
        }
        source = add("abuffer", "wejscie", "time_base=1/48000:sample_rate=48000:sample_fmt=flt:channel_layout=stereo");
        auto* previous = source;
        const auto append = [&](const char* name, double factor) {
            auto* stage = add("atempo", name, tempoOption(factor).c_str());
            check(avfilter_link(previous, 0, stage, 0), "Łączenie filtra tempa");
            previous = stage;
        };
        if (rate < 0.5 || rate > 2.0) {
            const double factor = rate < 0.5 ? 0.5 : 2.0;
            append("tempo_1", factor);
            rate /= factor;
        }
        if (rate != 1.0) {
            append("tempo_2", rate);
        }
        sink = add("abuffersink", "wyjscie", nullptr);
        check(avfilter_link(previous, 0, sink, 0), "Łączenie wyjścia filtra tempa");
        check(avfilter_graph_config(graph.get(), nullptr), "Konfiguracja grafu filtra tempa");
        if (av_buffersink_get_format(sink) != AV_SAMPLE_FMT_FLT
            || av_buffersink_get_sample_rate(sink) != AudioReader::sampleRate
            || av_buffersink_get_channels(sink) != AudioReader::channelCount) {
            throw std::runtime_error("Filtr tempa zwrócił niezgodny format dźwięku.");
        }
    }

    AVFilterContext* add(const char* type, const char* name, const char* options)
    {
        const auto* filter = avfilter_get_by_name(type);
        if (!filter) {
            throw std::runtime_error(std::string("Brak wymaganego filtra FFmpeg: ") + type);
        }
        AVFilterContext* context = nullptr;
        check(avfilter_graph_create_filter(&context, filter, name, options, nullptr, graph.get()),
            "Tworzenie filtra tempa");
        return context;
    }

    AudioBlock drain(bool flushing)
    {
        std::vector<float> samples;
        for (;;) {
            const int status = av_buffersink_get_frame(sink, frame.get());
            if (status == AVERROR_EOF || (!flushing && status == AVERROR(EAGAIN))) {
                return {AudioReadStatus::Ok, std::move(samples), {}};
            }
            check(status, "Odczyt próbek z filtra tempa");
            const auto count = static_cast<std::size_t>(frame->nb_samples) * AudioReader::channelCount;
            const auto begin = samples.size();
            samples.resize(begin + count);
            std::memcpy(samples.data() + begin, frame->data[0], count * sizeof(float));
            av_frame_unref(frame.get());
        }
    }

    std::unique_ptr<AVFilterGraph, GraphDeleter> graph;
    media::AvFrame frame;
    AVFilterContext* source = nullptr;
    AVFilterContext* sink = nullptr;
    std::int64_t nextPts = 0;
    bool finished = false;
};

TempoFilter::TempoFilter() = default;
TempoFilter::~TempoFilter() = default;

AudioOpenResult TempoFilter::reset(std::int64_t numerator, std::int64_t denominator)
{
    state_.reset();
    const auto quarterUp = [](std::int64_t value) { return value / 4 + (value % 4 != 0); };
    if (numerator <= 0 || denominator <= 0
        || quarterUp(numerator) > denominator || quarterUp(denominator) > numerator) {
        return {"Ustaw tempo dźwięku od 0,25 do 4×."};
    }
    try {
        state_ = std::make_unique<State>(static_cast<double>(numerator) / static_cast<double>(denominator));
        return {};
    } catch (const std::exception& error) {
        return {error.what()};
    }
}

AudioBlock TempoFilter::push(std::span<const float> samples)
{
    constexpr auto channels = AudioReader::channelCount;
    const auto frames = samples.size() / channels;
    if (!state_ || state_->finished || samples.size() % channels
        || frames > static_cast<std::size_t>(std::numeric_limits<int>::max() / (channels * sizeof(float)))
        || frames > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() - state_->nextPts)) {
        return {AudioReadStatus::Error, {}, "Nieprawidłowy blok wejściowy filtra tempa."};
    }
    if (samples.empty()) {
        return {AudioReadStatus::Ok, {}, {}};
    }
    try {
        auto& frame = *state_->frame;
        frame.format = AV_SAMPLE_FMT_FLT;
        frame.sample_rate = AudioReader::sampleRate;
        av_channel_layout_default(&frame.ch_layout, channels);
        frame.nb_samples = static_cast<int>(frames);
        frame.pts = state_->nextPts;
        check(av_frame_get_buffer(&frame, 0), "Przydzielanie próbek filtra tempa");
        std::memcpy(frame.data[0], samples.data(), samples.size_bytes());
        check(av_buffersrc_add_frame(state_->source, &frame), "Podawanie próbek do filtra tempa");
        state_->nextPts += static_cast<std::int64_t>(frames);
        return state_->drain(false);
    } catch (const std::exception& error) {
        state_.reset();
        return {AudioReadStatus::Error, {}, error.what()};
    }
}

AudioBlock TempoFilter::finish()
{
    if (!state_) {
        return {AudioReadStatus::Error, {}, "Filtr tempa wymaga inicjalizacji."};
    }
    if (state_->finished) {
        return {AudioReadStatus::Ok, {}, {}};
    }
    try {
        check(av_buffersrc_close(state_->source, state_->nextPts, 0), "Zamykanie wejścia filtra tempa");
        state_->finished = true;
        return state_->drain(true);
    } catch (const std::exception& error) {
        state_.reset();
        return {AudioReadStatus::Error, {}, error.what()};
    }
}

} // namespace montaz::audio
