#include "cache/CacheStore.h"

#include "media/SourceFile.h"
#include "export/OutputTransaction.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDebug>
#include <QDir>
#include <QIODevice>
#include <QUuid>
#include <QtEndian>

#include <Windows.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <new>
#include <mutex>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

extern "C" NTSTATUS NTAPI NtSetInformationFile(
    HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);

namespace montaz::cache {
namespace {

using Handle = std::shared_ptr<void>;
constexpr DWORD shareRead = FILE_SHARE_READ;
constexpr DWORD unsafeAttributes = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE;
constexpr qsizetype digestBytes = 32;
constexpr qsizetype headerBytes = 8 + 4 * digestBytes;
constexpr auto magic = "MFCACHE1";
constexpr auto movieMagic = "MFMOVIE1";
constexpr qsizetype movieFooterBytes = headerBytes + 8;
constexpr qint64 boxHeaderBytes = 16;
constexpr DWORD ioBlockBytes = 256 * 1024;

// Only fixed operation names and numeric codes belong in this log.
bool rejected(const char* stage, const char* operation, DWORD error = ERROR_SUCCESS,
              NTSTATUS status = 0)
{
    if (qgetenv("MONTAZ_CACHE_DIAGNOSTICS") == "1") {
        qInfo("CacheStore stage=%s operation=%s win32=%lu ntstatus=0x%08lX",
              stage, operation, error, static_cast<unsigned long>(status));
    }
    return false;
}

Handle keep(HANDLE handle)
{
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        return {};
    }
    return Handle(handle, [](void* value) { CloseHandle(value); });
}

Handle openChild(HANDLE parent, std::wstring_view name, ACCESS_MASK access, ULONG share,
                 ULONG disposition, ULONG options, DWORD& error, const char* stage)
{
    const auto bytes = static_cast<USHORT>(name.size() * sizeof(wchar_t));
    UNICODE_STRING leaf{bytes, bytes, const_cast<wchar_t*>(name.data())};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &leaf, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
                               parent, nullptr);
    IO_STATUS_BLOCK io{};
    HANDLE handle = INVALID_HANDLE_VALUE;
    const auto status = NtCreateFile(&handle, access | SYNCHRONIZE, &attributes, &io, nullptr,
        FILE_ATTRIBUTE_NORMAL, share, disposition,
        options | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    error = status < 0 ? RtlNtStatusToDosError(status) : ERROR_SUCCESS;
    if (status < 0) {
        rejected(stage, "NtCreateFile", error, status);
    }
    return status < 0 ? Handle{} : keep(handle);
}

QByteArray digest(QByteArrayView bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

quint64 ticks(FILETIME time)
{
    return (quint64{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

QByteArray identity(HANDLE handle, const BY_HANDLE_FILE_INFORMATION& info)
{
    FILE_ID_INFO id{};
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id))) {
        rejected("identity", "FileIdInfo", GetLastError());
        return {};
    }
    QByteArray bytes(reinterpret_cast<const char*>(id.FileId.Identifier), sizeof(id.FileId.Identifier));
    QDataStream out(&bytes, QIODevice::Append);
    out << quint64(id.VolumeSerialNumber) << ticks(info.ftCreationTime);
    return digest(bytes);
}

bool ordinaryDirectory(HANDLE handle)
{
    SetLastError(ERROR_SUCCESS);
    if (GetFileType(handle) != FILE_TYPE_DISK) {
        return rejected("directory", "GetFileType", GetLastError());
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) {
        return rejected("directory", "GetFileInformationByHandle", GetLastError());
    }
    return ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            && !(info.dwFileAttributes & unsafeAttributes))
        || rejected("directory", "attributes");
}

bool sameLeaf(HANDLE handle, std::wstring_view expected, bool ignoreCase)
{
    alignas(FILE_NAME_INFO) std::array<std::byte, 65536 + sizeof(FILE_NAME_INFO)> buffer{};
    if (!GetFileInformationByHandleEx(handle, FileNormalizedNameInfo, buffer.data(),
                                      static_cast<DWORD>(buffer.size()))) {
        return rejected("sameLeaf", "FileNormalizedNameInfo", GetLastError());
    }
    const auto* info = reinterpret_cast<const FILE_NAME_INFO*>(buffer.data());
    auto name = std::wstring_view(info->FileName, info->FileNameLength / sizeof(wchar_t));
    const auto last = name.find_last_of(L'\\');
    name.remove_prefix(last == name.npos ? 0 : last + 1);
    if (expected.size() != name.size()) {
        return rejected("sameLeaf", "lengthMismatch");
    }
    const auto comparison = CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
        expected.data(), static_cast<int>(expected.size()), ignoreCase);
    if (comparison == 0) {
        return rejected("sameLeaf", "CompareStringOrdinal", GetLastError());
    }
    return comparison == CSTR_EQUAL || rejected("sameLeaf", "nameMismatch");
}

