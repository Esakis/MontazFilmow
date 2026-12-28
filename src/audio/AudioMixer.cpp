#include "audio/AudioMixer.h"
#include "audio/NoiseReduction.h"
#include "audio/TempoFilter.h"
#include "media/SourceFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <new>
#include <utility>

extern "C" {
#include <libavutil/mathematics.h>
}

namespace montaz::audio {
namespace {

using Sample = std::int64_t;
constexpr std::size_t chunkFrames = 1024;
constexpr std::size_t reverseWindowFrames = AudioMixer::sampleRate;
constexpr std::size_t tempoPaddingBlocks = 16;
constexpr std::size_t channels = AudioMixer::channelCount;
constexpr std::size_t musicTrack = 1;
constexpr std::size_t voiceTrack = 2;
constexpr Sample framesPerMs = AudioMixer::sampleRate / 1000;
constexpr int voiceWindowMs = 10;
constexpr int voiceHoldMs = 150;
constexpr Sample voiceWindowFrames = framesPerMs * voiceWindowMs;
constexpr int duckingHistoryMs = core::AudioParameters::maxDuckingAttackMs
    + core::AudioParameters::maxDuckingReleaseMs + voiceHoldMs + 2 * voiceWindowMs;
constexpr Sample duckingHistoryFrames = duckingHistoryMs * framesPerMs;
constexpr double voiceRmsThreshold = 0.008; // −42 dBFS
static_assert(AudioMixer::sampleRate % 1000 == 0 && channels == 2);
static_assert(duckingHistoryMs % voiceWindowMs == 0);
constexpr std::size_t quietFramesForAttack = AudioMixer::sampleRate * 32 / 1000;
constexpr float quietPeak = 0.001f; // -60 dBFS
constexpr float attackPeak = 0.004f; // ok. -48 dBFS
constexpr std::size_t maxPendingTempoSamples = tempoPaddingBlocks * chunkFrames * 4 * channels;
constexpr char invalidRange[] = "Nieprawidłowy zakres próbek miksu.";

struct TempoRange {
    Sample timelineOrigin;
    Sample sourceFirst;
    Sample sourceEnd;
    std::int64_t numerator;
    std::int64_t denominator;

    [[nodiscard]] Sample outputAt(Sample source) const
    {
        // Każdy atak liczymy od kotwicy klipu, także po jego podziale.
        return timelineOrigin + av_rescale_rnd(source - sourceFirst, denominator, numerator, AV_ROUND_UP);
    }

    bool operator==(const TempoRange&) const = default;
};

bool validRange(Sample first, std::size_t count) noexcept
{
    return first >= 0 && count <= static_cast<std::uint64_t>(std::numeric_limits<Sample>::max() - first);
}

core::Submicrosecond frameFraction(const core::FrameRange& range, std::int64_t pts, std::int64_t origin)
{
    const std::int64_t denominator = range.timeBaseDen;
    const auto ticks = (pts % denominator - origin % denominator) % denominator;
    const auto scale = (std::int64_t{range.timeBaseNum} * 1'000'000) % denominator;
    const auto fraction = ((ticks + denominator) % denominator * scale) % denominator;
    return core::Submicrosecond(static_cast<std::uint64_t>(fraction),
                                static_cast<std::uint64_t>(denominator));
}

struct TransitionEnvelope {
    Sample cut;
    double halfSamples;
};

struct DuckingSettings {
    double amountDb;
    int attackMs;
    int releaseMs;

    bool operator==(const DuckingSettings&) const = default;
};

struct AudioSegment {
    Sample first;
    Sample end;
    Sample sourceOffset;
    std::filesystem::path path;
    int streamIndex;
    std::optional<TempoRange> tempo;
    bool naturalEnd;
    bool endOfRun;
    core::SourceAvailability availability;
    std::optional<core::SourceFileStamp> fileStamp;
    Sample fadeInEnd;
    Sample fadeOutStart;
    Sample timelineEnd;
    double gain;
    std::optional<TransitionEnvelope> transitionIn;
    std::optional<TransitionEnvelope> transitionOut;
    bool reversed;
    Sample sourceLimit;
    double noiseReduction;
    DuckingSettings ducking;

