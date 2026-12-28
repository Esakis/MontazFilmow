#pragma once

#include "core/Project.h"

namespace montaz::render {

struct Rgb {
    double red;
    double green;
    double blue;
};

inline constexpr Rgb grayscaleWeights{0.2126, 0.7152, 0.0722};

// Współczynniki liniowe wyliczane raz dla zestawu aktywnych, poprawnych filtrów.
[[nodiscard]] Rgb linearColorGains(const core::VideoEffects& effects) noexcept;

class ColorFilter {
public:
    ColorFilter() = default;
    explicit ColorFilter(const core::VideoEffects& effects) noexcept;

    // Wejście i wynik to niepremultiplikowane RGB kodowane w zakresie [0, 1].
    [[nodiscard]] Rgb apply(Rgb color) const noexcept;

private:
    core::VideoEffects effects_;
    Rgb gains_{1.0, 1.0, 1.0};
    bool correction_ = false;
    bool legacy_ = false;
    bool lut_ = false;
};

[[nodiscard]] Rgb applyColorEffects(Rgb color, const core::VideoEffects& effects) noexcept;

} // namespace montaz::render
