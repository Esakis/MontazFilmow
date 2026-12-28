#pragma once

#include "core/Trim.h"

namespace montaz::core {

// Rozpoznaje samodzielny klip w ścieżce Original, Music lub Voice.
[[nodiscard]] const Clip* independentAudioClip(const Project& project, std::string_view clipId);

struct AudioEditResult {
    std::optional<Project> project;
    Id clipId;
    std::string error;
};

[[nodiscard]] AudioEditResult setClipAudioParameters(const Project& project,
    std::string_view clipId, AudioParameters parameters);
[[nodiscard]] AudioEditResult setNoiseReduction(const Project& project,
    std::string_view clipId, double strength);
[[nodiscard]] AudioEditResult setMusicDucking(const Project& project,
    std::string_view clipId, double amountDb, int attackMs, int releaseMs);
[[nodiscard]] AudioEditResult setTrackMuted(const Project& project, TrackKind track, bool muted);
[[nodiscard]] TimeUs audioFadeLimitUs(const Clip& clip, PreciseTimeUs end);
// Przy skróceniu zachowuje najpierw obwiednię na przeciwległej krawędzi.
void fitAudioFades(Clip& clip, TrimEdge editedEdge);

// Wybiera domyślny strumień audio także ze źródła zawierającego obraz.
[[nodiscard]] AudioEditResult addAudioClip(const Project& project, std::string_view sourceId,
                                           TrackKind track, TimeUs startUs);

// Ustawia brzeg w bezwzględnym czasie filmu (µs). Drugi brzeg pozostaje na miejscu.
// W klipie Original skraca bieżący zakres, zachowując istniejące kotwice próbek.
[[nodiscard]] AudioEditResult trimAudioClip(const Project& project, std::string_view clipId,
                                            TrimEdge edge, TimeUs filmTimeUs);

} // namespace montaz::core
