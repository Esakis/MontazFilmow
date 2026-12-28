#pragma once

#include "core/Project.h"

#include <QString>

#include <functional>
#include <stop_token>

namespace montaz::media {

inline constexpr core::TimeUs maxSceneDurationUs = 30LL * 60 * 1'000'000;

struct SceneCut {
    core::PreciseTimeUs time;
    double score;
    QString beforeImage;
    QString afterImage;
};

struct SceneAnalysisResult {
    std::vector<SceneCut> cuts;
    std::optional<core::SourceFileStamp> sourceStamp;
};

[[nodiscard]] SceneAnalysisResult analyzeScenes(const core::Clip& clip, const core::Source& source,
    core::Rate fps, int sensitivity, int minimumMs, std::stop_token stop,
    const std::function<void(int)>& progress);

} // namespace montaz::media
