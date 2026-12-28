#pragma once

#include "core/Stabilization.h"

#include <functional>
#include <stop_token>

namespace montaz::media {

// Uchwyt pozostaje aktywny do decyzji kontrolera o przyjęciu wyniku.
struct StabilizationResult {
    std::shared_ptr<const core::StabilizationCurve> curve;
    std::shared_ptr<void> sourceLease;
};

[[nodiscard]] StabilizationResult analyzeStabilization(const core::Clip& clip,
    const core::Source& source, double strength, std::stop_token stop,
    const std::function<void(int)>& progress);

} // namespace montaz::media