std::vector<Handle> openDirectory(const QString& input, DWORD& error)
{
    const auto path = QDir::fromNativeSeparators(input);
    if (path.size() < 4 || path.size() > 32762 || !path.isValidUtf16()
        || !((path[0] >= u'A' && path[0] <= u'Z') || (path[0] >= u'a' && path[0] <= u'z'))
        || path[1] != u':' || path[2] != u'/') {
        rejected("ready", "pathSyntax");
        return {};
    }
    const auto parts = path.mid(3).split(u'/');
    if (!std::ranges::all_of(parts, [](const QString& name) {
        const auto stem = name.section(u'.', 0, 0).trimmed().toUpper();
        const bool numberedDevice = stem.size() == 4
            && (stem.startsWith(u"COM") || stem.startsWith(u"LPT"))
            && QStringLiteral("0123456789¹²³").contains(stem.back());
        return !numberedDevice && stem != u"CON" && stem != u"PRN" && stem != u"AUX"
            && stem != u"NUL" && stem != u"CONIN$" && stem != u"CONOUT$"
            && !name.isEmpty() && name.size() <= 255 && !name.endsWith(u'.') && !name.endsWith(u' ')
            && std::ranges::none_of(name, [](QChar c) {
                return c.unicode() < 32 || QStringLiteral("<>:\"|?*").contains(c);
            });
    })) {
        rejected("ready", "directoryComponent");
        return {};
    }

    const auto rootName = QDir::toNativeSeparators(path.left(3)).toStdWString();
    const auto drive = GetDriveTypeW(rootName.c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK) {
        rejected("ready", "driveType");
        return {};
    }
    // A substituted DOS drive can alias a directory reached through a junction.
    wchar_t target[1024]{};
    if (!QueryDosDeviceW(rootName.substr(0, 2).c_str(), target, DWORD(std::size(target)))) {
        rejected("ready", "QueryDosDeviceW", GetLastError());
        return {};
    }
    if (!std::wstring_view(target).starts_with(L"\\Device\\")) {
        rejected("ready", "driveAlias");
        return {};
    }

    constexpr DWORD directoryAccess = FILE_TRAVERSE | FILE_READ_ATTRIBUTES;
    constexpr DWORD directoryShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
    const auto rootHandle = CreateFileW(rootName.c_str(), directoryAccess, directoryShare, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (rootHandle == INVALID_HANDLE_VALUE) {
        rejected("ready", "CreateFileW", GetLastError());
        return {};
    }
    auto root = keep(rootHandle);
    if (!ordinaryDirectory(root.get())) {
        return {};
    }
    std::vector<Handle> parents;
    parents.push_back(std::move(root));
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const auto leaf = parts[i].toStdWString();
        const auto access = directoryAccess | (i + 1 == parts.size() ? FILE_LIST_DIRECTORY : 0);
        auto child = openChild(parents.back().get(), leaf, access, directoryShare,
                               FILE_OPEN_IF, FILE_DIRECTORY_FILE, error, "ready.openDirectory");
        if (!child || !ordinaryDirectory(child.get()) || !sameLeaf(child.get(), leaf, true)) {
            return {};
        }
        parents.push_back(std::move(child));
    }
    return parents;
}

