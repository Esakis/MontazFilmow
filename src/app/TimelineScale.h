#pragma once

#include "core/Time.h"

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QtQmlIntegration/qqmlintegration.h>

#include <optional>
#include <span>

namespace montaz::app {

class TimelineScale : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    using QObject::QObject;

    static constexpr qreal defaultPixelsPerSecond = 52;
    static constexpr qreal minimumPixelsPerSecond = 1;
    static constexpr qreal maximumPixelsPerSecond = 4096;
    static constexpr qreal snapDistancePixels = 8;

    Q_INVOKABLE qreal timeAt(qreal viewStartUs, qreal x, qreal pixelsPerSecond) const;
    Q_INVOKABLE qreal positionAt(qreal timeUs, qreal viewStartUs, qreal pixelsPerSecond) const;
    Q_INVOKABLE qreal zoomScale(qreal pixelsPerSecond, qreal steps) const;
    // Po obliczeniu kotwicy widok ogranicza się do początku i końca obszaru przewijania.
    Q_INVOKABLE qreal zoomStartUs(qreal viewStartUs, qreal anchorX, qreal oldScale,
                                 qreal newScale, qreal maxStartUs) const;
    // Mapy znaczników zawierają timeUs i label. Czasy są wielokrotnościami kroku.
    Q_INVOKABLE QVariantList ticks(qreal viewStartUs, qreal width, qreal pixelsPerSecond) const;

    enum class SnapKind { Cursor, ClipStart, ClipEnd };
    struct SnapTarget {
        core::PreciseTimeUs time;
        SnapKind kind;
        QString clipId;
        bool operator==(const SnapTarget&) const = default;
    };
    struct SnapMatch {
        SnapTarget target;
        bool movingEnd;
        qreal distanceUs;
    };

    [[nodiscard]] static qreal snapDistanceUs(qreal pixelsPerSecond);
    [[nodiscard]] static qreal snapRadiusWithRoundoff(qreal timeUs, qreal radiusUs);
    // Lesser distance wins. Ties prefer the cursor, then the moving start, then earlier time.
    [[nodiscard]] static std::optional<SnapMatch> nearestSnap(
        qreal startUs, std::optional<qreal> endUs, qreal pixelsPerSecond,
        std::span<const SnapTarget> targets, core::PreciseTimeUs earliestEnd = {});
};

} // namespace montaz::app
