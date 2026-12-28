#pragma once

#include "core/Project.h"

namespace montaz::core {

inline constexpr std::size_t maxStabilizationFrames = 100'000;
inline constexpr double maxStabilizationZoom = 1.18;

struct StabilizationSample {
    TimeUs timeUs = 0;
    // Przesunięcie w ułamkach rozmiaru nieobróconego źródła, przed powiększeniem.
    double x = 0;
    double y = 0;
    double zoom = 1;
    bool operator==(const StabilizationSample&) const = default;
};

struct StabilizationCurve {
    SourceFileStamp stamp;
    int streamIndex = -1;
    PreciseTimeUs sourceIn;
    PreciseTimeUs sourceOut;
    double strength = 1;
    // Indeksy następują kolejno, również przy identycznym PTS kilku klatek.
    std::uint64_t firstIndex = 0;
    std::vector<StabilizationSample> samples;

    [[nodiscard]] bool isValid() const noexcept;
    [[nodiscard]] const StabilizationSample* at(std::uint64_t index, TimeUs timeUs) const noexcept;
    bool operator==(const StabilizationCurve&) const = default;
};

} // namespace montaz::core
