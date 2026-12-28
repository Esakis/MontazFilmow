#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

struct MoveResult {
    std::optional<Project> project;
    Id videoClipId;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return project.has_value(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

// Rozpoznaje obraz oraz Original połączony z obrazem.
[[nodiscard]] const Clip* moveVideoClip(const Project& project, std::string_view clipId);

// Ustawia dokładny początek ujęcia z parą lub samodzielnego Music/Voice.
// videoClipId wskazuje obraz albo klip samodzielnego dźwięku.
[[nodiscard]] MoveResult moveClip(const Project& project, std::string_view clipId,
                                  PreciseTimeUs start);

[[nodiscard]] MoveResult moveClips(const Project& project, const std::vector<Id>& clipIds,
                                   PreciseTimeUs delta);

// Domyka zakres po ujęciu i wstawia je przed obrazem o podanym UUID.
// Pusty identyfikator oznacza koniec obrazu po domknięciu. Własny UUID to brak zmiany.
[[nodiscard]] MoveResult reorderClip(const Project& project, std::string_view clipId,
                                     std::string_view beforeVideoId);

// Dodaje pełne źródło przed podanym obrazem, rozsuwając dalsze ujęcia i ich pary.
// Pusty identyfikator oznacza koniec ścieżki Video.
[[nodiscard]] MoveResult insertSource(const Project& project, std::string_view sourceId,
                                      std::string_view beforeVideoId);

} // namespace montaz::core