bool validKey(QByteArrayView key)
{
    return key.size() == 64 && std::ranges::all_of(key, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::wstring leafFor(const QByteArray& key)
{
    return QString::fromLatin1(key + ".mfc").toStdWString();
}

struct Record {
    qint64 size;
    quint64 accessed;
    QByteArray checksum;
    QByteArray fileId;
    qint64 metadataSize = 0;
};

std::optional<Record> readRecord(HANDLE file, const QByteArray& rootId, const QByteArray& key)
{
    SetLastError(ERROR_SUCCESS);
    if (GetFileType(file) != FILE_TYPE_DISK) {
        rejected("readRecord", "GetFileType", GetLastError());
        return {};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info)) {
        rejected("readRecord", "GetFileInformationByHandle", GetLastError());
        return {};
    }
    if ((info.dwFileAttributes & (unsafeAttributes | FILE_ATTRIBUTE_DIRECTORY))
        || info.nNumberOfLinks != 1 || info.nFileSizeHigh || info.nFileSizeLow <= headerBytes
        || info.nFileSizeLow > headerBytes + CacheStore::maxEntryBytes) {
        rejected("readRecord", "attributesLinksOrSize");
        return {};
    }
    if (!sameLeaf(file, leafFor(key), false)) {
        return {};
    }
    QByteArray header(headerBytes, Qt::Uninitialized);
    DWORD count = 0;
    const auto fileId = identity(file, info);
    if (!ReadFile(file, header.data(), DWORD(header.size()), &count, nullptr)) {
        rejected("readRecord", "ReadFile", GetLastError());
        return {};
    }
    if (count != headerBytes
        || !header.startsWith(magic) || header.mid(8, digestBytes) != rootId
        || header.mid(8 + digestBytes, digestBytes) != fileId
        || header.mid(8 + 2 * digestBytes, digestBytes) != QByteArray::fromHex(key)) {
        rejected("readRecord", "headerValidation");
        return {};
    }
    return Record{info.nFileSizeLow, ticks(info.ftLastAccessTime), header.right(digestBytes), fileId};
}

QByteArray readData(HANDLE file, const Record& record)
{
    QByteArray data(record.size - headerBytes, Qt::Uninitialized);
    DWORD count = 0;
    if (!ReadFile(file, data.data(), DWORD(data.size()), &count, nullptr)) {
        rejected("readData", "ReadFile", GetLastError());
        return {};
    }
    if (count != data.size() || digest(data) != record.checksum) {
        rejected("readData", "sizeOrChecksum");
        return {};
    }
    return data;
}

std::wstring movieLeaf(const QByteArray& key)
{
    return QString::fromLatin1(key + ".mp4").toStdWString();
}

bool position(HANDLE file, qint64 offset)
{
    LARGE_INTEGER at{};
    at.QuadPart = offset;
    return SetFilePointerEx(file, at, nullptr, FILE_BEGIN);
}

bool readExact(HANDLE file, char* bytes, DWORD size)
{
    DWORD count = 0;
    return ReadFile(file, bytes, size, &count, nullptr) && count == size;
}

std::optional<Record> readMovieRecord(HANDLE file, const QByteArray& rootId, const QByteArray& key)
{
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info)
        || (info.dwFileAttributes & (unsafeAttributes | FILE_ATTRIBUTE_DIRECTORY))
        || info.nNumberOfLinks != 1 || !sameLeaf(file, movieLeaf(key), false)
        || !GetFileSizeEx(file, &size) || size.QuadPart <= movieFooterBytes + boxHeaderBytes) {
        return {};
    }
    const auto footerOffset = size.QuadPart - movieFooterBytes;
    QByteArray footer(movieFooterBytes, Qt::Uninitialized);
    const auto fileId = identity(file, info);
    if (fileId.isEmpty() || !position(file, footerOffset)
        || !readExact(file, footer.data(), DWORD(footer.size())) || !footer.startsWith(movieMagic)
        || footer.mid(8, digestBytes) != rootId || footer.mid(8 + digestBytes, digestBytes) != fileId
        || footer.mid(8 + 2 * digestBytes, digestBytes) != QByteArray::fromHex(key)) {
        return {};
    }
    const auto metadataSize = qFromBigEndian<quint64>(footer.constData() + headerBytes);
    if (metadataSize == 0 || metadataSize > quint64(footerOffset - boxHeaderBytes)) {
        return {};
    }
    const auto boxOffset = footerOffset - qint64(metadataSize) - boxHeaderBytes;
    QByteArray box(boxHeaderBytes, Qt::Uninitialized);
    if (!position(file, boxOffset) || !readExact(file, box.data(), DWORD(box.size()))
        || qFromBigEndian<quint32>(box.constData()) != 1 || box.mid(4, 4) != "free"
        || qFromBigEndian<quint64>(box.constData() + 8) != quint64(size.QuadPart - boxOffset)) {
        return {};
    }
    return Record{size.QuadPart, ticks(info.ftLastAccessTime),
                  footer.mid(8 + 3 * digestBytes, digestBytes), fileId, qint64(metadataSize)};
}

bool validateMovie(HANDLE file, const Record& record, std::stop_token stop = {})
{
    if (!position(file, 0)) {
        return false;
    }
    QByteArray buffer(ioBlockBytes, Qt::Uninitialized);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (qint64 left = record.size - movieFooterBytes; left > 0;) {
        const auto count = DWORD(std::min<qint64>(left, buffer.size()));
        if (stop.stop_requested() || !readExact(file, buffer.data(), count)) {
            return false;
        }
        hash.addData(QByteArrayView(buffer.constData(), count));
        left -= count;
    }
    return hash.result() == record.checksum;
}

