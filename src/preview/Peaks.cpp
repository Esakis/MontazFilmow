#include "preview/Peaks.h"

#include "audio/AudioReader.h"
#include "cache/CacheStore.h"

#include <QDataStream>
#include <QIODevice>
#include "core/Trim.h"
#include "media/SourceFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace montaz::preview {

std::int64_t peakSampleBoundary(const core::AudioClipRange& range, core::PreciseTimeUs timelineTime)
{
    const auto& clip = range.clip;
    core::Stream video{.startUs = 0, .startPts = range.frameOriginPts};
    const auto timing = core::trimTiming(clip, video);
    auto sourceOrigin = timing.audioSourceOrigin;
    auto timelineOrigin = timing.audioTimelineOrigin;
    const core::PreciseTimeUs clipStart{clip.startUs, clip.startFraction};
    if (clip.rateNum != clip.rateDen && (timing.sourceIn < sourceOrigin || clipStart < timelineOrigin)) {
        sourceOrigin = timing.sourceIn;
        timelineOrigin = clipStart;
    }

    const auto time = std::clamp(timelineTime, clipStart, range.end);
    const auto timelineFirst = core::sampleIndexAtOrAfter(timelineOrigin);
    const auto sourceFirst = core::sampleIndexAtOrAfter(sourceOrigin);
    const auto sourceLast = core::sampleIndexAtOrAfter(timing.audioSourceEnd);
    const auto elapsedSamples = core::sampleIndexAtOrAfter(time) - timelineFirst;
    if (clip.reversed) {
        const auto first = core::sampleIndexAtOrAfter(clipStart);
        const auto end = core::sampleIndexAtOrAfter(range.end);
        return std::min(sourceLast, sourceFirst + end - timelineFirst
            - (core::sampleIndexAtOrAfter(time) - first));
    }
    if (clip.rateNum == clip.rateDen) {
        return std::min(sourceLast, sourceFirst + elapsedSamples);
    }

    // Kotwice są na siatce miksera, a granica wizualizacji może wypaść
    // między jej próbkami. Zaokrąglij dopiero po przeliczeniu tempa.
    constexpr auto sampleRate = std::int64_t{audio::AudioReader::sampleRate};
    const auto divisor = std::gcd(sampleRate, clip.rateDen);
    const auto factor = sampleRate / divisor;
    if (clip.rateNum <= std::numeric_limits<std::int64_t>::max() / factor) {
        const auto originTime = core::scalePreciseTime({timelineFirst, {}},
            core::Rate(1'000'000, sampleRate));
        if (time < originTime) {
            return std::min(sourceLast, sourceFirst);
        }
        const auto exact = core::frameIndexAtOrAfter(core::subtractPreciseTime(time, originTime),
            core::Rate(clip.rateNum * factor, clip.rateDen / divisor));
        return std::min(sourceLast, sourceFirst + exact);
    }
    const auto offset = core::scalePreciseTime({elapsedSamples, {}}, core::Rate(clip.rateNum, clip.rateDen));
    return std::min(sourceLast, sourceFirst + offset.wholeUs + (offset.fraction.numerator() != 0));
}

PeakResult readPeaks(const core::AudioClipRange& clip,
                     std::span<const std::int64_t> boundaries, std::stop_token stop)
{
    return readPeaks(clip, boundaries, stop, nullptr);
}

