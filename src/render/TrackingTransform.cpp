#include "render/TrackingTransform.h"

#include "core/TransformAnimation.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <stdexcept>
#include <utility>

namespace montaz::render {
namespace {

struct Offset {
    double x;
    double y;
};

struct Rotation {
    double cosine;
    double sine;

    [[nodiscard]] Offset rotate(Offset p) const
    {
        return {cosine * p.x - sine * p.y, sine * p.x + cosine * p.y};
    }

    [[nodiscard]] Offset inverse(Offset p) const
    {
        return {cosine * p.x + sine * p.y, -sine * p.x + cosine * p.y};
    }
};

Rotation rotationOf(double degrees)
{
    const auto angle = std::remainder(degrees, 360.0) * std::numbers::pi / 180.0;
    return {std::cos(angle), std::sin(angle)};
}

Offset objectOffset(const media::TrackingPoint& point, const FrameGeometry& image)
{
    // Współrzędne punktu już zawierają obrót metadanych.
    return {(point.x - 0.5) * image.width, (point.y - 0.5) * image.height};
}

Offset canvasOffset(const FrameGeometry& image, const core::Profile& profile,
                    const media::TrackingPoint& point, core::VideoTransform transform)
{
    auto offset = objectOffset(point, image);
    if (transform.isIdentity()) {
        return {image.x + (image.width - profile.width) / 2.0 + offset.x,
                image.y + (image.height - profile.height) / 2.0 + offset.y};
    }
    offset = rotationOf(transform.rotation).rotate({offset.x * transform.scale, offset.y * transform.scale});
    return {offset.x + transform.x * profile.width, offset.y + transform.y * profile.height};
}

double zoomFor(std::span<const media::TrackingPoint> points, const FrameGeometry& geometry,
               const core::Profile& profile, Rotation rotation, Offset anchor, double minimum)
{
    const double halfW = (profile.fit == core::Fit::Cover ? profile.width : geometry.width) / 2.0;
    const double halfH = (profile.fit == core::Fit::Cover ? profile.height : geometry.height) / 2.0;
    // Po obrocie odwrotnym rogi płótna muszą mieścić się w prostokącie obrazu.
    // Dwa piksele zapasu uwzględniają redukcję kluczy i próbkowanie krawędzi.
    const double extentX = (std::abs(rotation.cosine) * profile.width
        + std::abs(rotation.sine) * profile.height) / 2 + 2;
    const double extentY = (std::abs(rotation.sine) * profile.width
        + std::abs(rotation.cosine) * profile.height) / 2 + 2;
    double scale = minimum;
    for (const auto& point : points) {
        const auto offset = objectOffset(point, geometry);
        if (std::abs(offset.x) >= halfW || std::abs(offset.y) >= halfH) {
            throw std::invalid_argument("Obiekt znajduje się poza kadrem w trybie wypełnienia.");
        }
        scale = std::max({scale, (extentX - anchor.x) / (halfW - offset.x),
            (extentX + anchor.x) / (halfW + offset.x), (extentY - anchor.y) / (halfH - offset.y),
            (extentY + anchor.y) / (halfH + offset.y)});
    }
    if (!(scale <= 8)) {
        throw std::invalid_argument("Utrzymanie obiektu bez pustych krawędzi wymaga powiększenia ponad 8×.");
    }
    return scale;
}

} // namespace

core::TransformKeyframes makeTrackingKeyframes(const media::TrackingResult& result, const core::Profile& profile,
                                               const core::Clip& source, const core::Clip& target, bool keepInPlace)
{
    if (!target.transformKeyframes.empty()) {
        throw std::invalid_argument("Cel ma już klatki kluczowe transformacji. Wybierz inny cel.");
    }
    if (result.points.empty()) {
        throw std::invalid_argument("Brak potwierdzonej ścieżki obiektu.");
    }
    const core::Rate fps(profile.fpsNum, profile.fpsDen);
    const auto first = core::frameIndexAtOrAfter({target.startUs, target.startFraction}, fps);
    const auto end = core::clipEndTime(target);
    const auto pastLast = core::frameIndexAtOrAfter(end, fps);
    if (pastLast <= first) {
        throw std::invalid_argument("Cel nie zawiera żadnej klatki w klatkażu projektu.");
    }
    const auto firstUs = core::frameStartUs(first, fps);
    const auto lastUs = core::frameStartUs(pastLast - 1, fps);
    const auto& geometry = result.geometry;
    auto transform = target.videoTransform;
    const auto rotation = rotationOf(transform.rotation);
    Offset anchor{};
    if (keepInPlace) {
        const auto fixed = canvasOffset(geometry, profile, result.points.front(), transform);
        if (std::abs(fixed.x) >= profile.width / 2.0 || std::abs(fixed.y) >= profile.height / 2.0) {
            throw std::invalid_argument("Początkowy środek obiektu znajduje się poza płótnem projektu.");
        }
        anchor = rotation.inverse(fixed);
        transform.scale = zoomFor(result.points, geometry, profile, rotation, anchor, transform.scale);
    }
    std::vector<core::TransformKeyframe> keys;
    keys.reserve(result.points.size());
    for (const auto& point : result.points) {
        if (point.timeUs < firstUs || point.timeUs > lastUs) {
            continue;
        }
        Offset translation;
        if (keepInPlace) {
            const auto offset = objectOffset(point, geometry);
            translation = rotation.rotate({anchor.x - transform.scale * offset.x,
                                           anchor.y - transform.scale * offset.y});
        } else {
            translation = canvasOffset(geometry, profile, point,
                core::evaluateTransform(source, point.timeUs - source.startUs));
        }
        transform.x = translation.x / profile.width;
        transform.y = translation.y / profile.height;
        const auto offsetUs = point.timeUs - target.startUs;
        if (!transform.isValid() || offsetUs < 0 || offsetUs > core::transformDurationUs(target, end)) {
            throw std::invalid_argument("Wynik wykracza poza zakres transformacji celu.");
        }
        keys.push_back({offsetUs, transform});
    }
    if (keys.empty()) {
        throw std::invalid_argument("Cel nie ma wspólnej klatki z potwierdzoną ścieżką obiektu.");
    }
    // R09 utrzymuje skrajne wartości poza zakresem kluczy, również po utracie obiektu.
    return core::TransformKeyframes(core::reduceTranslationKeys(std::move(keys), profile));
}

} // namespace montaz::render
