#include "core/TransformAnimation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace montaz::core {

TransformKeyframes::TransformKeyframes(std::vector<TransformKeyframe> points)
{
    if (!points.empty()) {
        points_ = std::make_shared<const std::vector<TransformKeyframe>>(std::move(points));
    }
}

std::span<const TransformKeyframe> TransformKeyframes::points() const noexcept
{
    return points_ ? std::span<const TransformKeyframe>{*points_} : std::span<const TransformKeyframe>{};
}

bool TransformKeyframes::operator==(const TransformKeyframes& other) const noexcept
{
    return points_ == other.points_ || std::ranges::equal(points(), other.points());
}

TimeUs transformDurationUs(const Clip& clip, PreciseTimeUs end) noexcept
{
    const auto whole = end.wholeUs - clip.startUs;
    const bool roundUp = PreciseTimeUs{0, clip.startFraction} < PreciseTimeUs{0, end.fraction};
    return whole + (roundUp && whole < std::numeric_limits<TimeUs>::max());
}

VideoTransform evaluateTransform(const Clip& clip, TimeUs offsetUs) noexcept
{
    const auto points = clip.transformKeyframes.points();
    if (points.empty()) {
        return clip.videoTransform;
    }
    const auto next = std::ranges::lower_bound(points, offsetUs, {}, &TransformKeyframe::offsetUs);
    if (next == points.end()) {
        return points.back().transform;
    }
    if (next == points.begin() || next->offsetUs == offsetUs) {
        return next->transform;
    }
    const auto& left = *(next - 1);
    const double progress = static_cast<double>(offsetUs - left.offsetUs) / (next->offsetUs - left.offsetUs);
    return {std::lerp(left.transform.x, next->transform.x, progress),
            std::lerp(left.transform.y, next->transform.y, progress),
            std::lerp(left.transform.scale, next->transform.scale, progress),
            std::lerp(left.transform.rotation, next->transform.rotation, progress)};
}

std::vector<TransformKeyframe> reduceTranslationKeys(std::vector<TransformKeyframe> keys,
                                                    const Profile& profile)
{
    if (keys.size() < 3) {
        return keys;
    }
    // R09 interpoluje liniowo w czasie. Oba parametry poza pozycją są stałe.
    // Każda pominięta próbka może odbiegać od tej interpolacji o najwyżej jeden piksel profilu.
    std::vector<bool> keep(keys.size(), false);
    keep.front() = keep.back() = true;
    std::vector<std::pair<std::size_t, std::size_t>> pending{{0, keys.size() - 1}};
    std::size_t remainingChecks = 750'000;
    while (!pending.empty()) {
        const auto [first, last] = pending.back();
        pending.pop_back();
        if (last - first - 1 > remainingChecks) {
            std::fill(keep.begin() + first + 1, keep.begin() + last, true);
            continue;
        }
        remainingChecks -= last - first - 1;
        const auto& left = keys[first];
        const auto& right = keys[last];
        double largestErrorSquared = 1;
        std::size_t split = first;
        for (auto i = first + 1; i < last; ++i) {
            const auto& key = keys[i];
            const double fraction = double(key.offsetUs - left.offsetUs) / (right.offsetUs - left.offsetUs);
            const double dx = (key.transform.x - std::lerp(left.transform.x, right.transform.x, fraction))
                * profile.width;
            const double dy = (key.transform.y - std::lerp(left.transform.y, right.transform.y, fraction))
                * profile.height;
            const double errorSquared = dx * dx + dy * dy;
            if (errorSquared > largestErrorSquared) {
                largestErrorSquared = errorSquared;
                split = i;
            }
        }
        if (split != first) {
            keep[split] = true;
            pending.emplace_back(first, split);
            pending.emplace_back(split, last);
        }
    }
    std::vector<TransformKeyframe> reduced;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (keep[i]) {
            reduced.push_back(keys[i]);
        }
    }
    if (reduced.size() == 2 && reduced.front().transform == reduced.back().transform) {
        reduced.pop_back();
    }
    return reduced;
}

void trimTransformAnimation(Clip& clip, const Clip& original, TimeUs offsetUs, TimeUs durationUs)
{
    const auto points = original.transformKeyframes.points();
    if (points.empty() || (offsetUs == 0 && durationUs >= points.back().offsetUs)) {
        clip.transformKeyframes = original.transformKeyframes;
        return;
    }
    const auto limit = std::numeric_limits<TimeUs>::max() - std::max(TimeUs{0}, offsetUs);
    const auto end = offsetUs + std::min(durationUs, limit);
    const auto first = std::ranges::lower_bound(points, offsetUs, {}, &TransformKeyframe::offsetUs);
    const auto last = std::ranges::upper_bound(points, end, {}, &TransformKeyframe::offsetUs);
    std::vector<TransformKeyframe> kept;
    kept.reserve(last - first + 2);
    const auto startValue = evaluateTransform(original, offsetUs);
    if (first == last || first->transform != startValue) {
        kept.push_back({0, startValue});
    }
    for (auto point = first; point != last; ++point) {
        kept.push_back({point->offsetUs - offsetUs, point->transform});
    }
    const auto endValue = evaluateTransform(original, end);
    if (kept.back().transform != endValue) {
        kept.push_back({end - offsetUs, endValue});
    }
    clip.transformKeyframes = TransformKeyframes(std::move(kept));
}

void retimeTransformAnimation(Clip& clip, TimeUs oldDurationUs, TimeUs newDurationUs)
{
    if (clip.transformKeyframes.empty() || oldDurationUs == newDurationUs) {
        return;
    }
    const Rate ratio(newDurationUs, oldDurationUs);
    std::vector<TransformKeyframe> points;
    points.reserve(clip.transformKeyframes.points().size());
    for (auto point : clip.transformKeyframes.points()) {
        point.offsetUs = sourceOffsetUs(point.offsetUs, ratio);
        if (!points.empty() && points.back().offsetUs == point.offsetUs) {
            points.back() = point;
        } else {
            points.push_back(point);
        }
    }
    clip.transformKeyframes = TransformKeyframes(std::move(points));
}

} // namespace montaz::core
