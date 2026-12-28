#pragma once

#include "core/Project.h"
#include "export/OutputTransaction.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

#include <memory>
#include <stop_token>

namespace montaz::storage {

struct SrtReadResult {
    std::vector<core::Cue> cues;
    QString error;
    // Numer bloku od 1. Zero oznacza błąd dotyczący całego pliku.
    qsizetype errorBlock = 0;
    [[nodiscard]] explicit operator bool() const noexcept { return error.isEmpty(); }
};

enum class SrtLineEnding { Lf, Crlf };

struct SrtFormat {
    bool writeBom = true;
    SrtLineEnding lineEnding = SrtLineEnding::Crlf;
};

class Srt {
public:
    [[nodiscard]] static SrtReadResult parse(QByteArrayView bytes, std::stop_token stop = {});
    [[nodiscard]] static SrtReadResult read(const std::filesystem::path& path, std::stop_token stop = {});
    // Widoczne zakresy na osi, dokładność 1 ms. Błędy zapisu zgłaszane przez wyjątek.
    [[nodiscard]] static QByteArray serialize(const core::Project& project, std::stop_token stop = {},
                                              SrtFormat format = {});
    // Przygotowuje zweryfikowaną transakcję bez publikowania pliku.
    [[nodiscard]] static std::unique_ptr<exporting::OutputTransaction> stage(
        const core::Project& project, const std::filesystem::path& path,
        std::span<const std::filesystem::path> protectedPaths = {},
        exporting::OutputOptions options = {}, std::stop_token stop = {}, SrtFormat format = {});
    static void save(const core::Project& project, const std::filesystem::path& path,
        std::span<const std::filesystem::path> protectedPaths = {},
        exporting::OutputOptions options = {}, std::stop_token stop = {}, SrtFormat format = {});
};

} // namespace montaz::storage