    [[nodiscard]] double amplitudeAt(Sample index) const noexcept
    {
        double amplitude = gain;
        if (index < fadeInEnd) {
            amplitude *= static_cast<double>(index - first) / (fadeInEnd - first);
        } else if (index >= fadeOutStart) {
            amplitude *= static_cast<double>(timelineEnd - index) / (timelineEnd - fadeOutStart);
        }
        const auto smooth = [](double position) {
            const double t = std::clamp(position, 0.0, 1.0);
            return t * t * (3 - 2 * t);
        };
        if (transitionIn) {
            amplitude *= smooth(static_cast<double>(index - transitionIn->cut) / transitionIn->halfSamples);
        }
        if (transitionOut) {
            amplitude *= smooth(static_cast<double>(transitionOut->cut - index) / transitionOut->halfSamples);
        }
        return amplitude;
    }
};

struct VoiceAnalysisRange {
    Sample first;
    Sample end;
};

struct AudioPlan {
    explicit AudioPlan(const core::ProjectEvaluator& project)
        : end(core::sampleIndexAtOrAfter(project.endTime()))
    {
        auto clipsByTrack = project.audioClips();
        for (std::size_t track = 0; track < tracks.size(); ++track) {
            auto& segments = tracks[track];
            auto& clips = clipsByTrack[track];
            segments.reserve(clips.size());
            for (std::size_t i = 0; i < clips.size(); ++i) {
                auto& range = clips[i];
                const auto& clip = range.clip;
                const Sample first = core::sampleIndexAtOrAfter({clip.startUs, clip.startFraction});
                const Sample timelineEnd = core::sampleIndexAtOrAfter(range.end);
                Sample last = timelineEnd;
                if (i + 1 < clips.size()) {
                    // Pierwszeństwo następnego klipu na granicy widocznej
                    // w modelu w tej samej całkowitej mikrosekundzie.
                    const auto& next = clips[i + 1].clip;
                    last = std::min(last, core::sampleIndexAtOrAfter({next.startUs, next.startFraction}));
                }

                const bool unitRate = clip.rateNum == clip.rateDen;
                core::PreciseTimeUs timelineOrigin;
                core::PreciseTimeUs sourceOrigin;
                core::PreciseTimeUs sourceEnd;
                bool naturalEnd = false;
                if (clip.trimTiming) {
                    const auto& timing = *clip.trimTiming;
                    timelineOrigin = timing.audioTimelineOrigin;
                    sourceOrigin = timing.audioSourceOrigin;
                    sourceEnd = timing.audioSourceEnd;
                    naturalEnd = timing.sourceOut == sourceEnd;
                    if (!unitRate && (timing.sourceIn < sourceOrigin
                        || core::PreciseTimeUs{clip.startUs, clip.startFraction} < timelineOrigin)) {
                        timelineOrigin = {clip.startUs, clip.startFraction};
                        sourceOrigin = timing.sourceIn;
                    }
                } else {
                    const auto anchor = clip.sourceAnchor.value_or(core::ClipSourceAnchor{clip.inUs, 0});
                    timelineOrigin = {clip.startUs - anchor.elapsedUs, clip.startFraction};
                    sourceOrigin = {anchor.inUs, {}};

                    // Koniec źródła należy do jego własnej osi. Podział
                    // wybiera granicę próbek na osi projektu i nie zaokrągla
                    // ponownie środka pierwotnego zakresu w źródle.
                    sourceEnd = clip.metadataSourceEnd.value_or(
                        core::PreciseTimeUs{anchor.audioEndUs.value_or(clip.outUs), {}});
                    naturalEnd = clip.outUs == sourceEnd.wholeUs;
                    if (clip.frameRange) {
                        const auto& frames = *clip.frameRange;
                        if (range.frameOriginPts) {
                            sourceOrigin.fraction = frameFraction(frames, *frames.in.presentationPts,
                                                                  *range.frameOriginPts);
                            sourceEnd = {frames.end.timeUs, frameFraction(frames, frames.end.pts,
                                                                         *range.frameOriginPts)};
                        } else {
                            // Rekord bez oryginalnego początku strumienia zachowuje
                            // zapisane I i O oraz dokładną długość z różnicy PTS.
                            const auto spanEnd = core::addTimestampSpan(sourceOrigin,
                                *frames.in.presentationPts, frames.end.pts, frames.timeBaseNum, frames.timeBaseDen);
                            sourceEnd = std::max(core::PreciseTimeUs{frames.end.timeUs, {}}, spanEnd);
                        }
                        naturalEnd = clip.outUs == frames.end.timeUs;
                    }
                }
                const Sample sourceFirst = core::sampleIndexAtOrAfter(sourceOrigin);
                const Sample origin = core::sampleIndexAtOrAfter(timelineOrigin);
                const Sample sourceLast = core::sampleIndexAtOrAfter(sourceEnd);
                const Sample offset = sourceFirst - origin;
                std::optional<TempoRange> tempo;
                if (unitRate) {
                    // Różnice indeksów odpowiadających czasom int64 w µs
                    // mieszczą się w int64 także dla ujemnej kotwicy.
                    if (!clip.reversed) {
                        last = std::min(last, sourceLast - offset);
                    }
                } else {
                    tempo = TempoRange{origin, sourceFirst, sourceLast, clip.rateNum, clip.rateDen};
                }

                if (first < last) {
                    // Każda granica pochodzi z osi filmu, także po seek i zmianie
                    // pozycji klipu. Blok dekodera nie wyznacza fazy obwiedni.
                    const auto fadeInEnd = core::sampleIndexAtOrAfter(
                        {clip.startUs + clip.audio.fadeInUs, clip.startFraction});
                    const auto fadeOutStart = core::sampleIndexAtOrAfter(
                        {range.end.wholeUs - clip.audio.fadeOutUs, range.end.fraction});
                    const auto envelope = [](const auto& fade) -> std::optional<TransitionEnvelope> {
                        if (!fade) {
                            return {};
                        }
                        return TransitionEnvelope{core::sampleIndexAtOrAfter(fade->cut),
                            fade->durationUs * (AudioMixer::sampleRate / 2'000'000.0)};
                    };
                    segments.push_back({first, last, offset, std::move(range.sourcePath),
                        clip.streamIndex, tempo, naturalEnd && last == timelineEnd, true,
                        range.availability, range.fileStamp,
                        fadeInEnd, fadeOutStart, timelineEnd, std::pow(10.0, clip.audio.gainDb / 20.0),
                        envelope(range.transitionIn), envelope(range.transitionOut), clip.reversed, sourceLast,
                        clip.audio.noiseReduction,
                        {clip.audio.duckingDb, clip.audio.duckingAttackMs, clip.audio.duckingReleaseMs}});
                }
            }
            for (std::size_t i = 1; i < segments.size(); ++i) {
                auto& previous = segments[i - 1];
                const auto& current = segments[i];
                if (previous.tempo && previous.tempo == current.tempo && previous.end == current.first
                    && previous.path == current.path && previous.streamIndex == current.streamIndex) {
                    previous.endOfRun = false;
                }
            }
        }
        if (!tracks[voiceTrack].empty()) {
            for (const auto& music : tracks[musicTrack]) {
                if (music.ducking.amountDb == 0.0) {
                    continue;
                }
                const auto aligned = music.first - music.first % voiceWindowFrames;
                const auto first = std::max<Sample>(0, aligned - duckingHistoryFrames);
                if (!voiceAnalysis.empty() && first <= voiceAnalysis.back().end) {
                    voiceAnalysis.back().end = music.end;
                } else {
                    voiceAnalysis.push_back({first, music.end});
                }
            }
        }
    }

