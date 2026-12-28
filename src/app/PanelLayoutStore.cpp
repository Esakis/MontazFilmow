#include "app/PanelLayoutStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringList>

#include <cmath>

namespace montaz::app {
namespace {

constexpr auto fileName = "ui-layout.json";
constexpr qint64 maxFileSize = 4096;
const QStringList sizeKeys{
    QStringLiteral("libraryWidth"),
    QStringLiteral("propertiesWidth"),
    QStringLiteral("timelineHeight"),
};

QString storageDirectory(bool applicationMode, const QUrl& testDirectory)
{
    if (!testDirectory.isEmpty()) {
        const QFileInfo directory(testDirectory.toLocalFile());
        return testDirectory.isLocalFile() && directory.isAbsolute() && directory.isDir()
            ? directory.absoluteFilePath() : QString{};
    }
    if (applicationMode && !QStandardPaths::isTestModeEnabled())
        return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return {};
}

QVariantMap validSizes(const QJsonObject& object)
{
    QVariantMap sizes;
    for (const auto& key : sizeKeys) {
        const double size = object.value(key).toDouble();
        if (size >= 1 && size <= 32768 && std::floor(size) == size)
            sizes.insert(key, static_cast<int>(size));
    }
    return sizes;
}

} // namespace

QVariantMap PanelLayoutStore::load(bool applicationMode, const QUrl& testDirectory) const
{
    const auto directory = storageDirectory(applicationMode, testDirectory);
    if (directory.isEmpty())
        return {};

    QFile file(QDir(directory).filePath(QLatin1String(fileName)));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto data = file.read(maxFileSize + 1);
    if (data.size() > maxFileSize)
        return {};
    return validSizes(QJsonDocument::fromJson(data).object());
}

bool PanelLayoutStore::save(bool applicationMode, const QUrl& testDirectory,
                            const QVariantMap& sizes) const
{
    const auto directory = storageDirectory(applicationMode, testDirectory);
    const auto validatedSizes = validSizes(QJsonObject::fromVariantMap(sizes));
    if (directory.isEmpty() || validatedSizes.size() != sizeKeys.size()
        || !QDir().mkpath(directory)) {
        return false;
    }

    QSaveFile file(QDir(directory).filePath(QLatin1String(fileName)));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const auto data = QJsonDocument(QJsonObject::fromVariantMap(validatedSizes)).toJson();
    return file.write(data) == data.size() && file.commit();
}

} // namespace montaz::app
