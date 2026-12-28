#pragma once

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QWheelEvent>
#include <cmath>

namespace testui {
inline QQuickItem *scrollViewport(QQuickItem *item) {
  auto *parent = item ? item->parentItem() : nullptr;
  while (parent && !parent->property("moving").isValid())
    parent = parent->parentItem();
  return parent;
}

inline bool scrollIntoView(QQuickWindow *window, QQuickItem *item) {
  auto *view = scrollViewport(item);
  if (!window || !item || !view)
    return false;
  for (int step = 0; step < 12; ++step) {
    QElapsedTimer timer;
    timer.start();
    double previous = view->property("contentY").toDouble();
    int stable = 0;
    while (stable < 3 && timer.elapsed() < 5000) {
      QTest::qWait(50);
      const double current = view->property("contentY").toDouble();
      stable = !view->property("moving").toBool() && std::abs(current - previous) < .1
                   ? stable + 1 : 0;
      previous = current;
    }
    if (stable < 3)
      return false;
    const QRectF viewport(view->mapToScene(QPointF()), QSizeF(view->width(), view->height()));
    const QRectF bounds(item->mapToScene(QPointF()), QSizeF(item->width(), item->height()));
    if (viewport.contains(bounds))
      return true;
    const QPointF point(viewport.left() + 4., viewport.center().y());
    QTest::mouseMove(window, point.toPoint());
    const int delta = bounds.bottom() > viewport.bottom() ? -120 : 120;
    QWheelEvent wheel(point, window->mapToGlobal(point.toPoint()), QPoint(), QPoint(0, delta),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    static QElapsedTimer eventClock = [] { QElapsedTimer clock; clock.start(); return clock; }();
    wheel.setTimestamp(static_cast<ulong>(eventClock.elapsed() + 1));
    QCoreApplication::sendEvent(window, &wheel);
    QTest::qWait(50);
  }
  return false;
}
} // namespace testui