    Sample end;
    std::array<std::vector<AudioSegment>, 3> tracks;
    std::vector<VoiceAnalysisRange> voiceAnalysis;
};

struct Ducking {
    // Po analizie porcji miksera historia nadal zawiera początek tej porcji
    // i wszystkie wartości potrzebne do odbudowy powrotu w jej obrębie.
    static constexpr std::size_t historySize = core::AudioParameters::maxDuckingReleaseMs
        + chunkFrames / framesPerMs + 2;

    std::array<float, chunkFrames * channels> voice;
    Sample nextVoice = -1;

    void reset(Sample first)
    {
        historyFirstMs = first / framesPerMs;
        consecutiveMs = 0;
        holdUntilMs = 0;
        loudWindow = false;
        energy = 0.0;
        envelopeMs = -2;
        nextVoice = first;
    }

    void analyze(std::span<const float> pcm)
    {
        while (!pcm.empty()) {
            const auto timeMs = nextVoice / framesPerMs;
            const auto offset = nextVoice % framesPerMs;
            if (offset == 0) {
                consecutiveMs = timeMs < holdUntilMs
                    ? std::min(consecutiveMs + 1, core::AudioParameters::maxDuckingAttackMs) : 0;
                attacks[timeMs % historySize] = consecutiveMs;
            }
            const auto frames = std::min<std::size_t>(framesPerMs - offset, pcm.size() / channels);
            // Moc liczymy przed sumą ścieżek, osobno z obu kanałów.
            for (std::size_t i = 0; i < frames * channels; ++i) {
                const double sample = pcm[i];
                if (std::isfinite(sample)) {
                    energy += sample * sample;
                }
            }
            nextVoice += static_cast<Sample>(frames);
            pcm = pcm.subspan(frames * channels);
            if (nextVoice % voiceWindowFrames == 0) {
                // Dwa kolejne okna ograniczają reakcję na pojedynczy impuls.
                // Podtrzymanie pokrywa krótkie przerwy pomiędzy sylabami.
                const bool loud = energy >= voiceRmsThreshold * voiceRmsThreshold * voiceWindowFrames * channels;
                if (loud && loudWindow) {
                    holdUntilMs = nextVoice / framesPerMs + voiceHoldMs;
                }
                loudWindow = loud;
                energy = 0.0;
            }
        }
    }

    void mixMusic(const AudioSegment& segment, Sample first, std::span<const float> decoded,
                  std::span<float> target)
    {
        while (!target.empty()) {
            const auto timeMs = first / framesPerMs;
            const auto offset = first % framesPerMs;
            const auto frames = std::min<std::size_t>(framesPerMs - offset, target.size() / channels);
            prepareGain(timeMs, segment.ducking);
            for (std::size_t frame = 0; frame < frames; ++frame) {
                const double phase = static_cast<double>(offset + frame) / framesPerMs;
                const auto amplitude = segment.amplitudeAt(first + static_cast<Sample>(frame))
                    * std::lerp(gainFrom, gainTo, phase);
                const auto i = frame * channels;
                target[i] += static_cast<float>(decoded[i] * amplitude);
                target[i + 1] += static_cast<float>(decoded[i + 1] * amplitude);
            }
            first += static_cast<Sample>(frames);
            decoded = decoded.subspan(frames * channels);
            target = target.subspan(frames * channels);
        }
    }

private:
    void advanceEnvelope(Sample timeMs)
    {
        const int attack = std::min(attacks[timeMs % historySize], settings.attackMs);
        // Jednostką jest 1/(attackMs * releaseMs). Szczyt zanika dokładnie
        // po releaseMs krokach, więc starego stanu nie trzeba pamiętać.
        level = std::max(attack * settings.releaseMs, level - settings.attackMs);
    }

