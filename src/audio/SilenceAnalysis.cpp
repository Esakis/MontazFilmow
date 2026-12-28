#include "audio/SilenceAnalysis.h"

#include "audio/AudioMixer.h"
#include "media/SourceFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace montaz::audio {
namespace {

constexpr int windowFrames = AudioMixer::sampleRate / 100;
constexpr int blockFrames = windowFrames * 10;

bool quietWindow(std::span<const float> samples, double meanSquareLimit, double peakLimit)
{
    std::array<double, AudioMixer::channelCount> sum{};
    for (std::size_t offset = 0; offset < samples.size(); offset += sum.size()) {
        for (std::size_t channel = 0; channel < sum.size(); ++channel) {
            const double level = samples[offset + channel];
            if (!std::isfinite(level) || std::abs(level) > peakLimit) {
                return false;
            }
            sum[channel] += level * level;
        }
    }
    const double limit = meanSquareLimit * (samples.size() / sum.size());
    return std::ranges::all_of(sum, [limit](double energy) { return energy <= limit; });
}

core::CueRange cutRange(std::int64_t first, std::int64_t end, core::CueRange clip,
                        const core::Rate& grid)
{
    const core::Rate sampleGrid(AudioMixer::sampleRate, 1);
    auto start = core::preciseFrameStart(first, sampleGrid);
    auto finish = core::preciseFrameStart(end, sampleGrid);
    if (first == core::sampleIndexAtOrAfter(clip.start)) {
        start = clip.start;
    } else {
        start = core::preciseFrameStart(core::frameIndexAtOrAfter(start, grid), grid);
    }
    if (end == core::sampleIndexAtOrAfter(clip.end)) {
        finish = clip.end;
    } else {
        const auto boundary = core::frameIndexAtOrAfter(finish, grid);
        const auto rounded = core::preciseFrameStart(boundary, grid);
        if (finish < rounded) {
            finish = core::preciseFrameStart(boundary - 1, grid);
        }
    }
    return {start, finish};
}

} // namespace

SilenceAnalysisResult analyzeSilence(core::Profile profile, core::Clip audio, core::Source source,
    bool paired, double thresholdDb, int minimumMs, int paddingMs,
    std::stop_token stop, const std::function<void(int)>& progress)
{
    if (stop.stop_requested()) {
        return {};
    }
    const core::CueRange clip{{audio.startUs, audio.startFraction}, core::clipEndTime(audio)};
    const auto first = core::sampleIndexAtOrAfter(clip.start);
    const auto last = core::sampleIndexAtOrAfter(clip.end);
    const auto file = media::checkSourceFile(source.path, source.fileStamp, true);
    if (!file.stamp) {
        return {.error = file.error};
    }
    source.fileStamp = file.stamp;
    source.availability = file.availability;
    core::Project isolated;
    isolated.profile = profile;
    isolated.sources.push_back(std::move(source));
    audio.linkId.reset();
    isolated.clips.push_back(std::move(audio));
    AudioMixer mixer(isolated, stop);

    SilenceAnalysisResult result;
    result.sourceStamp = file.stamp;
    const core::Rate grid(paired ? profile.fpsNum : AudioMixer::sampleRate, paired ? profile.fpsDen : 1);
    const auto minimumFrames = std::int64_t{minimumMs} * AudioMixer::sampleRate / 1000;
    const auto paddingFrames = std::int64_t{paddingMs} * AudioMixer::sampleRate / 1000;
    const auto meanSquareLimit = std::pow(10.0, thresholdDb / 10.0);
    // Impuls o szczycie 6 dB powyżej progu chroni całe okno niezależnie od RMS.
    const auto peakLimit = std::pow(10.0, (thresholdDb + 6.0) / 20.0);
    const auto appendRange = [&](std::int64_t begin, std::int64_t end) {
        if (end - begin < minimumFrames || end - begin <= 2 * paddingFrames) {
            return;
        }
        const auto range = cutRange(begin + paddingFrames, end - paddingFrames, clip, grid);
        if (range.start < range.end) {
            result.ranges.push_back(range);
        }
    };

    std::array<float, blockFrames * AudioMixer::channelCount> buffer;
    std::optional<std::int64_t> quietStart;
    bool hasSound = false;
    int reported = 0;
    for (auto position = first; position < last;) {
        if (stop.stop_requested()) {
            return {};
        }
        const auto frames = std::min<std::int64_t>(blockFrames, last - position);
        const auto samples = std::span(buffer).first(frames * AudioMixer::channelCount);
        const auto block = mixer.readInto(position, samples, stop);
        if (!block) {
            return {.error = QString::fromStdString(block.error)};
        }
        for (std::int64_t offset = 0; offset < frames; offset += windowFrames) {
            const auto size = std::min<std::int64_t>(windowFrames, frames - offset);
            const auto window = samples.subspan(offset * AudioMixer::channelCount, size * AudioMixer::channelCount);
            if (quietWindow(window, meanSquareLimit, peakLimit)) {
                if (!quietStart) {
                    quietStart = position + offset;
                }
            } else {
                hasSound = true;
                if (quietStart) {
                    appendRange(*quietStart, position + offset);
                    quietStart.reset();
                }
            }
        }
        if (result.ranges.size() > core::maxSilenceRanges) {
            break;
        }
        position += frames;
        const auto percent = static_cast<int>((position - first) * 99 / (last - first));
        if (percent > reported) {
            reported = percent;
            progress(percent);
        }
    }
    if (!hasSound) {
        result.error = QStringLiteral("Cały klip jest poniżej progu ciszy. Obniż próg, aby poszukać cichszych fragmentów.");
    } else if (quietStart) {
        appendRange(*quietStart, last);
    }
    if (result.ranges.size() > core::maxSilenceRanges) {
        return {.error = QStringLiteral("Wykryto ponad %1 fragmentów. Zwiększ minimalny czas ciszy lub przeanalizuj krótszy klip.")
            .arg(static_cast<int>(core::maxSilenceRanges))};
    }
    return result;
}

} // namespace montaz::audio
