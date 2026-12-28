#pragma once

#include "core/Project.h"
#include "core/Time.h"

#include <chrono>
#include <cstdint>

namespace montaz::preview {

struct PlaybackPosition {
    std::int64_t frameIndex;
    core::TimeUs frameTimeUs;
    bool atEnd;
};

class PlaybackClock {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    // Wymaga niepustej osi. Czas startu ograniczamy do zakresu projektu.
    PlaybackClock(core::Rate fps, core::TimeUs durationUs, core::TimeUs startUs, TimePoint now);
    PlaybackClock(core::Rate fps, core::PreciseTimeUs end, core::TimeUs startUs, TimePoint now);

    [[nodiscard]] PlaybackPosition positionAt(TimePoint now) const;
    // Pozycja z zewnętrznego zegara, w bezwzględnym czasie projektu.
    [[nodiscard]] PlaybackPosition positionAtTime(core::TimeUs timeUs) const;
    [[nodiscard]] core::TimeUs startTimeUs() const noexcept { return startUs_; }
    [[nodiscard]] std::int64_t lastFrameIndex() const noexcept { return lastFrameIndex_; }

    // Odwraca zaokrąglone w dół początki z T06. Przykład: 33333 µs przy 30 fps → 1.
    // Wymaga 0 <= timeUs < INT64_MAX.
    [[nodiscard]] static std::int64_t frameIndexAt(core::TimeUs timeUs, core::Rate fps);

private:
    core::Rate fps_;
    core::TimeUs durationUs_;
    core::TimeUs startUs_;
    TimePoint startedAt_;
    std::int64_t lastFrameIndex_ = 0;
};

} // namespace montaz::preview
