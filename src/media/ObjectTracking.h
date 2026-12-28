#pragma once

#include "core/Project.h"
#include "render/Geometry.h"

#include <QString>

#include <functional>
#include <memory>
#include <stop_token>

namespace montaz::media {

struct TrackingRegion {
    double x;
    double y;
    double width;
    double height;
    [[nodiscard]] bool isValid() const noexcept;
};

struct TrackingPoint {
    core::TimeUs timeUs;
    double x;
    double y;
    double confidence;
};

struct TrackingPreviewFrame {
    core::TimeUs timeUs;
    QString image;
    std::optional<TrackingPoint> point;
};

struct TrackingInput {
    core::Clip clip;
    core::Source source;
    core::Profile profile;
};

struct TrackingReference {
    QString image;
    core::SourceFileStamp stamp;
    std::int64_t projectFrame;
    std::uint64_t sourceFrame;
    // Ochrona pliku do chwili przekazania wyniku do kontrolera.
    std::shared_ptr<void> sourceLease;
};

struct TrackingResult {
    std::vector<TrackingPoint> points;
    std::vector<TrackingPreviewFrame> preview;
    std::optional<core::TimeUs> lostAtUs;
    // Obwiednia pełnego obrazu po SAR i obrocie, w pikselach profilu projektu.
    render::FrameGeometry geometry{};
    std::shared_ptr<void> sourceLease;
};

[[nodiscard]] TrackingReference prepareTrackingReference(const TrackingInput& input, std::stop_token stop);
[[nodiscard]] TrackingResult analyzeObjectTracking(const TrackingInput& input, const TrackingReference& reference,
    TrackingRegion region, std::stop_token stop, const std::function<void(int)>& progress);

} // namespace montaz::media