    [[nodiscard]] double gain() const
    {
        const double depth = settings.amountDb * level / (settings.attackMs * settings.releaseMs);
        return std::pow(10.0, -depth / 20.0);
    }

    void prepareGain(Sample timeMs, const DuckingSettings& requested)
    {
        if (timeMs == envelopeMs && requested == settings) {
            return;
        }
        if (timeMs == envelopeMs + 1 && requested == settings) {
            gainFrom = gainTo;
        } else {
            settings = requested;
            level = 0;
            for (auto past = std::max(historyFirstMs, timeMs - settings.releaseMs); past < timeMs; ++past) {
                advanceEnvelope(past);
            }
            gainFrom = gain();
        }
        const int previousLevel = level;
        advanceEnvelope(timeMs);
        gainTo = level == previousLevel ? gainFrom : gain();
        envelopeMs = timeMs;
    }

    std::array<int, historySize> attacks;
    Sample historyFirstMs = 0;
    int consecutiveMs = 0;
    Sample holdUntilMs = 0;
    bool loudWindow = false;
    double energy = 0.0;
    Sample envelopeMs = -2;
    DuckingSettings settings{};
    int level = 0;
    double gainFrom = 1.0;
    double gainTo = 1.0;
};

struct TrackReader {
    AudioReader reader;
    const std::filesystem::path* path = nullptr;
    int streamIndex = -1;
    TempoFilter filter;
    std::optional<TempoRange> activeTempo;
    Sample nextInput = 0;
    Sample nextOutput = 0;
    std::array<float, chunkFrames * channels> input;
    Sample inputFirst = 0;
    Sample inputEnd = 0;
    std::size_t quietFrames = 0;
    std::optional<Sample> attackOutput;
    std::vector<float> ready;
    std::size_t consumed = 0;
    std::array<float, chunkFrames * channels> tail;
    std::size_t tailSize = 0;
    bool flushed = false;
    std::vector<float> reversedPcm;
    Sample reverseFirst = 0;
    Sample reverseEnd = 0;
    std::unique_ptr<NoiseReduction> noise;
    const AudioSegment* noiseSegment = nullptr;

    AudioReadResult readReverse(const AudioSegment& segment, Sample first, std::span<float> destination,
                                std::stop_token shutdown, std::stop_token request)
    {
        // Odbij granice na siatce PCM. Każda para L/R pozostaje razem.
        const auto top = segment.timelineEnd + segment.sourceOffset;
        const auto limit = std::min(top, segment.sourceLimit);
        auto cursor = top - (first - segment.first);
        const auto bottom = top - (segment.end - segment.first);
        const auto silence = std::min<Sample>(destination.size() / channels,
                                            std::max<Sample>(0, cursor - limit));
        const auto padding = static_cast<std::size_t>(silence) * channels;
        std::ranges::fill(destination.first(padding), 0.f);
        destination = destination.subspan(padding);
        cursor -= silence;
        while (!destination.empty()) {
            if (shutdown.stop_requested() || request.stop_requested()) {
                return {AudioReadStatus::Cancelled, {}};
            }
            if (!(reverseFirst < cursor && cursor <= reverseEnd)) {
                // Te same granice bloków przy odtwarzaniu sekwencyjnym i skoku.
                const auto distance = limit - cursor;
                const auto windowEnd = cursor + distance % static_cast<Sample>(reverseWindowFrames);
                const auto windowFirst = std::max(bottom, windowEnd - static_cast<Sample>(reverseWindowFrames));
                reverseFirst = reverseEnd = 0;
                reversedPcm.resize(static_cast<std::size_t>(windowEnd - windowFirst) * channels);
                if (auto result = reader.readInto(windowFirst, reversedPcm, request); !result) {
                    return result;
                }
                reverseFirst = windowFirst;
                reverseEnd = windowEnd;
            }
            const auto count = std::min<Sample>(destination.size() / channels, cursor - reverseFirst);
            for (Sample i = 0; i < count; ++i) {
                const auto index = static_cast<std::size_t>(cursor - 1 - i - reverseFirst) * channels;
                std::copy_n(reversedPcm.data() + index, channels, destination.data() + i * channels);
            }
            cursor -= count;
            destination = destination.subspan(static_cast<std::size_t>(count) * channels);
        }
        return {AudioReadStatus::Ok, {}};
    }

    AudioReadResult startTempoSection(const TempoRange& range)
    {
        if (auto opened = filter.reset(range.numerator, range.denominator); !opened) {
            return {AudioReadStatus::Error, std::move(opened.error)};
        }
        attackOutput.reset();
        ready.clear();
        consumed = 0;
        tailSize = 0;
        flushed = false;
        return {AudioReadStatus::Ok, {}};
    }

