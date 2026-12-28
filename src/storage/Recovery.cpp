#include "storage/Recovery.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>
#include <mutex>

namespace montaz::storage {
namespace {

constexpr auto suffix = ".recovery";
constexpr qint64 maxRecordBytes = ProjectJson::maxFileBytes * 4 / 3 + 256 * 1024;
std::mutex mutations;

bool validOriginal(const QString& path)
{
    return path.isEmpty() || (path.size() >= 4 && path[0].isLetter() && path[0].unicode() < 128
        && path[1] == u':' && path[2] == u'/' && path.endsWith(u".montaz", Qt::CaseInsensitive));
}

QString sourceBase(const QString& original, const QString& copy)
{
    return original.isEmpty() ? copy : original;
}

} // namespace

struct Recovery::Record {
    Candidate candidate;
    QByteArray originalKey;
    QByteArray snapshot;
};

QString Recovery::defaultDirectory()
{
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath(QStringLiteral("odzyskiwanie"));
}

QString Recovery::filePath(const QString& directory, const core::Id& id)
{
    static const QRegularExpression uuid(QStringLiteral(
        "\\A[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\\z"));
    const auto name = QString::fromStdString(id);
    if (directory.isEmpty() || !QDir::isAbsolutePath(directory) || !uuid.match(name).hasMatch()) {
        return {};
    }
    return QDir::cleanPath(QDir(directory).filePath(name + QLatin1StringView(suffix)));
}

bool Recovery::sameVersion(const Version& first, const Version& second)
{
    return first && second && ProjectJson::versionKey(first) == ProjectJson::versionKey(second);
}

ProjectJson::Result Recovery::write(const QString& directory, const core::Project& project,
                                    const QString& originalPath, Version originalVersion,
                                    qint64 savedAtMs, Version previousCopy,
                                    const std::vector<QString>& protectedPaths)
{
    const auto path = filePath(directory, project.id);
    const auto original = QDir::fromNativeSeparators(originalPath);
    if (path.isEmpty() || !validOriginal(original)
        || (originalVersion && !ProjectJson::versionAtPath(originalVersion, original))) {
        return {.error = QStringLiteral("Nieprawidłowa ścieżka lub wersja dokumentu do odzyskiwania.")};
    }
    const auto base = sourceBase(original, path);
    auto storageProject = project;
    if (original.isEmpty()) {
        const auto workingDirectory = QDir::current();
        for (auto& source : storageProject.sources) {
            const auto sourcePath = QString::fromStdWString(source.path.native());
            source.path = workingDirectory.absoluteFilePath(sourcePath).toStdWString();
        }
    }
    QString error;
    const auto snapshot = ProjectJson::encode(storageProject, base, &error);
    if (!error.isEmpty()) {
        return {.error = std::move(error)};
    }
    auto originalKey = ProjectJson::versionKey(originalVersion);
    const std::lock_guard lock(mutations);
    if (const auto directoryError = ProjectJson::ensureDirectory(directory); !directoryError.isEmpty()) {
        return {.error = directoryError};
    }
    if (!ProjectJson::missingFile(path)) {
        const auto existing = readRecord(directory, project.id);
        if (previousCopy && (!existing || !sameVersion(previousCopy, existing->candidate.copyVersion))) {
            return {.error = QStringLiteral("Kopia zmieniła się na dysku albo ma alias.")};
        }
        if (existing && existing->candidate.originalPath.compare(original, Qt::CaseInsensitive) == 0) {
            if (previousCopy && !original.isEmpty() && !originalVersion && ProjectJson::missingFile(original)) {
                originalKey = existing->originalKey;
            } else if (!previousCopy && originalVersion && existing->originalKey != originalKey) {
                QByteArray manualData;
                const auto manual = ProjectJson::readData(original, ProjectJson::maxFileBytes, manualData);
                const auto saved = ProjectJson::decode(manualData, original);
                if (sameVersion(manual.identity, originalVersion) && saved && saved.project->id == project.id) {
                    previousCopy = existing->candidate.copyVersion;
                }
            }
            if (previousCopy && existing->originalKey == originalKey && existing->snapshot == snapshot) {
                return {.identity = existing->candidate.copyVersion};
            }
        }
        if (!previousCopy) {
            return {.error = QStringLiteral("Miejsce na kopię jest zajęte. Sprawdź kopie przy ponownym uruchomieniu.")};
        }
    } else {
        previousCopy.reset();
    }
    if (original.isEmpty() != originalKey.isEmpty()) {
        return {.error = QStringLiteral("Nie można potwierdzić wersji pierwotnego projektu.")};
    }
    const QJsonObject envelope{
        {QStringLiteral("recoveryVersion"), 1},
        {QStringLiteral("savedAtMs"), QString::number(savedAtMs)},
        {QStringLiteral("originalPath"), original},
        {QStringLiteral("originalVersion"), QString::fromLatin1(originalKey)},
        {QStringLiteral("project"), QString::fromLatin1(snapshot.toBase64())}
    };
    auto guarded = protectedPaths;
    if (!original.isEmpty()) {
        guarded.push_back(original);
    }
    const auto data = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    if (data.size() > maxRecordBytes) {
        return {.error = QStringLiteral("Kopia przekracza dopuszczalny rozmiar.")};
    }
    return ProjectJson::writeData(storageProject, base, path, data, std::move(previousCopy), guarded);
}

std::optional<Recovery::Record> Recovery::readRecord(const QString& directory, const core::Id& id)
{
    const auto path = filePath(directory, id);
    if (path.isEmpty()) {
        return {};
    }
    QByteArray data;
    auto read = ProjectJson::readData(path, maxRecordBytes, data);
    if (!read || !ProjectJson::singleLink(read.identity)) {
        return {};
    }
    const auto envelope = QJsonDocument::fromJson(data).object();
    const auto version = envelope.value(QStringLiteral("recoveryVersion"));
    const auto originalPath = envelope.value(QStringLiteral("originalPath"));
    const auto baseVersion = envelope.value(QStringLiteral("originalVersion"));
    const auto original = originalPath.toString();
    const auto key = baseVersion.toString().toLatin1();
    bool timeOk = false;
    const auto time = envelope.value(QStringLiteral("savedAtMs")).toString().toLongLong(&timeOk);
    if (version.toDouble() != 1 || !timeOk || !originalPath.isString() || !baseVersion.isString()
        || !validOriginal(original) || original.isEmpty() != key.isEmpty()) {
        return {};
    }
    auto snapshot = QByteArray::fromBase64Encoding(envelope.value(QStringLiteral("project")).toString().toLatin1(),
                                                   QByteArray::AbortOnBase64DecodingErrors);
    if (!snapshot) {
        return {};
    }
    auto result = ProjectJson::decode(snapshot.decoded, sourceBase(original, path));
    if (!result || result.project->id != id) {
        return {};
    }
    return Record{Candidate{path, original, time, std::move(*result.project), std::move(read.identity), {}},
                  key, std::move(snapshot.decoded)};
}

std::optional<Recovery::Candidate> Recovery::read(const QString& directory, const core::Id& id)
{
    auto record = readRecord(directory, id);
    if (!record) {
        return {};
    }
    auto& candidate = record->candidate;
    if (!candidate.originalPath.isEmpty() && !ProjectJson::missingFile(candidate.originalPath)) {
        QByteArray data;
        auto current = ProjectJson::readData(candidate.originalPath, ProjectJson::maxFileBytes, data);
        if (!current || ProjectJson::versionKey(current.identity) != record->originalKey) {
            return {};
        }
        const auto manual = ProjectJson::decode(data, candidate.originalPath);
        if (!manual || manual.project->id != id || *manual.project == candidate.project) {
            return {};
        }
        candidate.originalVersion = std::move(current.identity);
    }
    return std::move(candidate);
}

std::vector<Recovery::Candidate> Recovery::scan(const QString& directory)
{
    std::vector<Candidate> result;
    if (!ProjectJson::ordinaryDirectory(directory)) {
        return result;
    }
    const QDir folder(directory);
    const auto files = folder.entryList({QStringLiteral("*.recovery")}, QDir::Files | QDir::NoSymLinks);
    for (const auto& file : files) {
        const auto id = file.chopped(qsizetype(sizeof(".recovery") - 1)).toStdString();
        if (auto candidate = read(directory, id)) {
            result.push_back(std::move(*candidate));
        }
    }
    std::ranges::sort(result, [](const Candidate& left, const Candidate& right) {
        if (left.savedAtMs != right.savedAtMs) {
            return left.savedAtMs > right.savedAtMs;
        }
        return left.project.id < right.project.id;
    });
    return result;
}

QString Recovery::discard(const QString& directory, const core::Id& id, Version copyVersion,
                           const std::vector<QString>& protectedPaths)
{
    const auto path = filePath(directory, id);
    if (path.isEmpty() || !copyVersion) {
        return QStringLiteral("Nie można potwierdzić ścieżki i wersji kopii do usunięcia.");
    }
    const std::lock_guard lock(mutations);
    if (ProjectJson::missingFile(path)) {
        return {};
    }
    const auto record = readRecord(directory, id);
    if (!record || !sameVersion(copyVersion, record->candidate.copyVersion)) {
        return QStringLiteral("Wybrana kopia zmieniła się na dysku albo ma alias.");
    }
    auto guarded = protectedPaths;
    guarded.push_back(record->candidate.originalPath);
    for (const auto& source : record->candidate.project.sources) {
        guarded.push_back(QString::fromStdWString(source.path.native()));
    }
    return ProjectJson::removeData(path, *copyVersion, guarded);
}

} // namespace montaz::storage
