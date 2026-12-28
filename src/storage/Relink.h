#pragma once

#include "core/Project.h"

#include <QString>
#include <QUrl>

#include <stop_token>

namespace montaz::storage {

using SourceFileStamp = core::SourceFileStamp;

struct RelinkResult {
    core::SourceAvailability availability = core::SourceAvailability::Unknown;
    std::optional<core::Source> source;
    std::optional<SourceFileStamp> stamp;
    QString error;
    explicit operator bool() const noexcept
    {
        return availability == core::SourceAvailability::Available && error.isEmpty();
    }
};

class Relink {
public:
    enum class Mode { Replacement, Existing };
    [[nodiscard]] static std::optional<std::filesystem::path> localPath(const QUrl& url);
    // Odczyt i walidacja odbywają się na wątku roboczym.
    [[nodiscard]] static RelinkResult inspect(const core::Project& project, const core::Id& id,
        const std::filesystem::path& path, std::stop_token stop = {}, Mode mode = Mode::Replacement);
    [[nodiscard]] static RelinkResult checkFile(const std::filesystem::path& path,
        const std::optional<SourceFileStamp>& expected = {});
    // Aktualizuje tylko źródło. Kompozycja i jej dokładne kotwice pozostają w projekcie.
    [[nodiscard]] static bool replace(core::Project& project, const core::Id& id,
                                      const RelinkResult& result, QString* error = nullptr);
};

} // namespace montaz::storage
