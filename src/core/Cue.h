#pragma once

#include "core/Trim.h"

namespace montaz::core {

struct CueEditResult {
    std::optional<Project> project;
    Id cueId;
    std::string error;
};

inline constexpr TimeUs defaultCueDurationUs = 2'000'000;

[[nodiscard]] const Cue* findCue(const Project& project, std::string_view cueId);
[[nodiscard]] CueEditResult addCue(const Project& project, TimeUs startUs,
    std::string text = {}, TimeUs durationUs = defaultCueDurationUs, CaptionStyle style = {});
[[nodiscard]] CueEditResult setCueText(const Project& project, std::string_view cueId, std::string text);
[[nodiscard]] CueEditResult setCueStyle(const Project& project, std::string_view cueId, CaptionStyle style);
[[nodiscard]] CueEditResult moveCue(const Project& project, std::string_view cueId, TimeUs startUs);
[[nodiscard]] CueEditResult setCueRange(const Project& project, std::string_view cueId,
    TimeUs startUs, TimeUs endUs);
[[nodiscard]] CueEditResult editCue(const Project& project, std::string_view cueId,
    TimeUs startUs, TimeUs endUs, std::string text);
[[nodiscard]] CueEditResult trimCue(const Project& project, std::string_view cueId,
    TrimEdge edge, TimeUs timeUs);
// Lewy fragment zachowuje UUID. Wynik zawiera UUID prawego fragmentu.
[[nodiscard]] CueEditResult splitCue(const Project& project, std::string_view cueId, TimeUs timeUs);
[[nodiscard]] CueEditResult removeCue(const Project& project, std::string_view cueId);

} // namespace montaz::core
