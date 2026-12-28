#include "preview/FrameStepper.h"

#include <cstddef>
#include <limits>

namespace montaz::preview {
namespace {

constexpr std::size_t maxPendingSteps = 4096;

} // namespace

void FrameStepper::reset(std::int64_t anchor)
{
    steps_.clear();
    position_ = anchor;
    activeTarget_.reset();
    lastIndex_.reset();
}

std::int64_t FrameStepper::targetFrom(std::int64_t anchor, int direction) const
{
    const auto last = lastIndex_.value_or(std::numeric_limits<std::int64_t>::max());
    if (last < 0) {
        return -1;
    }
    if (anchor < 0) {
        return 0;
    }
    if (direction < 0) {
        return anchor > 0 ? anchor - 1 : 0;
    }
    return anchor < last ? anchor + 1 : last;
}

void FrameStepper::rebaseTargets()
{
    auto anchor = activeTarget_.value_or(position_);
    for (auto& step : steps_) {
        step.target = targetFrom(anchor, step.direction);
        anchor = step.target;
    }
}

bool FrameStepper::enqueue(int direction)
{
    return enqueueAt(direction, std::chrono::steady_clock::now());
}

bool FrameStepper::enqueueAt(int direction, TimePoint requestedAt)
{
    if ((direction != -1 && direction != 1) || steps_.size() >= maxPendingSteps) {
        return false;
    }
    const auto anchor = steps_.empty() ? activeTarget_.value_or(position_) : steps_.back().target;
    steps_.push_back({targetFrom(anchor, direction), direction, requestedAt});
    return true;
}

std::optional<std::int64_t> FrameStepper::nextTarget(std::optional<std::int64_t> lastIndex)
{
    if (lastIndex != lastIndex_) {
        lastIndex_ = lastIndex;
        rebaseTargets();
    }
    while (!activeTarget_ && !steps_.empty()) {
        const auto step = steps_.front();
        steps_.pop_front();
        if (step.target == position_) {
            continue;
        }
        activeTarget_ = step.target;
        activeDirection_ = step.direction;
        activeRequestedAt_ = step.requestedAt;
        return activeTarget_;
    }
    return std::nullopt;
}

void FrameStepper::confirm(std::int64_t index)
{
    const bool corrected = activeTarget_ != index;
    position_ = index;
    activeTarget_.reset();
    if (corrected) {
        rebaseTargets();
    }
}

} // namespace montaz::preview
