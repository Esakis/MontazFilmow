#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

struct RemoveResult {
    std::optional<Project> project;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return project.has_value(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

// Usuwa wskazany klip i jego parę, jeśli istnieje. Domknięcie przesuwa
// późniejsze ujęcia główne o dokładną długość usuniętego obrazu.
// Pusty lub nieznany identyfikator oraz kolizja zwracają błąd bez projektu.
[[nodiscard]] RemoveResult removeClip(const Project& project, std::string_view clipId,
                                      bool closeGap = false);

[[nodiscard]] RemoveResult removeClips(const Project& project, const std::vector<Id>& clipIds,
                                       bool closeGap);

} // namespace montaz::core
