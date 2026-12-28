#pragma once

#include "core/Project.h"

#include <QByteArray>
#include <QString>

#include <memory>
#include <optional>
#include <vector>

namespace montaz::storage {

class ProjectJson {
public:
    struct FileIdentity;
    struct Result {
        // Wypełniony po odczycie. Zapis zwraca token zapisanej wersji.
        std::optional<core::Project> project;
        QString error;
        // Token własności istniejącej wersji. Przechowywany przez kontroler.
        std::shared_ptr<const FileIdentity> identity;
        // Bieżące stany plików, niezależne od utrwalonych metadanych.
        std::vector<core::SourceAvailability> availability;
        explicit operator bool() const noexcept { return error.isEmpty(); }
    };

    static constexpr int schemaVersion = core::Project::currentSchemaVersion;
    static constexpr qint64 maxFileBytes = 32 * 1024 * 1024;
    // Sama konwersja pracuje na przekazanych danych, bez otwierania źródeł.
    [[nodiscard]] static QByteArray encode(const core::Project& project, const QString& projectFile,
                                           QString* error = nullptr);
    // Sprawdzenie zapisywalności ze ścieżkami bezwzględnymi w wątku roboczym.
    [[nodiscard]] static QString checkSize(const core::Project& project);
    // Rozmiar ze ścieżkami bezwzględnymi. Projekt powyżej limitu można zmieniać bez wzrostu rozmiaru.
    [[nodiscard]] static QString checkEditSize(const core::Project& before, const core::Project& after);
    [[nodiscard]] static Result decode(const QByteArray& json, const QString& projectFile);
    // Operacje blokujące, przeznaczone dla wątku roboczego.
    // Zastąpienie istniejącego pliku wymaga tokenu poprzedniej wersji.
    [[nodiscard]] static Result load(const QString& projectFile);
    [[nodiscard]] static Result save(const core::Project& project, const QString& projectFile,
                                      std::shared_ptr<const FileIdentity> previous = {},
                                      const std::vector<QString>& protectedPaths = {});

private:
    friend class Recovery;
    [[nodiscard]] static QString ensureDirectory(const QString& directory);
    [[nodiscard]] static bool ordinaryDirectory(const QString& directory);
    [[nodiscard]] static bool missingFile(const QString& file);
    [[nodiscard]] static Result readData(const QString& file, qint64 limit, QByteArray& data);
    [[nodiscard]] static QByteArray versionKey(const std::shared_ptr<const FileIdentity>& version);
    [[nodiscard]] static bool versionAtPath(const std::shared_ptr<const FileIdentity>& version, const QString& file);
    [[nodiscard]] static bool singleLink(const std::shared_ptr<const FileIdentity>& version);
    [[nodiscard]] static Result writeData(const core::Project& project, const QString& projectBase,
                                          const QString& file, const QByteArray& data,
                                          std::shared_ptr<const FileIdentity> previous,
                                          const std::vector<QString>& protectedPaths);
    [[nodiscard]] static QString removeData(const QString& file, const FileIdentity& previous,
                                           const std::vector<QString>& protectedPaths);
};

} // namespace montaz::storage
