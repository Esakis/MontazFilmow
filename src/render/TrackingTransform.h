#pragma once

#include "media/ObjectTracking.h"

namespace montaz::render {

// Przypięcie zmienia pozycję środka warstwy. Dla V1 zachowuje położenie
// obiektu z pierwszej próbki i dobiera jedno powiększenie dla całego odcinka.
[[nodiscard]] core::TransformKeyframes makeTrackingKeyframes(const media::TrackingResult& result,
    const core::Profile& profile, const core::Clip& source, const core::Clip& target, bool keepInPlace);

} // namespace montaz::render
