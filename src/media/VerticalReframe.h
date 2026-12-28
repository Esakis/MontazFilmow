#pragma once

#include "core/Project.h"

#include <QString>

#include <functional>
#include <stop_token>

namespace montaz::media {

struct VerticalPreviewFrame {
    core::TimeUs timeUs;
    QString image;
    double x;
    double y;
};

struct VerticalResult {
    core::TransformKeyframes keys;
    std::vector<VerticalPreviewFrame> preview;
    std::optional<core::SourceFileStamp> stamp;
};

// Profil zawiera docelowe rozmiary oraz oryginalny klatkaż projektu.
[[nodiscard]] VerticalResult analyzeVerticalReframe(const core::Clip& clip, const core::Source& source,
    const core::Profile& profile, bool automatic, std::stop_token stop, const std::function<void(int)>& progress);

} // namespace montaz::media
