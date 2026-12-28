#include "media/SourceFile.h"

#include <QDir>

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace montaz::media {
namespace {

bool validPath(const QString& path)
{
    if (path.size() < 4 || path.size() > 32762 || !path.isValidUtf16()
        || !((path[0] >= u'A' && path[0] <= u'Z') || (path[0] >= u'a' && path[0] <= u'z'))
        || path[1] != u':' || path[2] != u'/') {
        return false;
    }
    const auto parts = path.mid(3).split(u'/');
    return std::ranges::all_of(parts, [](const QString& name) {
        if (name == u"." || name == u"..") {
            return true;
        }
        if (name.isEmpty() || name.size() > 255 || name.endsWith(u'.') || name.endsWith(u' ')) {
            return false;
        }
        const auto stem = name.section(u'.', 0, 0).trimmed().toUpper();
        return stem != u"CON" && stem != u"PRN" && stem != u"AUX" && stem != u"NUL"
            && stem != u"CONIN$" && stem != u"CONOUT$"
            && !(stem.size() == 4 && (stem.startsWith(u"COM") || stem.startsWith(u"LPT"))
                 && QStringLiteral("0123456789¹²³").contains(stem.back()))
            && std::ranges::none_of(name, [](QChar c) {
                return c.unicode() < 32 || QStringLiteral("<>:\"|?*").contains(c);
            });
    });
}

SourceFile fileError(const QString& path, core::SourceAvailability availability)
{
    const auto message = availability == core::SourceAvailability::Missing
        ? QStringLiteral("Brak pliku źródła „%1”. Przywróć go lub użyj opcji „Wskaż plik”.")
        : QStringLiteral("Nie można odczytać źródła „%1”. Sprawdź dostęp lub użyj opcji „Wskaż plik”.");
    return {availability, {}, message.arg(path), {}};
}

SourceFile windowsError(const QString& path, DWORD error)
{
    return fileError(path, error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
        ? core::SourceAvailability::Missing : core::SourceAvailability::Unreadable);
}

std::wstring nativePath(const QString& path)
{
    return L"\\\\?\\" + QDir::toNativeSeparators(path).toStdWString();
}

using FileLease = std::shared_ptr<void>;

FileLease keepHandle(HANDLE handle)
{
    return FileLease(handle, [](void* file) { CloseHandle(file); });
}

} // namespace

std::optional<std::filesystem::path> localSourcePath(const QUrl& url)
{
    if (!url.isValid() || !url.isLocalFile() || !url.host().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return {};
    }
    const auto path = QDir::fromNativeSeparators(url.toLocalFile());
    if (!validPath(path)) {
        return {};
    }
    const auto clean = QDir::cleanPath(path);
    if (!validPath(clean)) {
        return {};
    }
    return std::filesystem::path(QDir::toNativeSeparators(clean).toStdWString());
}

SourceFile checkSourceFile(const std::filesystem::path& path,
                           const std::optional<core::SourceFileStamp>& expected, bool retain)
{
    using A = core::SourceAvailability;
    const auto name = QDir::fromNativeSeparators(QString::fromStdWString(path.native()));
    if (!validPath(name) || name != QDir::cleanPath(name)) {
        return fileError(name, A::Unreadable);
    }
    const auto root = QDir::toNativeSeparators(name.left(3)).toStdWString();
    switch (GetDriveTypeW(root.c_str())) {
    case DRIVE_REMOTE:
    case DRIVE_UNKNOWN: return fileError(name, A::Unreadable);
    case DRIVE_NO_ROOT_DIR: return fileError(name, A::Missing);
    }
    std::vector<FileLease> parents;
    for (qsizetype end = name.indexOf(u'/', 3); end >= 0; end = name.indexOf(u'/', end + 1)) {
        const auto path = nativePath(name.left(end));
        auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            return windowsError(name, GetLastError());
        }
        if (retain) {
            const auto directory = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (directory == INVALID_HANDLE_VALUE) {
                return windowsError(name, GetLastError());
            }
            parents.push_back(keepHandle(directory));
            FILE_ATTRIBUTE_TAG_INFO details{};
            if (!GetFileInformationByHandleEx(directory, FileAttributeTagInfo, &details, sizeof(details))) {
                return windowsError(name, GetLastError());
            }
            attributes = details.FileAttributes;
        }
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)
            || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
            return fileError(name, A::Unreadable);
        }
    }
    const auto attributes = GetFileAttributesW(nativePath(name).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return windowsError(name, GetLastError());
    }
    constexpr DWORD unsafe = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE;
    if (attributes & unsafe) {
        return fileError(name, A::Unreadable);
    }
    const DWORD sharing = retain ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const auto handle = CreateFileW(nativePath(name).c_str(), GENERIC_READ, sharing, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return windowsError(name, GetLastError());
    }
    auto lease = keepHandle(handle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info)
        || (info.dwFileAttributes & unsafe)) {
        return fileError(name, A::Unreadable);
    }
    const auto wide = [](DWORD high, DWORD low) { return (std::uint64_t{high} << 32) | low; };
    core::SourceFileStamp actual{
        .volume = info.dwVolumeSerialNumber,
        .fileIdLow = wide(info.nFileIndexHigh, info.nFileIndexLow),
        .size = wide(info.nFileSizeHigh, info.nFileSizeLow),
        .created = wide(info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime),
        .modified = wide(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime)};
    FILE_ID_INFO id{};
    if (GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id))) {
        actual.volume = id.VolumeSerialNumber;
        std::memcpy(&actual.fileIdLow, id.FileId.Identifier, sizeof(actual.fileIdLow));
        std::memcpy(&actual.fileIdHigh, id.FileId.Identifier + sizeof(actual.fileIdLow), sizeof(actual.fileIdHigh));
        actual.extendedId = true;
    }
    if (expected && actual != *expected) {
        return {A::Unreadable, {}, QStringLiteral("Plik źródła „%1” został zmieniony. Użyj opcji „Wskaż plik”.")
            .arg(name), {}};
    }
    if (retain) {
        parents.push_back(std::move(lease));
        return {A::Available, actual, {}, std::make_shared<std::vector<FileLease>>(std::move(parents))};
    }
    return {A::Available, actual, {}, {}};
}

void requireSourceFile(const std::filesystem::path& path, core::SourceAvailability availability,
                       const std::optional<core::SourceFileStamp>& stamp)
{
    using A = core::SourceAvailability;
    if (availability == A::Missing || availability == A::Unreadable) {
        throw SourceFileError(fileError(QString::fromStdWString(path.native()), availability)
                                  .error.toStdString());
    }
    const auto checked = checkSourceFile(path, stamp);
    if (!checked.error.isEmpty()) {
        throw SourceFileError(checked.error.toStdString());
    }
}

} // namespace montaz::media