    AudioReadResult pumpTempo(std::stop_token shutdown, std::stop_token request)
    {
        const auto cancelled = [&] { return shutdown.stop_requested() || request.stop_requested(); };
        if (cancelled()) {
            return {AudioReadStatus::Cancelled, {}};
        }
        ready.erase(ready.begin(), ready.begin() + consumed);
        consumed = 0;
        const auto& range = *activeTempo;
        if (nextInput < range.sourceEnd) {
            if (nextInput == inputEnd) {
                const auto frames = std::min<Sample>(chunkFrames, range.sourceEnd - nextInput);
                if (auto result = reader.readInto(nextInput, std::span{input}.first(frames * channels), request);
                    !result) {
                    return result;
                }
                inputFirst = nextInput;
                inputEnd += frames;
            }
            const auto pending = std::span{input}.subspan(
                static_cast<std::size_t>(nextInput - inputFirst) * channels,
                static_cast<std::size_t>(inputEnd - nextInput) * channels);
            std::size_t count = 0;
            // Wyszukaj atak na wejściu, zanim okna atempo dostaną próbki po ciszy.
            for (; count < pending.size(); count += channels) {
                const float peak = std::max(std::abs(pending[count]), std::abs(pending[count + 1]));
                if (quietFrames == quietFramesForAttack) {
                    if (peak >= attackPeak) {
                        attackOutput = range.outputAt(nextInput + static_cast<Sample>(count / channels));
                        quietFrames = 0;
                        break;
                    }
                } else {
                    quietFrames = peak <= quietPeak ? quietFrames + 1 : 0;
                }
            }
            const auto samples = pending.first(count);
            const auto keep = std::min(tailSize, tail.size() - samples.size());
            if (keep < tailSize) {
                std::copy_n(tail.data() + tailSize - keep, keep, tail.data());
            }
            std::ranges::copy(samples, tail.data() + keep);
            tailSize = keep + samples.size();
            nextInput += static_cast<Sample>(count / channels);
            auto filtered = filter.push(samples);
            if (!filtered) {
                return {filtered.status, std::move(filtered.error)};
            }
            ready.insert(ready.end(), filtered.samples.begin(), filtered.samples.end());
            if (!attackOutput) {
                if (ready.size() > maxPendingTempoSamples) {
                    return {AudioReadStatus::Error, "Filtr tempa przekroczył bufor synchronizacji."};
                }
                return {AudioReadStatus::Ok, {}};
            }
        }

        // atempo składa okna i jego naturalny EOF nie gwarantuje wymaganej
        // liczby próbek. Podaj odbicie ostatniego okna jako ograniczone
        // dopełnienie, bez próbek za granicą edycji lub z następnego ataku.
        // Oś odetnie nadmiar.
        std::array<float, chunkFrames * channels> padding{};
        const auto tailFrames = tailSize / channels;
        for (std::size_t block = 0; block < tempoPaddingBlocks; ++block) {
            if (cancelled()) {
                return {AudioReadStatus::Cancelled, {}};
            }
            if (attackOutput && static_cast<Sample>(ready.size() / channels) >= *attackOutput - nextOutput) {
                break;
            }
            if (tailFrames) {
                for (std::size_t i = 0; i < chunkFrames; ++i) {
                    const auto phase = (block * chunkFrames + i) % (2 * tailFrames);
                    const auto frame = phase < tailFrames ? tailFrames - 1 - phase : phase - tailFrames;
                    std::copy_n(tail.data() + frame * channels, channels, padding.data() + i * channels);
                }
            }
            auto filtered = filter.push(padding);
            if (!filtered) {
                return {filtered.status, std::move(filtered.error)};
            }
            ready.insert(ready.end(), filtered.samples.begin(), filtered.samples.end());
        }
        auto filtered = filter.finish();
        if (!filtered) {
            return {filtered.status, std::move(filtered.error)};
        }
        ready.insert(ready.end(), filtered.samples.begin(), filtered.samples.end());
        flushed = true;
        return {AudioReadStatus::Ok, {}};
    }