bool onlyMainStream(HANDLE file)
{
    alignas(FILE_STREAM_INFO) std::array<std::byte, 1024> buffer{};
    if (!GetFileInformationByHandleEx(file, FileStreamInfo, buffer.data(), DWORD(buffer.size()))) {
        return rejected("remove", "FileStreamInfo", GetLastError());
    }
    const auto* stream = reinterpret_cast<const FILE_STREAM_INFO*>(buffer.data());
    constexpr std::wstring_view mainStream = L"::$DATA";
    return (stream->NextEntryOffset == 0
        && stream->StreamNameLength == mainStream.size() * sizeof(wchar_t)
        && std::wstring_view(stream->StreamName, mainStream.size()) == mainStream)
        || rejected("remove", "streamValidation");
}

bool removeFile(HANDLE file)
{
    BY_HANDLE_FILE_INFORMATION current{};
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (!GetFileInformationByHandle(file, &current)) {
        return rejected("remove", "GetFileInformationByHandle", GetLastError());
    }
    if (current.nNumberOfLinks != 1
        || (current.dwFileAttributes & (unsafeAttributes | FILE_ATTRIBUTE_DIRECTORY))) {
        return rejected("remove", "attributesOrLinks");
    }
    return onlyMainStream(file)
        && (SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition))
            || rejected("remove", "FileDispositionInfo", GetLastError()));
}

DWORD publish(HANDLE file, HANDLE directory, const std::wstring& leaf)
{
    alignas(FILE_RENAME_INFO) std::byte buffer[sizeof(FILE_RENAME_INFO) + 68 * sizeof(wchar_t)]{};
    auto* info = ::new (buffer) FILE_RENAME_INFO{};
    info->RootDirectory = directory;
    const auto bytes = leaf.size() * sizeof(wchar_t);
    info->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(buffer + offsetof(FILE_RENAME_INFO, FileName), leaf.data(), bytes);
    IO_STATUS_BLOCK io{};
    const auto length = static_cast<ULONG>(offsetof(FILE_RENAME_INFO, FileName) + bytes);
    const auto status = NtSetInformationFile(file, &io, info, length,
                                             static_cast<FILE_INFORMATION_CLASS>(10));
    if (status < 0) {
        const auto error = RtlNtStatusToDosError(status);
        rejected("publish", "NtSetInformationFile.FileRenameInformation", error, status);
        return error;
    }
    return ERROR_SUCCESS;
}

bool preserveAccessTime(HANDLE file)
{
    const FILETIME unchanged{MAXDWORD, MAXDWORD};
    return SetFileTime(file, nullptr, &unchanged, nullptr)
        || rejected("preserveAccessTime", "SetFileTime", GetLastError());
}

void touch(HANDLE file)
{
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    if (!SetFileTime(file, nullptr, &now, nullptr)) {
        rejected("touch", "SetFileTime", GetLastError());
    }
}

class Lock {
public:
    explicit Lock(const QByteArray& rootId)
        : mutex_(keep(CreateMutexW(nullptr, FALSE,
            (L"Global\\MontazFilmow.Cache.v1." + QString::fromLatin1(rootId.toHex()).toStdWString()).c_str())))
    {
        if (mutex_) {
            const auto result = WaitForSingleObject(mutex_.get(), 100);
            locked_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
            if (!locked_) {
                rejected("lock", result == WAIT_TIMEOUT ? "WaitForSingleObject.timeout"
                                                        : "WaitForSingleObject",
                         result == WAIT_FAILED ? GetLastError() : result);
            }
        } else {
            rejected("lock", "CreateMutexW", GetLastError());
        }
    }

    ~Lock() { if (locked_) ReleaseMutex(mutex_.get()); }
    explicit operator bool() const { return locked_; }

private:
    Handle mutex_;
    bool locked_ = false;
};

} // namespace

struct CacheStore::State {
    mutable std::mutex mutex;
    Options options;
    bool disabled = false;
    std::vector<Handle> directories;
    QByteArray rootId;

