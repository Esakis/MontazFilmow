#pragma once

#include "core/Project.h"

namespace montaz::core {

inline constexpr std::size_t maxTransformKeyframes = 100'000;

// Granice edycji w całych µs. Zaokrąglenie długości w górę jest niezależne
// od części ułamkowej początku, również po przesunięciu lub wklejeniu klipu.
[[nodiscard]] TimeUs transformDurationUs(const Clip& clip, PreciseTimeUs end) noexcept;
[[nodiscard]] VideoTransform evaluateTransform(const Clip& clip, TimeUs offsetUs) noexcept;

// Upraszcza pozycję z błędem do jednego piksela przy stałej skali i obrocie.
[[nodiscard]] std::vector<TransformKeyframe> reduceTranslationKeys(
    std::vector<TransformKeyframe> keys, const Profile& profile);

// Zachowany zakres używa starego czasu animacji z nowym zerem. Próbki na
// ciętych brzegach podtrzymują dotychczasową interpolację, także przy podziale.
void trimTransformAnimation(Clip& clip, const Clip& original, TimeUs offsetUs, TimeUs durationUs);
void retimeTransformAnimation(Clip& clip, TimeUs oldDurationUs, TimeUs newDurationUs);

} // namespace montaz::core
