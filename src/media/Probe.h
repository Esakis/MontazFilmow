#pragma once

#include "core/Project.h"

#include <string>
#include <stop_token>
#include <vector>

namespace montaz::media {

struct ProbeResult {
    // Także przy błędzie zawiera ścieżkę i stan dostępności.
    core::Source source;
    std::string error;
    std::vector<std::string> warnings;

    [[nodiscard]] explicit operator bool() const noexcept { return error.empty(); }
};

// Synchroniczny odczyt na wątku pracownika. Komunikaty są w UTF-8.
// Obsługuje samodzielne pliki multimedialne na lokalnym dysku.
// Stream::startUs powstaje przez przeliczenie początku strumienia z jego timeBase
// na mikrosekundy (do najbliższej wartości, połowy od zera) i odjęcie source.ptsOriginUs.
// Początek jest wspólny dla wszystkich strumieni. Długości są w mikrosekundach.
[[nodiscard]] ProbeResult probe(const std::filesystem::path& path);
// Jak probe, z możliwością przerwania otwierania i analizy przez pracownika.
[[nodiscard]] ProbeResult probeInterruptibly(const std::filesystem::path& path,
                                             std::stop_token stop);

// Tekst ostrzeżenia na podstawie metadanych. Pusty tekst przy braku PQ i HLG.
[[nodiscard]] std::string hdrWarning(const core::VideoColor& color);

} // namespace montaz::media
