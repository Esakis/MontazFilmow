#include "core/Stabilization.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace montaz::core {

bool StabilizationCurve::isValid() const noexcept
{
    if (streamIndex < 0 || !(strength > 0 && strength <= 1)
        || sourceIn < PreciseTimeUs{} || !(sourceIn < sourceOut)
        || samples.empty() || samples.size() > maxStabilizationFrames
        || firstIndex > std::numeric_limits<std::uint64_t>::max() - samples.size()) {
        return false;
    }
    return std::ranges::is_sorted(samples, {}, &StabilizationSample::timeUs)
        && samples.back().timeUs <= sourceOut.wholeUs
        && std::ranges::all_of(samples, [](const StabilizationSample& sample) {
            return sample.zoom >= 1 && sample.zoom <= maxStabilizationZoom
                && std::max(std::abs(sample.x), std::abs(sample.y))
                    <= (1 - 1 / sample.zoom) * 0.5 + 1e-12
                && std::isfinite(sample.x) && std::isfinite(sample.y);
        });
}

const StabilizationSample* StabilizationCurve::at(std::uint64_t index, TimeUs timeUs) const noexcept
{
    if (index < firstIndex || index - firstIndex >= samples.size()) {
        return nullptr;
    }
    const auto& sample = samples[static_cast<std::size_t>(index - firstIndex)];
    return sample.timeUs == timeUs ? &sample : nullptr;
}

bool ClipStabilization::operator==(const ClipStabilization& other) const noexcept
{
    return curve == other.curve || (curve && other.curve && *curve == *other.curve);
}

} // namespace montaz::core
