#pragma once

#include "core/Cue.h"

#include <span>

namespace montaz::core {

struct CueRange {
    PreciseTimeUs start;
    PreciseTimeUs end;
    bool operator==(const CueRange&) const = default;
};

// Widoczny przedział półotwarty na osi. Brak wyniku przy pełnym ukryciu.
[[nodiscard]] std::optional<CueRange> visibleCueRange(const Project& project, const Cue& cue);
// Napis musi pokrywać się z ujęciem. Pełny zakres musi mieścić się w źródle.
[[nodiscard]] CueEditResult pinCue(const Project& project, std::string_view cueId,
    std::string_view clipId);
// Widoczny zakres przechodzi na oś projektu z zachowaniem ułamków.
[[nodiscard]] CueEditResult unpinCue(const Project& project, std::string_view cueId);

namespace detail {

// Odwzorowanie tylko w obrębie widocznego klipu, z domknięciem na końcu.
[[nodiscard]] CueRange cueClipSourceRange(const Project& project, const Clip& clip);
[[nodiscard]] PreciseTimeUs cueSourceAt(const Project& project, const Clip& clip, PreciseTimeUs time);
[[nodiscard]] std::optional<CueRange> projectCueAnchor(const Project& project,
    const Clip& clip, const CueAnchor& anchor);
// Granice używane w edycji z dokładnością do całej mikrosekundy.
[[nodiscard]] TimeUs cueEndUs(PreciseTimeUs end);
[[nodiscard]] PreciseTimeUs cueSplitTime(const Project& project, const Cue& cue, TimeUs timeUs);
void splitCueAnchors(Project& project, const Id& leftClipId, const Id& rightClipId,
    PreciseTimeUs sourceCut, bool reversed = false);
struct CueSplitBoundary {
    PreciseTimeUs sourceTime;
    Id rightClipId;
};
// Granice w kolejności odtwarzania. Budżet ogranicza rozrost tekstu przy podziale.
void splitCueAnchors(Project& project, const Id& clipId, std::span<const CueSplitBoundary> cuts,
    bool reversed, std::size_t extraTextBytes);

} // namespace detail

} // namespace montaz::core
