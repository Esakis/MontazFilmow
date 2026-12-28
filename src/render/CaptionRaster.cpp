#include "render/CaptionRaster.h"

#include <QColor>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace montaz::render {

bool captionHasInk(const core::Cue& cue)
{
    return !QString::fromStdString(cue.text).trimmed().isEmpty()
        && ((cue.style.color >> 24) != 0
            || (cue.style.outlineRelative > 0 && (cue.style.outlineColor >> 24) != 0));
}

namespace {

QString fontFamily(const core::CaptionStyle& style)
{
    const auto requested = QString::fromStdString(style.fontFamily).trimmed();
    if (!requested.isEmpty() && QFontDatabase::hasFamily(requested)) {
        return requested;
    }
    const auto fallback = QStringLiteral("Segoe UI");
    return QFontDatabase::hasFamily(fallback) ? fallback
        : QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
}

QPainterPath textPath(QString text, const QFont& font, qreal width)
{
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
    const QFontMetricsF metrics(font);
    QTextOption options;
    options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    QPainterPath path;
    path.setFillRule(Qt::WindingFill);
    qreal baseline = metrics.ascent();
    for (const auto& paragraph : text.split(u'\n')) {
        if (paragraph.isEmpty()) {
            baseline += metrics.lineSpacing();
            continue;
        }
        QTextLayout layout(paragraph, font);
        layout.setTextOption(options);
        layout.beginLayout();
        for (auto line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(width);
            QPainterPath glyphs;
            glyphs.addText(0, baseline, font, paragraph.mid(line.textStart(), line.textLength()));
            if (!glyphs.isEmpty()) {
                path.addPath(glyphs.translated(-glyphs.boundingRect().center().x(), 0));
            }
            baseline += std::max(metrics.lineSpacing(), line.height());
        }
        layout.endLayout();
    }
    return path;
}

struct Caption {
    QPainterPath glyphs;
    QRectF bounds;
    QColor color;
    QColor outlineColor;
    qreal outline;
};

// Odejmij zajęte przedziały pionowe tylko dla napisów przecinających się w poziomie.
std::optional<qreal> placeVertically(QRectF box, const QRectF& canvas,
                                    const std::vector<Caption>& placed, qreal gap)
{
    std::vector<std::pair<qreal, qreal>> blocked;
    for (const auto& other : placed) {
        if (box.left() < other.bounds.right() + gap && other.bounds.left() < box.right() + gap) {
            blocked.emplace_back(other.bounds.top() - gap, other.bounds.bottom() + gap);
        }
    }
    std::ranges::sort(blocked);
    const qreal desired = box.top();
    std::optional<qreal> best;
    const auto consider = [&](qreal start, qreal end) {
        if (start + box.height() <= end) {
            const auto y = std::clamp(desired, start, end - box.height());
            if (!best || std::abs(y - desired) < std::abs(*best - desired)) {
                best = y;
            }
        }
    };
    auto start = canvas.top();
    for (const auto& [top, bottom] : blocked) {
        consider(start, std::min(top, canvas.bottom()));
        start = std::max(start, bottom);
    }
    consider(start, canvas.bottom());
    return best;
}

} // namespace

QImage rasterizeCaptions(QSize size, std::span<const core::Cue> captions)
{
    if (size.isEmpty() || std::ranges::none_of(captions, captionHasInk)) {
        return {};
    }
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        throw std::runtime_error(
            "Wtopienie napisów wymaga aplikacji Qt z obsługą grafiki. Wybierz osobny SRT lub pomiń napisy.");
    }

    const qreal margin = std::min(size.width(), size.height()) * 0.02;
    const QRectF canvas = QRectF(QPointF(), QSizeF(size)).adjusted(margin, margin, -margin, -margin);
    std::vector<Caption> placed;
    placed.reserve(captions.size());
    // Ostatni aktywny napis ma pierwszeństwo przy wspólnej pozycji.
    for (qreal scale = 1.0; ; scale *= 0.75) {
        placed.clear();
        const bool finalPass = scale <= 0.06;
        bool fits = true;
        for (auto it = captions.rbegin(); it != captions.rend(); ++it) {
            if (!captionHasInk(*it)) {
                continue;
            }
            const auto& style = it->style;
            QFont font(fontFamily(style));
            font.setPixelSize(std::max(1, qRound(size.height() * style.sizeRelative * scale)));
            const QColor outlineColor = QColor::fromRgba(style.outlineColor);
            const qreal outline = outlineColor.alpha() > 0 ? size.height() * style.outlineRelative * scale : 0;
            auto glyphs = textPath(QString::fromStdString(it->text), font, std::max(1.0, canvas.width() - 2 * outline));
            if (glyphs.isEmpty()) {
                continue;
            }
            const auto bounds = glyphs.boundingRect().adjusted(-outline, -outline, outline, outline);
            if (bounds.width() <= canvas.width()) {
                const auto x = std::clamp(size.width() * style.positionX - bounds.width() / 2,
                                          canvas.left(), canvas.right() - bounds.width());
                const QRectF desired(x, size.height() * style.positionY - bounds.height(),
                                     bounds.width(), bounds.height());
                if (const auto y = placeVertically(desired, canvas, placed, margin * scale)) {
                    glyphs.translate(x - bounds.left(), *y - bounds.top());
                    placed.push_back({std::move(glyphs), QRectF(QPointF(x, *y), bounds.size()),
                                      QColor::fromRgba(style.color), outlineColor, outline});
                    continue;
                }
            }
            fits = false;
            if (!finalPass) {
                break;
            }
        }
        if (fits || finalPass) {
            break;
        }
    }

    if (placed.empty()) {
        return {};
    }
    QImage layer(size, QImage::Format_ARGB32_Premultiplied);
    if (layer.isNull()) {
        throw std::runtime_error("Brakuje pamięci na warstwę napisów. Wybierz mniejszy rozmiar filmu.");
    }
    layer.fill(Qt::transparent);
    QPainter painter(&layer);
    painter.setRenderHint(QPainter::Antialiasing);
    for (const auto& caption : placed) {
        if (caption.outline > 0) {
            QPainterPathStroker stroker;
            stroker.setWidth(2 * caption.outline);
            stroker.setJoinStyle(Qt::RoundJoin);
            painter.fillPath(stroker.createStroke(caption.glyphs).subtracted(caption.glyphs), caption.outlineColor);
        }
        painter.fillPath(caption.glyphs, caption.color);
    }
    painter.end();
    return layer;
}

} // namespace montaz::render