    void noteError(DWORD error)
    {
        if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL || error == ERROR_DISK_QUOTA_EXCEEDED) {
            disabled = true;
            rejected("write", "disabledAfterDiskError", error);
        }
    }

    bool ready()
    {
        if (options.directory.isEmpty()) {
            return rejected("ready", "emptyDirectory");
        }
        if (directories.empty()) {
            DWORD error = ERROR_SUCCESS;
            directories = openDirectory(options.directory, error);
            noteError(error);
            BY_HANDLE_FILE_INFORMATION info{};
            if (directories.empty()) {
                return rejected("ready", "openDirectory", error);
            }
            if (GetFileInformationByHandle(directories.back().get(), &info)) {
                rootId = identity(directories.back().get(), info);
            } else {
                rejected("ready", "GetFileInformationByHandle", GetLastError());
            }
        }
        if (rootId.isEmpty()) {
            return rejected("ready", "missingRootIdentity");
        }
        return std::ranges::all_of(directories, [](const Handle& directory) {
            return ordinaryDirectory(directory.get());
        });
    }

    Handle open(const QByteArray& key, DWORD access, DWORD share, DWORD& error, const char* stage, bool movie = false)
    {
        return openChild(directories.back().get(), movie ? movieLeaf(key) : leafFor(key), access, share, FILE_OPEN,
                         FILE_NON_DIRECTORY_FILE, error, stage);
    }

    // Each registered entry carries a record bound to its directory, file
    // identity and name. Directory enumeration only locates candidate records.
    bool prune(qint64 budget, std::stop_token stop = {})
    {
        struct Candidate { QByteArray key; Record record; bool movie; };
        std::vector<Candidate> entries;
        qint64 total = 0;
        alignas(FILE_ID_BOTH_DIR_INFO) std::array<std::byte, 32768> buffer{};
        auto mode = FileIdBothDirectoryRestartInfo;
        for (;;) {
            if (stop.stop_requested()) {
                return false;
            }
            if (!GetFileInformationByHandleEx(directories.back().get(), mode, buffer.data(),
                                              static_cast<DWORD>(buffer.size()))) {
                const auto error = GetLastError();
                if (error != ERROR_NO_MORE_FILES) {
                    return rejected("prune", mode == FileIdBothDirectoryRestartInfo
                        ? "FileIdBothDirectoryRestartInfo" : "FileIdBothDirectoryInfo", error);
                }
                break;
            }
            mode = FileIdBothDirectoryInfo;
            const auto* item = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer.data());
            for (;;) {
                if (item->FileNameLength == 68 * sizeof(wchar_t)
                    && !(item->FileAttributes & (unsafeAttributes | FILE_ATTRIBUTE_DIRECTORY))) {
                    const auto name = QString::fromWCharArray(item->FileName, 68);
                    const auto key = name.left(64).toLatin1();
                    const bool movie = name.endsWith(u".mp4");
                    if ((movie || name.endsWith(u".mfc")) && validKey(key)) {
                        DWORD error;
                        const auto file = open(key, GENERIC_READ | FILE_WRITE_ATTRIBUTES, shareRead,
                                               error, "prune.openCandidate", movie);
                        if (!file && error == ERROR_SHARING_VIOLATION) {
                            // Include a busy candidate in the budget without opening it for deletion.
                            if (item->EndOfFile.QuadPart > headerBytes
                                && (movie || item->EndOfFile.QuadPart <= headerBytes + CacheStore::maxEntryBytes)) {
                                total += item->EndOfFile.QuadPart;
                            }
                        } else if (file && preserveAccessTime(file.get())) {
                            if (auto record = movie ? readMovieRecord(file.get(), rootId, key)
                                                    : readRecord(file.get(), rootId, key)) {
                                total += record->size;
                                entries.push_back({key, std::move(*record), movie});
                            }
                        }
                    }
                }
                if (!item->NextEntryOffset) {
                    break;
                }
                item = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(
                    reinterpret_cast<const std::byte*>(item) + item->NextEntryOffset);
            }
        }
        if (total <= budget) {
            return true;
        }
        std::ranges::sort(entries, {}, [](const Candidate& entry) { return entry.record.accessed; });
        for (const auto& entry : entries) {
            if (stop.stop_requested()) {
                return false;
            }
            DWORD error;
            const auto file = open(entry.key, GENERIC_READ | FILE_WRITE_ATTRIBUTES | DELETE,
                                   0, error, "prune.openForRemoval", entry.movie);
            // Validation reads must preserve LRU even if the entry cannot be removed.
            if (!file || !preserveAccessTime(file.get())) {
                continue;
            }
            const auto record = entry.movie ? readMovieRecord(file.get(), rootId, entry.key)
                                            : readRecord(file.get(), rootId, entry.key);
            if (!record) {
                continue;
            }
            if (record->fileId != entry.record.fileId || record->checksum != entry.record.checksum
                || record->size != entry.record.size) {
                rejected("prune", "candidateChanged");
                continue;
            }
            if ((entry.movie ? validateMovie(file.get(), *record, stop) : !readData(file.get(), *record).isEmpty())
                && removeFile(file.get())) {
                total -= record->size;
                if (total <= budget) {
                    return true;
                }
            }
        }
        return rejected("prune", "budgetUnmet");
    }
};

