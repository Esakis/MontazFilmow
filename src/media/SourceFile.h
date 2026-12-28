#pragma once

#include "core/Project.h"

#include <QString>
#include <QUrl>

#include <memory>
#include <stdexcept>

namespace montaz::media {

class SourceFileError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SourceFile {
    core::SourceAvailability availability = core::SourceAvailability::Unreadable;
    std::optional<core::SourceFileStamp> stamp;
    QString error;
    // Opcjonalny uchwyt z ochroną przed zapisem i usunięciem na czas odczytu.
    std::shared_ptr<void> lease;
};

[[nodiscard]] std::optional<std::filesystem::path> localSourcePath(const QUrl& url);
[[nodiscard]] SourceFile checkSourceFile(const std::filesystem::path& path,
    const std::optional<core::SourceFileStamp>& expected = {}, bool retain = false);
void requireSourceFile(const std::filesystem::path& path, core::SourceAvailability availability,
                       const std::optional<core::SourceFileStamp>& stamp);

} // namespace montaz::media