    AudioReadResult readTempo(const AudioSegment& segment, Sample first, std::span<float> destination,
                              std::stop_token shutdown, std::stop_token request)
    {
        const auto& range = *segment.tempo;
        if (!activeTempo || *activeTempo != range || first != nextOutput) {
            activeTempo.reset();
            if (auto result = startTempoSection(range); !result) {
                return result;
            }
            activeTempo = range;
            nextOutput = range.timelineOrigin;
            // Bardzo krótki zakres może być pusty na siatce źródła, ale po
            // spowolnieniu zajmować próbkę na osi. Użyj wtedy ostatniej próbki brzegu.
            nextInput = std::min(range.sourceFirst, range.sourceEnd - 1);
            inputFirst = inputEnd = nextInput;
            quietFrames = 0;
        }
        // Odtwórz historię atempo od wspólnej kotwicy, pomijając wyjście
        // przed celem. Bloki wejściowe są takie same przy seek i odtwarzaniu.
        while (!destination.empty()) {
            if (attackOutput && nextOutput == *attackOutput) {
                // Zachowaj zdekodowany blok wejścia. Jego pierwsza niepodana
                // próbka należy już do nowego odcinka filtra.
                if (auto result = startTempoSection(range); !result) {
                    return result;
                }
            }
            auto available = static_cast<Sample>((ready.size() - consumed) / channels);
            // Nie zatwierdzaj wyjścia poza rozpoznanym wejściem. Dzięki temu
            // żaden blok odczytu nie może minąć jeszcze niewykrytego ataku.
            if (nextInput < range.sourceEnd) {
                available = std::clamp(range.outputAt(nextInput) - nextOutput, Sample{0}, available);
            }
            if (available == 0) {
                if (flushed) {
                    return {AudioReadStatus::Error, "Filtr tempa zwrócił za mało próbek dla zakresu klipu."};
                }
                if (auto result = pumpTempo(shutdown, request); !result) {
                    return result;
                }
                continue;
            }
            if (nextOutput < first) {
                const auto skip = static_cast<std::size_t>(
                    std::min(available, first - nextOutput));
                consumed += skip * channels;
                nextOutput += static_cast<Sample>(skip);
                continue;
            }
            const auto frames = std::min(available, static_cast<Sample>(destination.size() / channels));
            const auto samples = static_cast<std::size_t>(frames) * channels;
            std::copy_n(ready.data() + consumed, samples, destination.data());
            consumed += samples;
            nextOutput += static_cast<Sample>(samples / channels);
            destination = destination.subspan(samples);
        }
        if (segment.endOfRun && nextOutput == segment.end) {
            if (segment.naturalEnd) {
                while (attackOutput || !flushed) {
                    if (attackOutput) {
                        if (auto result = startTempoSection(range); !result) {
                            return result;
                        }
                    }
                    consumed = ready.size();
                    if (auto result = pumpTempo(shutdown, request); !result) {
                        return result;
                    }
                }
            } else if (!flushed) {
                // Na przyciętym brzegu potrzebne próbki są już skopiowane.
                // Odbierz bufor grafu bez dekodowania pozostałej części źródła.
                auto remainder = filter.finish();
                if (!remainder) {
                    return {remainder.status, std::move(remainder.error)};
                }
                flushed = true;
            }
        }
        return {AudioReadStatus::Ok, {}};
    }

    AudioReadResult read(const AudioSegment& segment, Sample first, std::span<float> destination,
                         std::stop_token shutdown, std::stop_token request)
    {
        if (noiseSegment != &segment) {
            noiseSegment = nullptr;
        }
        using A = core::SourceAvailability;
        if (segment.tempo || segment.reversed || segment.fileStamp
            || segment.availability == A::Missing || segment.availability == A::Unreadable) {
            try {
                media::requireSourceFile(segment.path, segment.availability, segment.fileStamp);
            } catch (const std::exception& error) {
                reader.close();
                path = nullptr;
                activeTempo.reset();
                noiseSegment = nullptr;
                return {AudioReadStatus::Error, error.what()};
            }
        }
        if (!path || *path != segment.path || streamIndex != segment.streamIndex
            || ((segment.tempo || segment.reversed) && !reader.hasAudio())) {
            path = nullptr;
            activeTempo.reset();
            reverseFirst = reverseEnd = 0;
            noiseSegment = nullptr;
            auto opened = segment.tempo || segment.reversed || segment.fileStamp
                ? reader.openInterruptibly(segment.path, segment.streamIndex, shutdown, request)
                : reader.openForMixing(segment.path, segment.streamIndex, shutdown, request);
            if (!opened) {
                if (shutdown.stop_requested() || request.stop_requested()) {
                    return {AudioReadStatus::Cancelled, {}};
                }
                return {AudioReadStatus::Error, std::move(opened.error)};
            }
            path = &segment.path;
            streamIndex = segment.streamIndex;
        }
        if (!segment.tempo) {
            activeTempo.reset();
        }
        const auto readMapped = [&](Sample position, std::span<float> samples) {
            if (segment.reversed) {
                return readReverse(segment, position, samples, shutdown, request);
            }
            if (segment.tempo && reader.hasAudio()) {
                return readTempo(segment, position, samples, shutdown, request);
            }
            return reader.readInto(position + segment.sourceOffset, samples, request);
        };
        AudioReadResult result;
        try {
            if (segment.noiseReduction > 0.0 && reader.hasAudio()) {
                if (!noise) {
                    noise = std::make_unique<NoiseReduction>();
                }
                if (noiseSegment != &segment) {
                    noise->reset();
                    noiseSegment = &segment;
                }
                // Odczyt wyprzedzający kończy się na brzegu segmentu.
                // Kolejne okna dzielą próbki i zachowują ciągłość wejścia atempo.
                const auto readLocal = [&](Sample position, std::span<float> samples) {
                    return readMapped(segment.first + position, samples);
                };
                result = noise->read(first - segment.first, segment.end - segment.first,
                    segment.noiseReduction, destination, std::cref(readLocal), shutdown, request);
            } else {
                result = readMapped(first, destination);
            }
        } catch (const std::bad_alloc&) {
            result = {AudioReadStatus::Error, "Brak pamięci na próbki miksu."};
        }
        if (!result) {
            activeTempo.reset();
            noiseSegment = nullptr;
        }
        if (result.status == AudioReadStatus::Error) {
            reader.close();
            path = nullptr;
        }
        return result;
    }
};

} // namespace

struct AudioMixer::State {
    State(const core::ProjectEvaluator& project, std::stop_token shutdown)
        : plan(project), shutdown(shutdown)
    {
    }