CacheStore::CacheStore(Options options) : state_(std::make_unique<State>())
{
    options.limitBytes = std::max<qint64>(0, options.limitBytes);
    state_->options = std::move(options);
}

CacheStore::~CacheStore() = default;

QByteArray CacheStore::makeKey(const std::filesystem::path& source, const QByteArray& kind,
                               quint32 version, const QByteArray& parameters)
{
    const auto file = media::checkSourceFile(source, {}, true);
    if (!file.stamp) {
        rejected("makeKey", "sourceStampUnavailable");
        return {};
    }
    const auto& stamp = *file.stamp;
    QByteArray bytes;
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_8);
    // Keep the slash form used by URL imports when hashing reopened paths.
    const auto keyPath = QDir::fromNativeSeparators(QString::fromStdWString(source.native()));
    out << keyPath << stamp.extendedId
        << quint64(stamp.volume) << quint64(stamp.fileIdLow) << quint64(stamp.fileIdHigh)
        << quint64(stamp.size) << quint64(stamp.created) << quint64(stamp.modified)
        << kind << version << parameters;
    return digest(bytes).toHex();
}

std::optional<CacheStore::Entry> CacheStore::read(const QByteArray& key)
{
    auto& state = *state_;
    const std::lock_guard guard(state.mutex);
    if (!validKey(key) || state.options.limitBytes == 0) {
        rejected("read", "keyOrLimit");
        return {};
    }
    if (!state.ready()) {
        return {};
    }
    const Lock lock(state.rootId);
    if (!lock) {
        return {};
    }
    DWORD error;
    auto file = state.open(key, GENERIC_READ | FILE_WRITE_ATTRIBUTES, shareRead, error, "read.open");
    if (!file) {
        return {};
    }
    preserveAccessTime(file.get());
    const auto record = readRecord(file.get(), state.rootId, key);
    if (!record) {
        return {};
    }
    auto data = readData(file.get(), *record);
    if (data.isEmpty()) {
        return {};
    }
    touch(file.get());
    return Entry{std::move(data), std::move(file)};
}

bool CacheStore::write(const QByteArray& key, const QByteArray& data)
{
    auto& state = *state_;
    const std::lock_guard guard(state.mutex);
    const auto size = headerBytes + data.size();
    if (!validKey(key) || data.isEmpty() || data.size() > maxEntryBytes
        || size > state.options.limitBytes) {
        return rejected("write", "keyOrSizeLimit");
    }
    if (state.disabled) {
        return rejected("write", "disabled");
    }
    if (state.options.simulateDiskFull && state.options.simulateDiskFull()) {
        state.disabled = true;
        return rejected("write", "simulateDiskFull", ERROR_DISK_FULL);
    }
    if (!state.ready()) {
        return false;
    }
    const Lock lock(state.rootId);
    if (!lock) {
        return false;
    }
    DWORD error;
    if (state.open(key, FILE_READ_ATTRIBUTES, shareRead, error, "write.probeTarget")) {
        return rejected("write", "targetExists");
    }
    if (error != ERROR_FILE_NOT_FOUND) {
        return rejected("write", "targetProbeDenied", error);
    }
    const auto directory = state.directories.back().get();
    const auto temporary = (QUuid::createUuid().toString(QUuid::WithoutBraces)
        + QStringLiteral(".partial")).toStdWString();
    const auto file = openChild(directory, temporary, GENERIC_READ | GENERIC_WRITE | DELETE,
                                0, FILE_CREATE, FILE_NON_DIRECTORY_FILE, error, "write.openTemporary");
    if (!file) {
        state.noteError(error);
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info)) {
        rejected("write", "GetFileInformationByHandle", GetLastError());
        removeFile(file.get());
        return false;
    }
    const auto fileId = identity(file.get(), info);
    if (fileId.isEmpty() || !state.prune(state.options.limitBytes - size)) {
        removeFile(file.get());
        return false;
    }
    const auto header = QByteArray(magic) + state.rootId + fileId + QByteArray::fromHex(key) + digest(data);
    DWORD count = 0;
    const auto writeAll = [&](const QByteArray& bytes, const char* stage) {
        if (!WriteFile(file.get(), bytes.constData(), DWORD(bytes.size()), &count, nullptr)) {
            const auto writeError = GetLastError();
            state.noteError(writeError);
            return rejected(stage, "WriteFile", writeError);
        }
        if (count != bytes.size()) {
            state.disabled = true;
            return rejected(stage, "shortWrite");
        }
        return true;
    };
    if (writeAll(header, "write.header") && writeAll(data, "write.payload")) {
        touch(file.get());
        if (FlushFileBuffers(file.get())) {
            const auto result = publish(file.get(), directory, leafFor(key));
            if (result == ERROR_SUCCESS) {
                return true;
            }
            state.noteError(result);
        } else {
            const auto flushError = GetLastError();
            rejected("publish", "FlushFileBuffers", flushError);
            state.noteError(flushError);
        }
    }
    removeFile(file.get());
    return false;
}

