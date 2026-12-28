#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>

namespace montaz::preview {

// Indeksy od zera. Kolejne cele liczone są od końca kolejki.
// Bez znanej granicy końcowej potwierdzenie odczytu może skorygować cel do EOF.
class FrameStepper {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    void reset(std::int64_t anchor = -1);
    // Zwraca false przy nieprawidłowym kierunku lub pełnej kolejce, bez zmiany jej stanu.
    [[nodiscard]] bool enqueue(int direction);
    [[nodiscard]] bool enqueueAt(int direction, TimePoint requestedAt);
    [[nodiscard]] std::optional<std::int64_t> nextTarget(
        std::optional<std::int64_t> lastIndex);
    void confirm(std::int64_t index);
    [[nodiscard]] bool busy() const noexcept { return activeTarget_ || !steps_.empty(); }
    [[nodiscard]] bool inFlight() const noexcept { return activeTarget_.has_value(); }
    [[nodiscard]] int activeDirection() const noexcept { return activeDirection_; }
    [[nodiscard]] TimePoint activeRequestTime() const noexcept { return activeRequestedAt_; }

private:
    struct Step {
        std::int64_t target;
        int direction;
        TimePoint requestedAt;
    };
    [[nodiscard]] std::int64_t targetFrom(std::int64_t anchor, int direction) const;
    void rebaseTargets();

    std::deque<Step> steps_;
    std::int64_t position_ = -1;
    std::optional<std::int64_t> activeTarget_;
    std::optional<std::int64_t> lastIndex_;
    int activeDirection_ = 1;
    TimePoint activeRequestedAt_;
};

} // namespace montaz::preview
