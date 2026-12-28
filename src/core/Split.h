#pragma once

#include "core/Project.h"

#include <span>
#include <string_view>

namespace montaz::core {

struct SplitResult {
    std::optional<Project> project;
    Id rightVideoClipId;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

// Rozdziela Video, parę Video/Original lub samodzielny klip Music/Voice.
// project zawiera zwalidowaną kopię tylko po zmianie. Na granicy klipu
// zwraca pusty wynik bez błędu. Lewa część zachowuje identyfikatory,
// a rightVideoClipId wskazuje prawą część obrazu lub samodzielnego dźwięku.
[[nodiscard]] SplitResult splitClip(const Project& project, std::string_view clipId, TimeUs cutUs);
[[nodiscard]] SplitResult splitClipAtTime(const Project& project, std::string_view clipId, PreciseTimeUs cut);
// Granice rosnąco. Seria podziałów V1 z zachowaniem przejść i jedną kopią projektu.
[[nodiscard]] SplitResult splitClipAtTimes(const Project& project, std::string_view clipId,
                                          std::span<const PreciseTimeUs> cuts);

} // namespace montaz::core