std::optional<CacheStore::Movie> CacheStore::readMovie(const QByteArray& key, std::stop_token stop)
{
    auto& state = *state_;
    std::shared_ptr<std::vector<Handle>> lease;
    std::filesystem::path path;
    QByteArray rootId;
    {
        const std::lock_guard guard(state.mutex);
        if (!validKey(key) || !state.options.limitBytes || !state.ready() || stop.stop_requested()) {
            return {};
        }
        const Lock lock(state.rootId);
        if (!lock) {
            return {};
        }
        DWORD error;
        auto file = state.open(key, GENERIC_READ | FILE_WRITE_ATTRIBUTES, shareRead, error,
                               "readMovie.open", true);
        if (!file) {
            return {};
        }
        path = std::filesystem::path(state.options.directory.toStdWString()) / movieLeaf(key);
        rootId = state.rootId;
        lease = std::make_shared<std::vector<Handle>>(state.directories);
        lease->push_back(std::move(file));
    }
    const auto file = lease->back().get();
    preserveAccessTime(file);
    const auto record = readMovieRecord(file, rootId, key);
    if (!record || !validateMovie(file, *record, stop)
        || !position(file, record->size - movieFooterBytes - record->metadataSize)
        || record->metadataSize > (std::numeric_limits<qsizetype>::max)()) {
        return {};
    }
    QByteArray metadata(qsizetype(record->metadataSize), Qt::Uninitialized);
    for (qint64 offset = 0; offset < metadata.size();) {
        const auto count = DWORD(std::min<qint64>(ioBlockBytes, metadata.size() - offset));
        if (stop.stop_requested() || !readExact(file, metadata.data() + offset, count)) {
            return {};
        }
        offset += count;
    }
    touch(file);
    return Movie{std::move(path), std::move(metadata), std::move(lease)};
}

std::unique_ptr<exporting::OutputTransaction> CacheStore::beginMovie(
    const QByteArray& key, const std::filesystem::path& source)
{
    auto& state = *state_;
    const std::lock_guard guard(state.mutex);
    if (!validKey(key) || state.disabled || state.options.limitBytes <= movieFooterBytes
        || !state.ready()) {
        throw std::runtime_error("Pamięć podręczna kopii roboczych jest niedostępna.");
    }
    if (state.options.simulateDiskFull && state.options.simulateDiskFull()) {
        state.noteError(ERROR_DISK_FULL);
        throw std::runtime_error("Brak miejsca na kopię roboczą.");
    }
    const auto target = std::filesystem::path(state.options.directory.toStdWString()) / movieLeaf(key);
    return std::make_unique<exporting::OutputTransaction>(target, std::span(&source, 1),
        exporting::OutputOptions{.maxFileBytes = quint64(state.options.limitBytes)});
}

