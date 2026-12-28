#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

// Uzupełnia wymiary wyświetlanego obrazu i nominalny klatkaż.
void setFirstVideoProfile(Profile& profile, const Source& source, const Stream& video);

struct AppendResult {
    std::optional<Project> project;
    Id videoClipId;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return project.has_value(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

struct AppendFrameRangeResult : AppendResult {
    std::string warning;
};

// Dodaje pełny obraz na końcu ścieżki Video i dobiera domyślny dźwięk źródła.
// Zachowuje wspólne zero PTS źródła. Gdy brak czasu strumienia obrazu, używa czasu źródła.
// Zwraca zwalidowaną kopię i UUID nowego klipu obrazu albo polski komunikat błędu.
// Przy braku klatkażu pierwszego źródła profil przyjmuje 30/1 kl./s.
[[nodiscard]] AppendResult appendSource(const Project& project, std::string_view sourceId);

[[nodiscard]] AppendResult appendVideoLayerClip(const Project& project, std::string_view sourceId,
                                                int layer, TimeUs startUs);

// Dodaje zakres z indeksu prezentacji na końcu projektu. Ostrzeżenie w udanym
// wyniku oznacza, że w przedziale klipu nie wypada początek klatki projektu.
[[nodiscard]] AppendFrameRangeResult appendFrameRange(const Project& project, std::string_view sourceId,
                                                      const FrameRange& range);

} // namespace montaz::core