PeakResult readPeaks(const core::AudioClipRange& clip, std::span<const std::int64_t> boundaries,
                     std::stop_token stop, cache::CacheStore* store, bool* cacheHit)
{
    if (cacheHit) {
        *cacheHit = false;
    }
    if (boundaries.size() < 2 || boundaries.size() > maxPeakBins + 1
        || !std::ranges::is_sorted(boundaries)) {
        return {{}, "Nieprawidłowe granice przedziałów przebiegu dźwięku."};
    }
    if (stop.stop_requested()) {
        return {};
    }
    if (clip.availability == core::SourceAvailability::Missing
        || clip.availability == core::SourceAvailability::Unreadable) {
        return {{}, "Brakuje dostępnego pliku dźwiękowego. Wskaż plik w bibliotece."};
    }
    try {
        const auto file = media::checkSourceFile(clip.sourcePath, clip.fileStamp, true);
        if (file.availability != core::SourceAvailability::Available) {
            return {{}, file.error.toStdString()};
        }
        QByteArray key;
        if (store) {
            QByteArray parameters;
            QDataStream out(&parameters, QIODevice::WriteOnly);
            out << qint32(clip.clip.streamIndex) << qint32(audio::AudioReader::sampleRate)
                << qint32(audio::AudioReader::channelCount) << quint32(boundaries.size());
            for (const auto boundary : boundaries) {
                out << qint64(boundary);
            }
            key = cache::CacheStore::makeKey(clip.sourcePath, "peaks", 1, parameters);
            constexpr qsizetype bytesPerBin = 2 * sizeof(float);
            if (const auto entry = store->read(key); entry
                && entry->data.size() == qsizetype(boundaries.size() - 1) * bytesPerBin) {
                QDataStream in(entry->data);
                in.setFloatingPointPrecision(QDataStream::SinglePrecision);
                std::vector<AudioPeak> bins(boundaries.size() - 1);
                for (auto& peak : bins) {
                    in >> peak.minimum >> peak.maximum;
                }
                if (in.status() == QDataStream::Ok && std::ranges::all_of(bins, [](const AudioPeak& peak) {
                    return std::isfinite(peak.minimum) && std::isfinite(peak.maximum)
                        && peak.minimum <= peak.maximum;
                })) {
                    if (cacheHit) {
                        *cacheHit = true;
                    }
                    return {std::move(bins), {}};
                }
            }
        }
        audio::AudioReader reader;
        if (const auto opened = reader.openInterruptibly(clip.sourcePath, clip.clip.streamIndex, stop);
            !opened) {
            return stop.stop_requested() ? PeakResult{} : PeakResult{{}, opened.error};
        }
        std::vector<AudioPeak> bins(boundaries.size() - 1);
        constexpr std::size_t chunkFrames = 4096;
        constexpr int channels = audio::AudioReader::channelCount;
        std::array<float, chunkFrames * channels> samples;
        std::size_t bin = 0;
        bool hasSamples = false;
        auto cursor = boundaries.front();
        while (cursor < boundaries.back()) {
            if (stop.stop_requested()) {
                return {};
            }
            const auto remaining = static_cast<std::uint64_t>(boundaries.back())
                - static_cast<std::uint64_t>(cursor);
            const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, chunkFrames));
            const auto read = reader.readPreviewInto(cursor, std::span(samples).first(frames * channels), stop);
            if (!read) {
                return {{}, read.error};
            }
            for (std::size_t frame = 0; frame < frames; ++frame, ++cursor) {
                while (cursor >= boundaries[bin + 1]) {
                    ++bin;
                    hasSamples = false;
                }
                for (int channel = 0; channel < channels; ++channel) {
                    const float raw = samples[frame * channels + channel];
                    const float value = std::isfinite(raw) ? raw : 0.f;
                    auto& peak = bins[bin];
                    if (hasSamples) {
                        peak.minimum = std::min(peak.minimum, value);
                        peak.maximum = std::max(peak.maximum, value);
                    } else {
                        peak = {value, value};
                        hasSamples = true;
                    }
                }
            }
        }
        if (!key.isEmpty() && !stop.stop_requested()) {
            QByteArray data;
            QDataStream out(&data, QIODevice::WriteOnly);
            out.setFloatingPointPrecision(QDataStream::SinglePrecision);
            for (const auto& peak : bins) {
                out << peak.minimum << peak.maximum;
            }
            static_cast<void>(store->write(key, data));
        }
        return {std::move(bins), {}};
    } catch (const std::exception& error) {
        return {{}, error.what()};
    }
}

} // namespace montaz::preview
