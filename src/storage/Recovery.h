#pragma once

#include "storage/ProjectJson.h"

namespace montaz::storage {

class Recovery {
public:
    using Version = std::shared_ptr<const ProjectJson::FileIdentity>;
    static constexpr int intervalMs = 30'000;

    struct Candidate {
        QString filePath;
        QString originalPath;
        qint64 savedAtMs = 0;
        core::Project project;
        Version copyVersion;
        Version originalVersion;
    };

    // Wszystkie operacje dyskowe wywołuje wątek roboczy. Pusty originalPath
    // oznacza projekt, który nie miał ręcznego zapisu.
    [[nodiscard]] static QString defaultDirectory();
    [[nodiscard]] static QString filePath(const QString& directory, const core::Id& id);
    [[nodiscard]] static ProjectJson::Result write(const QString& directory, const core::Project& project,
                                                  const QString& originalPath, Version originalVersion,
                                                  qint64 savedAtMs, Version previousCopy = {},
                                                  const std::vector<QString>& protectedPaths = {});
    [[nodiscard]] static std::vector<Candidate> scan(const QString& directory);
    [[nodiscard]] static std::optional<Candidate> read(const QString& directory, const core::Id& id);
    [[nodiscard]] static QString discard(const QString& directory, const core::Id& id, Version copyVersion,
                                         const std::vector<QString>& protectedPaths = {});
    [[nodiscard]] static bool sameVersion(const Version& first, const Version& second);

private:
    struct Record;
    [[nodiscard]] static std::optional<Record> readRecord(const QString& directory, const core::Id& id);
};

} // namespace montaz::storage
