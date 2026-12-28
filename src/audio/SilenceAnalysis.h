#pragma once

#include "core/SilenceCuts.h"

#include <QString>

#include <functional>
#include <stop_token>

namespace montaz::audio {

inline constexpr core::TimeUs maxSilenceDurationUs = 30 * 60 * 1'000'000LL;

struct SilenceAnalysisResult {
    std::vector<core::CueRange> ranges;
    std::optional<core::SourceFileStamp> sourceStamp;
    QString error;
};

[[nodiscard]] SilenceAnalysisResult analyzeSilence(core::Profile profile, core::Clip audio,
    core::Source source, bool paired, double thresholdDb, int minimumMs, int paddingMs,
    std::stop_token stop, const std::function<void(int)>& progress);

} // namespace montaz::audio