void CacheStore::sealMovie(exporting::OutputTransaction& output, const QByteArray& key,
                           const QByteArray& metadata, std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano tworzenie kopii roboczej.");
    }
    QByteArray rootId;
    {
        const std::lock_guard guard(state_->mutex);
        rootId = state_->rootId;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const auto handle = output.nativeFile();
    if (!GetFileInformationByHandle(handle, &info)) {
        throw exporting::OutputError("Odczyt tożsamości kopii roboczej", GetLastError());
    }
    const auto fileId = identity(handle, info);
    if (fileId.isEmpty() || rootId.isEmpty()) {
        throw std::runtime_error("Brak tożsamości pliku kopii roboczej.");
    }
    const auto bytesOf = [](const QByteArray& bytes) {
        return std::as_bytes(std::span(bytes.constData(), size_t(bytes.size())));
    };
    // Jedna zmiana nazwy zatwierdza obraz i mapę. Demukser MP4 pomija blok free.
    QByteArray box(boxHeaderBytes, Qt::Uninitialized);
    qToBigEndian<quint32>(1, box.data());
    std::memcpy(box.data() + 4, "free", 4);
    qToBigEndian<quint64>(boxHeaderBytes + quint64(metadata.size()) + movieFooterBytes, box.data() + 8);
    const auto movieSize = output.size();
    static_cast<void>(output.seek(movieSize, exporting::SeekOrigin::Begin));
    output.write(bytesOf(box));
    auto remaining = bytesOf(metadata);
    while (!remaining.empty()) {
        if (stop.stop_requested()) {
            throw std::runtime_error("Anulowano tworzenie kopii roboczej.");
        }
        const auto count = std::min<std::size_t>(remaining.size(), ioBlockBytes);
        output.write(remaining.first(count));
        remaining = remaining.subspan(count);
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer(ioBlockBytes, Qt::Uninitialized);
    const auto size = output.size();
    for (qint64 offset = 0; offset < size;) {
        if (stop.stop_requested()) {
            throw std::runtime_error("Anulowano tworzenie kopii roboczej.");
        }
        const auto count = size_t(std::min<qint64>(buffer.size(), size - offset));
        output.readWritten(offset, std::as_writable_bytes(std::span(buffer.data(), count)));
        hash.addData(QByteArrayView(buffer.constData(), qsizetype(count)));
        offset += count;
    }
    QByteArray footer = QByteArray(movieMagic) + rootId + fileId + QByteArray::fromHex(key) + hash.result();
    footer.resize(movieFooterBytes);
    qToBigEndian<quint64>(quint64(metadata.size()), footer.data() + headerBytes);
    static_cast<void>(output.seek(size, exporting::SeekOrigin::Begin));
    output.write(bytesOf(footer));
}

CacheStore::Movie CacheStore::publishMovie(exporting::OutputTransaction& output, const QByteArray& key,
    QByteArray metadata, std::stop_token stop, const std::function<bool()>& sourceUnchanged)
{
    auto& state = *state_;
    const std::lock_guard guard(state.mutex);
    const Lock lock(state.rootId);
    if (!lock || !state.ready() || stop.stop_requested() || !sourceUnchanged()) {
        throw std::runtime_error("Przerwano zapis kopii roboczej lub źródło uległo zmianie.");
    }
    DWORD error;
    if (state.open(key, FILE_READ_ATTRIBUTES, shareRead, error, "publishMovie.probe", true)
        || error != ERROR_FILE_NOT_FOUND) {
        throw std::runtime_error("Miejsce zapisu kopii roboczej jest zajęte.");
    }
    const auto size = output.size();
    if (size > state.options.limitBytes || !state.prune(state.options.limitBytes - size, stop)) {
        if (stop.stop_requested()) {
            throw std::runtime_error("Anulowano tworzenie kopii roboczej.");
        }
        throw std::runtime_error("Brak miejsca w pamięci podręcznej na kopię roboczą.");
    }
    auto path = output.targetPath();
    auto lease = std::make_shared<std::vector<Handle>>(state.directories);
    lease->reserve(lease->size() + 1);
    if (stop.stop_requested() || !sourceUnchanged()) {
        throw std::runtime_error("Przerwano zapis kopii roboczej lub źródło uległo zmianie.");
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(output.nativeFile(), &info)) {
        throw exporting::OutputError("Odczyt tożsamości zweryfikowanej kopii", GetLastError());
    }
    const auto expected = identity(output.nativeFile(), info);
    if (expected.isEmpty() || stop.stop_requested()) {
        throw std::runtime_error("Przerwano zapis zweryfikowanej kopii roboczej.");
    }
    output.commit();
    auto file = state.open(key, GENERIC_READ | FILE_WRITE_ATTRIBUTES, shareRead, error,
                           "publishMovie.lease", true);
    const auto record = file ? readMovieRecord(file.get(), state.rootId, key) : std::nullopt;
    if (!record || record->fileId != expected) {
        throw std::runtime_error("Nie można zabezpieczyć opublikowanej kopii roboczej.");
    }
    touch(file.get());
    lease->push_back(std::move(file));
    return Movie{std::move(path), std::move(metadata), std::move(lease)};
}

void CacheStore::setLimitBytes(qint64 bytes)
{
    auto& state = *state_;
    const std::lock_guard guard(state.mutex);
    state.options.limitBytes = std::max<qint64>(0, bytes);
    if (state.ready()) {
        const Lock lock(state.rootId);
        if (lock) {
            state.prune(state.options.limitBytes);
        }
    }
}

bool CacheStore::writeDisabled() const
{
    const std::lock_guard guard(state_->mutex);
    return state_->disabled;
}

} // namespace montaz::cache