    [[nodiscard]] bool cancelled(std::stop_token request) const noexcept
    {
        return shutdown.stop_requested() || request.stop_requested();
    }

    [[nodiscard]] std::size_t cursorAt(std::size_t track, Sample first) const
    {
        const auto& segments = plan.tracks[track];
        const auto found = std::ranges::upper_bound(segments, first, {}, &AudioSegment::end);
        return static_cast<std::size_t>(found - segments.begin());
    }

    [[nodiscard]] AudioReadResult mixTrack(std::size_t track, Sample first, std::span<float> output,
        std::size_t& cursor, Ducking* effect, std::stop_token request)
    {
        const auto end = first + static_cast<Sample>(output.size() / channels);
        const auto& segments = plan.tracks[track];
        while (cursor < segments.size() && segments[cursor].first < end) {
            if (cancelled(request)) {
                return {AudioReadStatus::Cancelled, {}};
            }
            const auto& segment = segments[cursor];
            const auto begin = std::max(first, segment.first);
            const auto last = std::min(end, segment.end);
            auto decoded = std::span{scratch}.first(static_cast<std::size_t>(last - begin) * channels);
            auto result = readers[track].read(segment, begin, decoded, shutdown, request);
            if (!result) {
                return result;
            }
            auto target = output.subspan(static_cast<std::size_t>(begin - first) * channels, decoded.size());
            if (effect && segment.ducking.amountDb > 0.0) {
                effect->mixMusic(segment, begin, decoded, target);
            } else {
                for (std::size_t i = 0; i < target.size(); i += channels) {
                    const auto amplitude = segment.amplitudeAt(begin + static_cast<Sample>(i / channels));
                    target[i] += static_cast<float>(decoded[i] * amplitude);
                    target[i + 1] += static_cast<float>(decoded[i + 1] * amplitude);
                }
            }
            if (segment.end > end) {
                break;
            }
            ++cursor;
        }
        return {AudioReadStatus::Ok, {}};
    }

    [[nodiscard]] AudioReadResult analyzeVoice(Sample first, std::span<float> pcm,
        std::size_t& cursor, std::stop_token request)
    {
        if (cancelled(request)) {
            return {AudioReadStatus::Cancelled, {}};
        }
        std::ranges::fill(pcm, 0.0f);
        if (auto result = mixTrack(voiceTrack, first, pcm, cursor, nullptr, request); !result) {
            return result;
        }
        ducking->analyze(pcm);
        return {AudioReadStatus::Ok, {}};
    }

    [[nodiscard]] AudioReadResult prepareVoice(Sample first, std::size_t frames,
        Sample analysisStart, std::size_t& cursor, std::stop_token request)
    {
        if (!ducking) {
            try {
                ducking = std::make_unique<Ducking>();
            } catch (const std::bad_alloc&) {
                return {AudioReadStatus::Error, "Brak pamięci na analizę ściszania muzyki."};
            }
        }
        auto pcm = std::span{ducking->voice};
        if (ducking->nextVoice != first) {
            // Rozgrzewka mieści pełny atak, powrót i okna potrzebne do detekcji.
            // Granice okien są wspólne dla odczytu ciągłego i skoku.
            const auto aligned = first - first % voiceWindowFrames;
            const auto warmStart = std::max(std::min(analysisStart, aligned), aligned - duckingHistoryFrames);
            ducking->reset(warmStart);
            auto warmCursor = cursorAt(voiceTrack, warmStart);
            for (auto position = warmStart; position < first;) {
                const auto count = std::min<Sample>(chunkFrames, first - position);
                if (auto result = analyzeVoice(position, pcm.first(static_cast<std::size_t>(count) * channels),
                                               warmCursor, request); !result) {
                    return result;
                }
                position += count;
            }
        }
        return analyzeVoice(first, pcm.first(frames * channels), cursor, request);
    }

