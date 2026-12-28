#pragma once

#include "export/RenderJob.h"

namespace montaz::exporting {

// Sprawdza zamknięty plik MP4, również z aktywną rezerwacją OutputTransaction.
// Zwraca true po weryfikacji. Błąd lub anulowanie zgłasza wyjątek z przyczyną.
[[nodiscard]] bool verifyOutput(const std::filesystem::path& path, const core::Profile& profile,
                                const RenderResult& expected, std::stop_token stop = {});

} // namespace montaz::exporting
