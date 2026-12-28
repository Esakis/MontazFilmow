#pragma once

#include "core/Evaluate.h"

#include <cstddef>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace montaz::cache { class CacheStore; }

namespace montaz::preview {

struct AudioPeak {
    float minimum = 0;
    float maximum = 0;
};

struct PeakResult {
    std::vector<AudioPeak> bins;
    std::string error;
};

inline constexpr std::size_t maxPeakBins = 2048;

// Granice źródła w ramkach stereo 48 kHz. Przedziały są prawostronnie otwarte.
// Każdy punkt łączy skrajne wartości obu kanałów.
[[nodiscard]] PeakResult readPeaks(const core::AudioClipRange& clip,
    std::span<const std::int64_t> sampleBoundaries, std::stop_token stop = {});
[[nodiscard]] PeakResult readPeaks(const core::AudioClipRange& clip,
    std::span<const std::int64_t> sampleBoundaries, std::stop_token stop, cache::CacheStore* store, bool* cacheHit = nullptr);
[[nodiscard]] std::int64_t peakSampleBoundary(const core::AudioClipRange& clip,
    core::PreciseTimeUs timelineTime);

} // namespace montaz::preview
