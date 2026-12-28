#include "TimelineScale.h"

#include <QLocale>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <tuple>

namespace montaz::app {
namespace {

constexpr qreal usPerSecond = 1'000'000;
constexpr qreal tickSpacing = 96;

QString tickLabel(qint64 timeUs, qint64 stepUs)
{
    const auto seconds = timeUs / 1'000'000;
    const int decimals = stepUs % 1'000'000 == 0 ? 0
        : stepUs % 100'000 == 0 ? 1 : stepUs % 10'000 == 0 ? 2 : 3;
    if (seconds < 60) {
        const QLocale polish(QLocale::Polish, QLocale::Poland);
        return TimelineScale::tr("%1 s").arg(polish.toString(timeUs / usPerSecond, 'f', decimals));
    }

    QString label = QStringLiteral("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'));
    if (decimals > 0) {
        const auto milliseconds = QStringLiteral("%1").arg(timeUs / 1000 % 1000, 3, 10, QLatin1Char('0'));
        label += QLatin1Char(',');
        label += milliseconds.left(decimals);
    }
    return label;
}

} // namespace

qreal TimelineScale::timeAt(qreal viewStartUs, qreal x, qreal pixelsPerSecond) const
{
    return viewStartUs + x * usPerSecond / pixelsPerSecond;
}

qreal TimelineScale::positionAt(qreal timeUs, qreal viewStartUs, qreal pixelsPerSecond) const
{
    return (timeUs - viewStartUs) * pixelsPerSecond / usPerSecond;
}

qreal TimelineScale::zoomScale(qreal pixelsPerSecond, qreal steps) const
{
    if (!std::isfinite(pixelsPerSecond) || pixelsPerSecond <= 0 || !std::isfinite(steps)) {
        return defaultPixelsPerSecond;
    }
    return std::clamp(pixelsPerSecond * std::pow(1.25, steps),
                      minimumPixelsPerSecond, maximumPixelsPerSecond);
}

qreal TimelineScale::zoomStartUs(qreal viewStartUs, qreal anchorX, qreal oldScale,
                                 qreal newScale, qreal maxStartUs) const
{
    return std::clamp(viewStartUs + anchorX * usPerSecond * (1 / oldScale - 1 / newScale),
                      qreal{0}, std::max(qreal{0}, maxStartUs));
}

QVariantList TimelineScale::ticks(qreal viewStartUs, qreal width, qreal pixelsPerSecond) const
{
    if (!std::isfinite(viewStartUs) || viewStartUs < 0 || viewStartUs >= 0x1p63
        || !std::isfinite(width) || width <= 0
        || pixelsPerSecond < minimumPixelsPerSecond || !std::isfinite(pixelsPerSecond)) {
        return {};
    }
    constexpr qint64 steps[] = {25'000, 50'000, 100'000, 200'000, 500'000,
        1'000'000, 2'000'000, 5'000'000, 10'000'000, 15'000'000, 30'000'000,
        60'000'000, 120'000'000};
    const auto step = *std::lower_bound(std::begin(steps), std::end(steps),
                                       tickSpacing * usPerSecond / pixelsPerSecond);
    const auto first = static_cast<qint64>(std::ceil(viewStartUs / step));
    const auto endUs = timeAt(viewStartUs, width, pixelsPerSecond);
    QVariantList result;
    for (auto index = first; index <= std::numeric_limits<qint64>::max() / step; ++index) {
        const auto time = index * step;
        if (time > endUs) {
            break;
        }
        result.append(QVariantMap{{QStringLiteral("timeUs"), time},
                                  {QStringLiteral("label"), tickLabel(time, step)}});
    }
    return result;
}

qreal TimelineScale::snapDistanceUs(qreal pixelsPerSecond)
{
    return std::isfinite(pixelsPerSecond) && pixelsPerSecond > 0
        ? snapDistancePixels * usPerSecond / pixelsPerSecond : 0;
}

qreal TimelineScale::snapRadiusWithRoundoff(qreal timeUs, qreal radiusUs)
{
    // The moving time can already contain rounding from conversion and addition.
    constexpr qreal maxRoundoffPixels = 0.0005;
    const auto roundoff = 4 * std::numeric_limits<qreal>::epsilon()
        * std::max(std::abs(timeUs), radiusUs);
    return radiusUs + std::min(roundoff, radiusUs * (maxRoundoffPixels / snapDistancePixels));
}

std::optional<TimelineScale::SnapMatch> TimelineScale::nearestSnap(
    qreal startUs, std::optional<qreal> endUs, qreal pixelsPerSecond,
    std::span<const SnapTarget> targets, core::PreciseTimeUs earliestEnd)
{
    const auto tolerance = snapDistanceUs(pixelsPerSecond);
    if (tolerance <= 0) {
        return {};
    }
    const auto order = [](const SnapMatch& match) {
        return std::tuple(match.distanceUs, match.target.kind != SnapKind::Cursor, match.movingEnd,
                          match.target.time, match.target.kind, match.target.clipId);
    };
    std::optional<SnapMatch> best;
    const auto consider = [&](const SnapTarget& target, qreal timeUs, bool movingEnd) {
        const auto relative = (static_cast<qreal>(target.time.wholeUs) - timeUs)
            + static_cast<qreal>(target.time.fraction.numerator()) / target.time.fraction.denominator();
        const auto distance = std::abs(relative);
        if (distance <= snapRadiusWithRoundoff(timeUs, tolerance)) {
            const SnapMatch match{target, movingEnd, distance};
            if (!best || order(match) < order(*best)) {
                best = match;
            }
        }
    };
    for (const auto& target : targets) {
        consider(target, startUs, false);
        if (endUs && !(target.time < earliestEnd)) {
            consider(target, *endUs, true);
        }
    }
    return best;
}

} // namespace montaz::app
