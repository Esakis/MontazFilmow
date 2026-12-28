#pragma once

#include "core/CueAnchor.h"
#include "core/Remove.h"

#include <span>

namespace montaz::core {

struct SilenceTarget {
    const Clip* audio = nullptr;
    const Clip* video = nullptr;
};

inline constexpr std::size_t maxSilenceRanges = 256;

[[nodiscard]] SilenceTarget silenceTarget(const Project& project, std::string_view clipId);
// Zakresy w kolejności osi, granice dopasowane przez analizę. Przed zapisem
// wyniku wywołujący waliduje kompletny dokument i jego rozmiar.
[[nodiscard]] RemoveResult cutSilence(const Project& project, SilenceTarget target,
    const Source& source, std::span<const CueRange> ranges, bool closeGaps);

} // namespace montaz::core
