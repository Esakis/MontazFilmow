#pragma once

#include <chrono>
#include <cstdint>

namespace montaz::preview {

enum class PreviewQuality { Full, Half, Quarter, Auto };

[[nodiscard]] int qualityDivisor(PreviewQuality quality) noexcept;

class AutoPreviewQuality {
public:
    using Time = std::chrono::microseconds;

    [[nodiscard]] PreviewQuality level() const noexcept { return level_; }
    void reset() noexcept;
    void restartWindow() noexcept;
    // Cumulative counters within a continuous playback segment.
    // Lost includes skipped frames and frames presented after their deadline.
    bool observe(Time elapsed, std::uint64_t expected, std::uint64_t lost) noexcept;

private:
    PreviewQuality level_ = PreviewQuality::Full;
    Time windowStart_{};
    Time cleanStart_{};
    Time lastTime_{};
    std::uint64_t windowExpected_ = 0;
    std::uint64_t windowLost_ = 0;
    std::uint64_t lastExpected_ = 0;
    std::uint64_t lastLost_ = 0;
    bool started_ = false;
};

} // namespace montaz::preview
