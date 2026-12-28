#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

enum class TrimEdge { Start, End };

// Indeksowany przedział obejmuje również klatki przecięte wewnątrz
// przez istniejący podział. Flagi wskazują I i O źródła ustawiane na PTS.
struct TrimSelection {
    FrameRange frames;
    bool snapStart = false;
    bool snapEnd = false;
};

struct TrimResult {
    std::optional<Project> project;
    Id videoId;
    std::string error;
};

// Rozpoznaje także klip Original połączony z obrazem. Edytor krawędzi
// może wyszukiwać obraz również na V2 i V3.
[[nodiscard]] const Clip* trimVideoClip(const Project& project, std::string_view clipId, bool includeLayers = false);
[[nodiscard]] PreciseTimeUs trimFrameTime(const Stream& stream, TimeUs timeUs, std::int64_t pts);
[[nodiscard]] ClipTrimTiming trimTiming(const Clip& clip, const Stream& stream);
[[nodiscard]] ClipTrimTiming trimTiming(const Clip& clip, const Source& source, const Stream& stream);
// Granice źródła także dla starszych klipów z tempem, zapisanych bez trimTiming.
[[nodiscard]] ClipTrimTiming trimTimingForRate(const Clip& clip, const Source& source, const Stream& stream);
// Zachowuje źródłowy indeks PCM każdej pozostawionej próbki po zmianie brzegów na osi.
void preserveReversedAudioPhase(Clip& clip, const ClipTrimTiming& previous,
                                 PreciseTimeUs oldStart, PreciseTimeUs oldEnd);
[[nodiscard]] TrimResult trimClip(const Project& project, std::string_view clipId,
                                  const TrimSelection& selection, const Clip* animationOriginal = nullptr);

} // namespace montaz::core
