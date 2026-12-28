#include "render/ColorOps.h"

#include <algorithm>
#include <cmath>

namespace montaz::render {
namespace {

double srgbToLinear(double channel) noexcept
{
    channel = std::clamp(channel, 0.0, 1.0);
    return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
}

double linearToSrgb(double channel) noexcept
{
    channel = std::clamp(channel, 0.0, 1.0);
    return channel <= 0.0031308 ? 12.92 * channel : 1.055 * std::pow(channel, 1.0 / 2.4) - 0.055;
}

double luminance(Rgb color) noexcept
{
    return grayscaleWeights.red * color.red + grayscaleWeights.green * color.green
        + grayscaleWeights.blue * color.blue;
}

Rgb applyLut(Rgb color, const core::Lut3D& lut, double intensity) noexcept
{
    const core::Lut3D::Rgb input{color.red, color.green, color.blue};
    const int size = lut.size();
    const auto& samples = lut.samples();
    std::array<int, 3> lower{};
    std::array<double, 3> weight{};
    for (int channel = 0; channel < 3; ++channel) {
        const double min = lut.domainMin()[channel];
        const double max = lut.domainMax()[channel];
        const double value = std::clamp(input[channel], min, max);
        const double range = max - min;
        const double fraction = std::isfinite(range) ? (value - min) / range
            : (value * 0.5 - min * 0.5) / (max * 0.5 - min * 0.5);
        const double position = std::clamp(fraction, 0.0, 1.0) * (size - 1);
        lower[channel] = std::min(static_cast<int>(position), size - 2);
        weight[channel] = position - lower[channel];
    }

    // W .cube indeks czerwieni rośnie najszybciej, potem zieleni i błękitu.
    const int plane = size * size;
    const int base = lower[0] + size * lower[1] + plane * lower[2];
    const auto sample = [&](int row, int channel) {
        return std::lerp(samples[row][channel], samples[row + 1][channel], weight[0]);
    };
    const auto blend = [&](int channel) {
        const auto first = std::lerp(sample(base, channel), sample(base + size, channel), weight[1]);
        const auto second = std::lerp(sample(base + plane, channel), sample(base + plane + size, channel), weight[1]);
        return std::clamp(std::lerp(input[channel], std::lerp(first, second, weight[2]), intensity), 0.0, 1.0);
    };
    return {blend(0), blend(1), blend(2)};
}

} // namespace

Rgb linearColorGains(const core::VideoEffects& effects) noexcept
{
    // Ekspozycja mnoży liniowe RGB przez 2^EV. Temperatura T dodaje
    // T/2 stopnia do czerwieni i odejmuje T/2 od błękitu. T > 0 ociepla obraz.
    const double exposure = std::exp2(effects.exposureEv);
    const double warmth = std::exp2(0.5 * effects.temperature);
    return {exposure * warmth, exposure, exposure / warmth};
}

ColorFilter::ColorFilter(const core::VideoEffects& effects) noexcept : effects_(effects)
{
    if (effects_.isValid() && effects_.hasActiveEffects()) {
        legacy_ = effects_.hasLegacyAdjustments();
        correction_ = effects_.hasColorCorrection();
        lut_ = effects_.hasActiveLut();
        if (correction_) {
            gains_ = linearColorGains(effects_);
        }
    }
}

Rgb ColorFilter::apply(Rgb color) const noexcept
{
    if (correction_) {
        // Robocze wartości RGB SDR traktujemy jako kodowane w sRGB.
        // Kolejność jak w shaders/color.hlsl: dekodowanie sRGB, ekspozycja
        // i temperatura, nasycenie w liniowym RGB, ograniczenie do SDR i sRGB.
        // Y to luminancja RGB po ekspozycji i temperaturze. C' = Y + S * (C − Y).
        const Rgb linear{srgbToLinear(color.red) * gains_.red,
                         srgbToLinear(color.green) * gains_.green,
                         srgbToLinear(color.blue) * gains_.blue};
        const double y = luminance(linear);
        const auto adjust = [&](double channel) {
            return linearToSrgb(y + effects_.saturation * (channel - y));
        };
        color = {adjust(linear.red), adjust(linear.green), adjust(linear.blue)};
    }
    if (legacy_) {
        // Dotychczasowe filtry działają po korekcji, w kodowanym RGB, przed kompozycją.
        const double gray = luminance(color);
        const double intensity = effects_.effectiveGrayscaleIntensity();
        const auto adjust = [&](double channel) {
            const double mixed = std::lerp(channel, gray, intensity);
            return std::clamp((mixed - 0.5) * effects_.contrast + 0.5 + effects_.brightness, 0.0, 1.0);
        };
        color = {adjust(color.red), adjust(color.green), adjust(color.blue)};
    }
    return lut_ ? applyLut(color, *effects_.lut.data, effects_.lut.intensity) : color;
}

Rgb applyColorEffects(Rgb color, const core::VideoEffects& effects) noexcept
{
    return ColorFilter(effects).apply(color);
}

} // namespace montaz::render
