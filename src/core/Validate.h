#pragma once

#include "core/Project.h"

#include <string>

namespace montaz::core {

struct ValidationResult {
    // Pusty komunikat oznacza powodzenie. Błąd opisuje pierwszą przyczynę.
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

// Sprawdza dokument w pamięci, także gdy pliki oznaczono jako brakujące lub nieczytelne.
[[nodiscard]] ValidationResult validateProject(const Project& project);

// Sprawdza dokument i obecność elementów na osi. Blokuje projekt z użytym
// źródłem oznaczonym jako Missing lub Unreadable. Stan Unknown pozostaje do sprawdzenia przy odczycie.
[[nodiscard]] ValidationResult validateForExport(const Project& project);

} // namespace montaz::core
