#pragma once

#include "core/Project.h"
#include "core/Validate.h"

#include <cstddef>
#include <memory>
#include <optional>

namespace montaz::core {

class History {
public:
    // Limit obejmuje bieżący stan dokumentu.
    static constexpr std::size_t maxStates = 100;

    struct ApplyResult {
        bool changed = false;
        ValidationResult validation;
    };

    // Stan początkowy powinien być poprawnym dokumentem.
    explicit History(const Project& initial);
    ~History();
    void reset(const Project& initial);

    // Kandydat to kopia dokumentu po wykonaniu polecenia. Błąd i identyczny
    // dokument pozostawiają pozycję historii oraz gałąź ponawiania.
    [[nodiscard]] ApplyResult apply(const Project& candidate);
    [[nodiscard]] bool canUndo() const noexcept;
    [[nodiscard]] bool canRedo() const noexcept;
    // Brak wartości oznacza, że w danym kierunku nie ma kolejnego stanu.
    [[nodiscard]] std::optional<Project> undo();
    [[nodiscard]] std::optional<Project> redo();

private:
    struct Storage;
    std::unique_ptr<Storage> storage_;
};

} // namespace montaz::core
