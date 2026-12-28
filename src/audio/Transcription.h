#pragma once

#include "core/Project.h"

#include <QString>

#include <functional>
#include <stop_token>

namespace montaz::audio {

inline constexpr core::TimeUs maxTranscriptionDurationUs = 30 * 60 * 1'000'000LL;

struct TranscriptionResult {
    std::vector<core::Cue> cues;
    std::optional<core::SourceFileStamp> sourceStamp;
    QString error;
};

// Synchroniczna analiza jednego klipu na wątku pracownika. Wynik jest na osi projektu.
[[nodiscard]] TranscriptionResult transcribeAudio(core::Profile profile, core::Clip clip,
    core::Source source, const QString& runtimeDirectory, std::stop_token stop,
    const std::function<void(int)>& progress);

} // namespace montaz::audio