    const AudioPlan plan;
    const std::stop_token shutdown;
    std::array<TrackReader, 3> readers;
    std::array<float, chunkFrames * channels> scratch;
    std::unique_ptr<Ducking> ducking;
    std::optional<Sample> nextSample;
};

AudioMixer::AudioMixer(const core::Project& project, std::stop_token shutdown)
    : AudioMixer(core::ProjectEvaluator(project), shutdown)
{
}

AudioMixer::AudioMixer(const core::ProjectEvaluator& project, std::stop_token shutdown)
    : state_(std::make_unique<State>(project, shutdown))
{
}

AudioMixer::~AudioMixer() = default;

std::int64_t AudioMixer::endSample() const noexcept
{
    return state_->plan.end;
}

AudioMixBlock AudioMixer::read(Sample firstSample, std::size_t sampleCount, std::stop_token request)
{
    std::vector<float> samples;
    if (!validRange(firstSample, sampleCount) || sampleCount > samples.max_size() / channels) {
        return {AudioReadStatus::Error, {}, invalidRange};
    }
    if (state_->cancelled(request)) {
        return {AudioReadStatus::Cancelled, {}, {}};
    }
    try {
        samples.resize(sampleCount * channels);
    } catch (const std::bad_alloc&) {
        return {AudioReadStatus::Error, {}, "Brak pamięci na żądany blok miksu."};
    }
    auto result = readInto(firstSample, samples, request);
    if (!result) {
        return {result.status, {}, std::move(result.error)};
    }
    return {AudioReadStatus::Ok, std::move(samples), {}, result.peakBeforeLimit, result.stereoPeakBeforeLimit};
}

AudioMixResult AudioMixer::readInto(Sample firstSample, std::span<float> destination,
                                    std::stop_token request)
{
    return mix(firstSample, destination, {}, request);
}

AudioMixResult AudioMixer::readIntoMetered(Sample firstSample, std::span<float> destination,
    std::span<StereoPeak> peaks, std::stop_token request)
{
    if (peaks.size() != destination.size() / channels) {
        return {AudioReadStatus::Error, invalidRange};
    }
    return mix(firstSample, destination, peaks, request);
}

AudioMixResult AudioMixer::mix(Sample firstSample, std::span<float> destination,
    std::span<StereoPeak> peaks, std::stop_token request)
{
    if (destination.size() % channels || !validRange(firstSample, destination.size() / channels)) {
        return {AudioReadStatus::Error, invalidRange};
    }
    if (state_->cancelled(request)) {
        return {AudioReadStatus::Cancelled, {}};
    }

    if (state_->nextSample != firstSample) {
        for (auto& reader : state_->readers) {
            reader.activeTempo.reset();
        }
        if (state_->ducking) {
            state_->ducking->nextVoice = -1;
        }
    }
    state_->nextSample.reset();
    std::array<std::size_t, 3> cursors{};
    for (std::size_t track = 0; track < cursors.size(); ++track) {
        cursors[track] = state_->cursorAt(track, firstSample);
    }
    const auto& voiceAnalysis = state_->plan.voiceAnalysis;
    auto analysis = std::ranges::upper_bound(voiceAnalysis, firstSample, {}, &VoiceAnalysisRange::end);

    StereoPeak peak;
    while (!destination.empty()) {
        if (state_->cancelled(request)) {
            return {AudioReadStatus::Cancelled, {}};
        }
        const auto frames = std::min(chunkFrames, destination.size() / channels);
        const auto chunkEnd = firstSample + static_cast<Sample>(frames);
        auto output = destination.first(frames * channels);
        std::ranges::fill(output, 0.0f);

        while (analysis != voiceAnalysis.end() && analysis->end <= firstSample) {
            ++analysis;
        }
        const bool hasVoiceAnalysis = analysis != voiceAnalysis.end() && analysis->first < chunkEnd;
        if (hasVoiceAnalysis) {
            // Analiza i słyszalny Voice dostają te same próbki po R21, gain i fades.
            if (auto result = state_->prepareVoice(firstSample, frames, analysis->first,
                                                   cursors[voiceTrack], request); !result) {
                return {result.status, std::move(result.error)};
            }
        }

        for (std::size_t track = 0; track < cursors.size(); ++track) {
            if (hasVoiceAnalysis && track == voiceTrack) {
                for (std::size_t i = 0; i < output.size(); ++i) {
                    output[i] += state_->ducking->voice[i];
                }
                continue;
            }
            auto* effect = hasVoiceAnalysis && track == musicTrack ? state_->ducking.get() : nullptr;
            if (auto result = state_->mixTrack(track, firstSample, output, cursors[track], effect, request);
                !result) {
                return {result.status, std::move(result.error)};
            }
        }

        for (std::size_t frame = 0; frame < frames; ++frame) {
            auto& left = output[frame * channels];
            auto& right = output[frame * channels + 1];
            if (std::isnan(left)) left = 0.0f;
            if (std::isnan(right)) right = 0.0f;
            const StereoPeak current{std::abs(left), std::abs(right)};
            peak.left = std::max(peak.left, current.left);
            peak.right = std::max(peak.right, current.right);
            if (!peaks.empty()) {
                peaks[frame] = current;
            }
            left = std::clamp(left, -1.0f, 1.0f);
            right = std::clamp(right, -1.0f, 1.0f);
        }
        if (!peaks.empty()) {
            peaks = peaks.subspan(frames);
        }
        destination = destination.subspan(output.size());
        firstSample = chunkEnd;
    }
    if (state_->cancelled(request)) {
        return {AudioReadStatus::Cancelled, {}};
    }
    state_->nextSample = firstSample;
    return {AudioReadStatus::Ok, {}, std::max(peak.left, peak.right), peak};
}

} // namespace montaz::audio
