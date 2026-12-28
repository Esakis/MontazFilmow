#include "export/OutputTransaction.h"

#include <Windows.h>
#include <objbase.h>
#include <winternl.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <new>
#include <string_view>
#include <utility>
#include <vector>

// Deklaracja WDK. Win32 FileRenameInfo opisuje nazwę docelową bez
// uchwytu katalogu, a tu potrzebna jest operacja względem otwartego katalogu.
extern "C" NTSTATUS NTAPI NtSetInformationFile(
    HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);

namespace montaz::exporting {
namespace {

namespace fs = std::filesystem;

constexpr DWORD shareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr auto renameInformation = static_cast<FILE_INFORMATION_CLASS>(10); // FileRenameInformation
constexpr std::size_t guidLength = 38;
constexpr std::wstring_view partialSuffix = L".partial.mp4";

class Handle {
public:
    explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~Handle() { reset(); }
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept
    {
        reset();
        value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] explicit operator bool() const noexcept { return value_ != INVALID_HANDLE_VALUE; }
    void reset() noexcept
    {
        if (*this) {
            CloseHandle(std::exchange(value_, INVALID_HANDLE_VALUE));
        }
    }

private:
    HANDLE value_;
};

struct OpenResult {
    Handle handle;
    DWORD error;
};

OpenResult openChild(HANDLE directory, std::wstring_view name, ACCESS_MASK access,
                     ULONG share, ULONG disposition, ULONG options)
{
    const auto bytes = static_cast<USHORT>(name.size() * sizeof(wchar_t));
    UNICODE_STRING leaf{bytes, bytes, const_cast<wchar_t*>(name.data())};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &leaf, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
                               directory, nullptr);
    IO_STATUS_BLOCK io{};
    HANDLE handle = INVALID_HANDLE_VALUE;
    const NTSTATUS status = NtCreateFile(&handle, access | SYNCHRONIZE, &attributes, &io,
        nullptr, FILE_ATTRIBUTE_NORMAL, share, disposition,
        options | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    if (status < 0) {
        return {Handle{}, RtlNtStatusToDosError(status)};
    }
    return {Handle{handle}, ERROR_SUCCESS};
}

bool sameName(std::wstring_view first, std::wstring_view second)
{
    return CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(),
                                static_cast<int>(second.size()), TRUE) == CSTR_EQUAL;
}

bool reservedDevice(std::wstring_view component)
{
    auto stem = component.substr(0, component.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') {
        stem.remove_suffix(1);
    }
    for (const auto name : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"}) {
        if (sameName(stem, name)) {
            return true;
        }
    }
    return stem.size() == 4 && (sameName(stem.substr(0, 3), L"COM")
                               || sameName(stem.substr(0, 3), L"LPT"))
        && std::wstring_view(L"0123456789¹²³").find(stem.back()) != std::wstring_view::npos;
}

bool isDriveLetter(wchar_t letter)
{
    return (letter >= L'a' && letter <= L'z') || (letter >= L'A' && letter <= L'Z');
}

fs::path checkedPath(const fs::path& input)
{
    auto path = input.native();
    std::ranges::replace(path, L'/', L'\\');
    const bool absolute = path.size() >= 3 && isDriveLetter(path[0])
        && path[1] == L':' && path[2] == L'\\';
    if (path.empty() || path.back() == L'\\' || path.front() == L'\\'
        || path.size() >= 32767 || path.find(L'\0') != std::wstring::npos
        || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
                                static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr)) {
        throw OutputError("Wskaż poprawną ścieżkę pliku na lokalnym dysku.");
    }

    std::wstring_view remaining(path);
    remaining.remove_prefix(absolute ? 3 : 0);
    while (!remaining.empty()) {
        const auto separator = remaining.find(L'\\');
        const auto element = remaining.substr(0, separator);
        if (element.empty() || element.size() > 255 || element.back() == L'.'
            || element.back() == L' ' || element.find_first_of(L"<>:\"|?*") != element.npos
            || std::ranges::any_of(element, [](wchar_t ch) { return ch < 32; })
            || reservedDevice(element)) {
            throw OutputError("Ścieżka zawiera niedozwoloną nazwę. Wskaż zwykły plik lokalny.");
        }
        if (separator == remaining.npos) {
            break;
        }
        remaining.remove_prefix(separator + 1);
    }
    if (absolute) {
        return fs::path(path);
    }
    std::error_code error;
    auto cwd = fs::current_path(error);
    if (error) {
        throw OutputError("Nie można ustalić katalogu bieżącego. Podaj pełną ścieżkę pliku.");
    }
    return checkedPath(cwd / fs::path(path));
}

DWORD attributesOf(HANDLE handle)
{
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info))) {
        throw OutputError("Nie można sprawdzić typu pliku lub katalogu.", GetLastError());
    }
    return info.FileAttributes;
}

void checkOrdinary(DWORD attributes)
{
    if (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
        throw OutputError("Ścieżka prowadzi przez dowiązanie, punkt montowania lub urządzenie.");
    }
}

bool missingPath(DWORD error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

std::vector<Handle> openParents(const fs::path& path, bool allowMissing = false)
{
    const auto root = path.root_path();
    const UINT drive = GetDriveTypeW(root.c_str());
    if (allowMissing && drive == DRIVE_NO_ROOT_DIR) {
        return {};
    }
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK) {
        throw OutputError("Wskaż plik na lokalnym dysku.");
    }
    constexpr DWORD directoryShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
    constexpr DWORD directoryAccess = FILE_TRAVERSE | FILE_READ_ATTRIBUTES;
    Handle handle(CreateFileW(root.c_str(), directoryAccess, directoryShare, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!handle) {
        const auto error = GetLastError();
        if (allowMissing && missingPath(error)) {
            return {};
        }
        throw OutputError("Nie można otworzyć katalogu głównego dysku.", error);
    }
    checkOrdinary(attributesOf(handle.get()));
    std::vector<Handle> parents;
    parents.push_back(std::move(handle));
    const auto relative = path.parent_path().relative_path();
    for (const auto& element : relative) {
        auto entry = openChild(parents.back().get(), element.native(), directoryAccess,
                               directoryShare, FILE_OPEN, FILE_DIRECTORY_FILE);
        if (!entry.handle) {
            if (allowMissing && missingPath(entry.error)) {
                return {};
            }
            throw OutputError("Nie można bezpiecznie otworzyć katalogu pliku.", entry.error);
        }
        checkOrdinary(attributesOf(entry.handle.get()));
        parents.push_back(std::move(entry.handle));
    }
    return parents;
}

Handle openExisting(HANDLE parent, std::wstring_view name)
{
    auto entry = openChild(parent, name, FILE_READ_ATTRIBUTES, shareAll, FILE_OPEN, 0);
    if (!entry.handle && entry.error != ERROR_FILE_NOT_FOUND) {
        throw OutputError("Nie można bezpiecznie sprawdzić wskazanej nazwy pliku.", entry.error);
    }
    return std::move(entry.handle);
}

FILE_ID_INFO identityOf(HANDLE handle)
{
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof(info))) {
        throw OutputError("Nie można ustalić tożsamości pliku lub katalogu.", GetLastError());
    }
    return info;
}

bool sameIdentity(const FILE_ID_INFO& first, const FILE_ID_INFO& second)
{
    return first.VolumeSerialNumber == second.VolumeSerialNumber
        && std::memcmp(first.FileId.Identifier, second.FileId.Identifier,
                       sizeof(first.FileId.Identifier)) == 0;
}

fs::path visibleParent(HANDLE parent)
{
    // Odczyt w AvSupport używa ścieżki DOS na lokalnym dysku.
    constexpr std::wstring_view prefix = L"\\\\?\\";
    wchar_t buffer[MAX_PATH + prefix.size()]{};
    const DWORD length = GetFinalPathNameByHandleW(parent, buffer,
        static_cast<DWORD>(std::size(buffer)), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length) {
        throw OutputError("Nie można ustalić ścieżki katalogu eksportu.", GetLastError());
    }
    if (length >= std::size(buffer)) {
        throw OutputError("Ścieżka katalogu jest za długa. Wybierz krótszą ścieżkę eksportu.");
    }
    const std::wstring_view path(buffer, length);
    if (!path.starts_with(prefix) || path.size() < prefix.size() + 3
        || !isDriveLetter(path[prefix.size()]) || path[prefix.size() + 1] != L':'
        || path[prefix.size() + 2] != L'\\') {
        throw OutputError("Katalog eksportu musi mieć ścieżkę z literą lokalnego dysku.");
    }
    return fs::path(path.substr(prefix.size()));
}

std::vector<std::wstring> checkAvailableName(HANDLE parent, std::wstring_view leaf,
    std::span<const fs::path> protectedPaths, bool allowMissingProtectedParents,
    bool requireVacant = true)
{
    if (requireVacant && (attributesOf(parent) & FILE_ATTRIBUTE_READONLY)) {
        throw OutputError("Katalog eksportu jest tylko do odczytu. Wybierz inny katalog.");
    }
    const auto parentId = identityOf(parent);
    auto existing = openExisting(parent, leaf);
    const auto existingId = existing ? std::optional{identityOf(existing.get())} : std::nullopt;
    std::vector<std::wstring> protectedLeaves;
    for (const auto& path : protectedPaths) {
        const auto protectedPath = checkedPath(path);
        const auto protectedLeaf = protectedPath.filename().native();
        const auto directories = openParents(protectedPath, allowMissingProtectedParents);
        if (directories.empty()) {
            continue;
        }
        const HANDLE protectedParent = directories.back().get();
        if (sameIdentity(parentId, identityOf(protectedParent))) {
            if (sameName(leaf, protectedLeaf)) {
                throw OutputError(requireVacant
                    ? "Cel wskazuje chroniony plik źródła lub projektu. Wybierz inną nazwę."
                    : "Ścieżki wskazują tę samą nazwę pliku. Wybierz inną nazwę.");
            }
            protectedLeaves.push_back(protectedLeaf);
        }
        if (auto entry = openExisting(protectedParent, protectedLeaf)) {
            const DWORD attributes = attributesOf(entry.get());
            checkOrdinary(attributes);
            if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
                throw OutputError("Ścieżka chronionego pliku wskazuje katalog.");
            }
            if (existingId && sameIdentity(*existingId, identityOf(entry.get()))) {
                throw OutputError("Cel jest aliasem chronionego pliku. Wybierz inną nazwę.");
            }
        }
    }
    if (existing && requireVacant) {
        throw OutputError("Nazwa pliku wynikowego jest już zajęta. Wybierz inną nazwę.");
    }
    return protectedLeaves;
}

std::wstring uniqueLeaf()
{
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) {
        throw OutputError("Nie można wygenerować unikatowej nazwy pliku tymczasowego.");
    }
    wchar_t buffer[guidLength + 1]{};
    if (!StringFromGUID2(id, buffer, static_cast<int>(std::size(buffer)))) {
        throw OutputError("Nie można przygotować nazwy pliku tymczasowego.");
    }
    return std::wstring(buffer, guidLength).append(partialSuffix);
}

DWORD renameWithoutReplacing(HANDLE file, HANDLE parent, std::wstring_view leaf)
{
    // Nazwa ma najwyżej 255 jednostek UTF-16. Tablica zapewnia wyrównanie
    // struktury i miejsce na jej pole o zmiennej długości.
    alignas(FILE_RENAME_INFO) std::byte buffer[sizeof(FILE_RENAME_INFO) + 255 * sizeof(wchar_t)]{};
    auto* info = ::new (buffer) FILE_RENAME_INFO{};
    const auto bytes = static_cast<DWORD>(leaf.size() * sizeof(wchar_t));
    info->ReplaceIfExists = FALSE;
    info->RootDirectory = parent;
    info->FileNameLength = bytes;
    std::memcpy(buffer + offsetof(FILE_RENAME_INFO, FileName), leaf.data(), bytes);
    IO_STATUS_BLOCK io{};
    const auto length = static_cast<ULONG>(std::max(
        sizeof(FILE_RENAME_INFO), offsetof(FILE_RENAME_INFO, FileName) + bytes));
    const NTSTATUS status = NtSetInformationFile(file, &io, info, length, renameInformation);
    return status < 0 ? RtlNtStatusToDosError(status) : ERROR_SUCCESS;
}

bool nameConflict(DWORD code)
{
    return code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS;
}

} // namespace

struct OutputTransaction::Impl {
    enum class State { Writing, Closed, Verifying, Verified, Failed, Committed, RolledBack };

    explicit Impl(OutputOptions settings) : options(settings) {}
    ~Impl() { discard(); }

    fs::path target;
    fs::path partial;
    std::wstring targetLeaf;
    std::vector<Handle> parents;
    Handle file;
    Handle writer;
    Handle reader;
    OutputOptions options;
    State state = State::Writing;
    std::int64_t flushedSize = 0;

    [[nodiscard]] HANDLE parent() const noexcept { return parents.back().get(); }

    void require(State expected, const char* message) const
    {
        if (state != expected) {
            throw OutputError(message);
        }
    }

    DWORD discard() noexcept
    {
        if (!file) {
            return ERROR_SUCCESS;
        }
        state = State::Failed;
        reader.reset();
        writer.reset();
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file.get(), &info)) {
            return GetLastError();
        }
        if (info.nNumberOfLinks != 1
            || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
            return ERROR_INVALID_DATA;
        }
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (!SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition,
                                        sizeof(disposition))) {
            return GetLastError();
        }
        file.reset();
        parents.clear();
        state = State::RolledBack;
        return ERROR_SUCCESS;
    }

    [[noreturn]] void fail(const char* operation, DWORD error = ERROR_SUCCESS)
    {
        if (const DWORD cleanup = discard(); cleanup != ERROR_SUCCESS) {
            throw OutputError(std::string(OutputError(operation, error).what())
                + " Nie można posprzątać pliku tymczasowego.", cleanup);
        }
        throw OutputError(operation, error);
    }

    void checkClosedFile()
    {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file.get(), &info)) {
            throw OutputError("Utracono dostęp do pliku tymczasowego.", GetLastError());
        }
        checkOrdinary(info.dwFileAttributes);
        const auto bytes = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32)
            | info.nFileSizeLow;
        if (info.nNumberOfLinks != 1 || bytes != static_cast<std::uint64_t>(flushedSize)) {
            throw OutputError("Plik tymczasowy zmienił się po zakończeniu zapisu.");
        }

        Handle visible(CreateFileW(partial.c_str(), FILE_READ_ATTRIBUTES, shareAll, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!visible) {
            throw OutputError("Nie można ponownie otworzyć pliku tymczasowego.", GetLastError());
        }
        if (!sameIdentity(identityOf(file.get()), identityOf(visible.get()))) {
            throw OutputError("Ścieżka pliku tymczasowego wskazuje inny plik.");
        }
    }
};

OutputError::OutputError(const std::string& operation, unsigned long windowsCode)
    : std::runtime_error(windowsCode == ERROR_SUCCESS ? operation
          : operation + " (kod Windows " + std::to_string(windowsCode) + ")"),
      windowsCode_(windowsCode)
{
}

OutputTransaction::OutputTransaction(const fs::path& target,
                                     std::span<const fs::path> protectedPaths,
                                     OutputOptions options)
    : impl_(std::make_unique<Impl>(options))
{
    const auto absolute = checkedPath(target);
    impl_->targetLeaf = absolute.filename().native();
    const auto& leaf = impl_->targetLeaf;
    impl_->parents = openParents(absolute);
    const HANDLE parent = impl_->parent();
    const auto protectedLeaves = checkAvailableName(parent, leaf, protectedPaths,
                                                     options.allowMissingProtectedParents);

    const auto directory = visibleParent(parent);
    impl_->target = checkedPath(directory / leaf);
    for (int attempt = 0; attempt < 16; ++attempt) {
        const auto candidate = uniqueLeaf();
        if (sameName(candidate, leaf)
            || std::ranges::any_of(protectedLeaves, [&](const auto& name) {
                return sameName(candidate, name);
            })) {
            continue;
        }
        impl_->partial = checkedPath(directory / candidate);
        if (impl_->partial.native().size() >= MAX_PATH || impl_->target.native().size() >= MAX_PATH) {
            throw OutputError("Ścieżka eksportu jest za długa. Wybierz krótszą ścieżkę.");
        }
        // FILE_CREATE otwiera do zapisu wyłącznie nowy obiekt. Uchwyt blokuje
        // kolejne otwarcia do zmiany treści i usuwania przez cały czas transakcji.
        auto created = openChild(parent, candidate, GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE,
                                 FILE_SHARE_READ, FILE_CREATE, FILE_NON_DIRECTORY_FILE);
        if (created.handle) {
            impl_->file = std::move(created.handle);
            HANDLE owner = INVALID_HANDLE_VALUE;
            const HANDLE process = GetCurrentProcess();
            if (!DuplicateHandle(process, impl_->file.get(), process, &owner,
                                 DELETE | FILE_READ_ATTRIBUTES | SYNCHRONIZE, FALSE, 0)) {
                impl_->fail("Nie można zachować uchwytu własności pliku tymczasowego.", GetLastError());
            }
            // Oba uchwyty wskazują ten sam obiekt Windows i tę samą
            // rezerwację trybu współdzielenia. Uchwyt własności ma ograniczone prawa.
            impl_->writer = std::move(impl_->file);
            impl_->file = Handle{owner};
            return;
        }
        if (!nameConflict(created.error)) {
            throw OutputError("Nie można utworzyć pliku tymczasowego. Sprawdź dostęp do katalogu "
                              "eksportu i wolne miejsce.", created.error);
        }
    }
    throw OutputError("Nie można znaleźć wolnej nazwy pliku tymczasowego.");
}

OutputTransaction::~OutputTransaction() = default;

fs::path OutputTransaction::checkTarget(const fs::path& target,
    std::span<const fs::path> protectedPaths, bool allowMissingProtectedParents)
{
    const auto absolute = checkedPath(target);
    const auto directories = openParents(absolute);
    const auto parent = directories.back().get();
    checkAvailableName(parent, absolute.filename().native(), protectedPaths, allowMissingProtectedParents);
    const auto leaf = absolute.filename();
    const auto path = checkedPath(visibleParent(parent) / leaf);
    const auto directoryLength = path.native().size() - leaf.native().size();
    if (path.native().size() >= MAX_PATH || directoryLength + guidLength + partialSuffix.size() >= MAX_PATH) {
        throw OutputError("Ścieżka eksportu jest za długa. Wybierz krótszą ścieżkę.");
    }
    return path;
}

void OutputTransaction::checkProtection(const fs::path& target, std::span<const fs::path> protectedPaths)
{
    if (protectedPaths.empty()) {
        return;
    }
    const auto absolute = checkedPath(target);
    const auto directories = openParents(absolute, true);
    if (!directories.empty()) {
        checkAvailableName(directories.back().get(), absolute.filename().native(), protectedPaths, true, false);
    }
}

const fs::path& OutputTransaction::targetPath() const noexcept { return impl_->target; }
const fs::path& OutputTransaction::partialPath() const noexcept { return impl_->partial; }

void* OutputTransaction::nativeFile() const noexcept
{
    return impl_->file.get();
}

void OutputTransaction::write(std::span<const std::byte> bytes)
{
    impl_->require(Impl::State::Writing, "Zapis pliku tymczasowego został zakończony.");
    if (const auto limit = impl_->options.maxFileBytes) {
        const auto offset = static_cast<std::uint64_t>(seek(0, SeekOrigin::Current));
        if (offset > *limit || bytes.size() > *limit - offset) {
            impl_->fail("Plik przekracza limit rozmiaru pamięci podręcznej.");
        }
    }
    auto& budget = impl_->options.failAfterBytes;
    while (!bytes.empty()) {
        auto count = static_cast<DWORD>(std::min<std::size_t>(
            bytes.size(), std::numeric_limits<DWORD>::max()));
        if (budget) {
            count = static_cast<DWORD>(std::min<std::uint64_t>(count, *budget));
            if (!count) {
                impl_->fail("Symulowany błąd zapisu pliku tymczasowego.", ERROR_DISK_FULL);
            }
        }
        DWORD written = 0;
        if (!WriteFile(impl_->writer.get(), bytes.data(), count, &written, nullptr)) {
            impl_->fail("Nie można zapisać pliku tymczasowego.", GetLastError());
        }
        if (written != count) {
            impl_->fail("Nie zapisano wszystkich danych pliku tymczasowego.", ERROR_WRITE_FAULT);
        }
        if (budget) {
            *budget -= written;
        }
        bytes = bytes.subspan(written);
    }
}

void OutputTransaction::readWritten(std::int64_t offset, std::span<std::byte> bytes)
{
    impl_->require(Impl::State::Writing, "Zapis pliku tymczasowego został zakończony.");
    const auto count = static_cast<DWORD>(bytes.size());
    if (offset < 0 || bytes.size() != count) {
        throw OutputError("Nieprawidłowy zakres odczytu metadanych MP4.");
    }
    if (!impl_->reader) {
        impl_->reader = Handle{ReOpenFile(impl_->writer.get(), GENERIC_READ, shareAll, 0)};
        if (!impl_->reader) {
            impl_->fail("Nie można otworzyć metadanych pliku tymczasowego.", GetLastError());
        }
    }
    LARGE_INTEGER position{};
    position.QuadPart = offset;
    if (!SetFilePointerEx(impl_->reader.get(), position, nullptr, FILE_BEGIN)) {
        impl_->fail("Nie można ustawić pozycji odczytu metadanych MP4.", GetLastError());
    }
    DWORD read = 0;
    if (!ReadFile(impl_->reader.get(), bytes.data(), count, &read, nullptr)) {
        impl_->fail("Nie można odczytać metadanych pliku tymczasowego.", GetLastError());
    }
    if (read != count) {
        impl_->fail("Metadane pliku tymczasowego są niepełne.", ERROR_HANDLE_EOF);
    }
}

std::int64_t OutputTransaction::seek(std::int64_t offset, SeekOrigin origin)
{
    impl_->require(Impl::State::Writing, "Nie można zmieniać pozycji po zakończeniu zapisu.");
    DWORD method;
    switch (origin) {
    case SeekOrigin::Begin:
        if (offset < 0) {
            throw OutputError("Pozycja zapisu nie może być ujemna.");
        }
        method = FILE_BEGIN;
        break;
    case SeekOrigin::Current:
        method = FILE_CURRENT;
        break;
    case SeekOrigin::End:
        method = FILE_END;
        break;
    default:
        throw OutputError("Nieznany punkt odniesienia pozycji zapisu.");
    }
    LARGE_INTEGER distance{}, position{};
    distance.QuadPart = offset;
    if (!SetFilePointerEx(impl_->writer.get(), distance, &position, method)) {
        throw OutputError("Nie można ustawić pozycji zapisu.", GetLastError());
    }
    return position.QuadPart;
}

std::int64_t OutputTransaction::size()
{
    if (!impl_->file || impl_->state == Impl::State::Failed) {
        throw OutputError("Plik tymczasowy jest niedostępny.");
    }
    LARGE_INTEGER bytes{};
    if (!GetFileSizeEx(impl_->file.get(), &bytes)) {
        throw OutputError("Nie można odczytać rozmiaru pliku tymczasowego.", GetLastError());
    }
    return bytes.QuadPart;
}

void OutputTransaction::closeForVerification()
{
    impl_->require(Impl::State::Writing, "Zapis pliku tymczasowego został już zakończony.");
    if (impl_->options.failFlush) {
        impl_->fail("Symulowany błąd opróżniania zapisu pliku tymczasowego.", ERROR_WRITE_FAULT);
    }
    if (!FlushFileBuffers(impl_->writer.get())) {
        impl_->fail("Nie można opróżnić zapisu pliku tymczasowego.", GetLastError());
    }
    LARGE_INTEGER bytes{};
    if (!GetFileSizeEx(impl_->writer.get(), &bytes)) {
        impl_->fail("Nie można sprawdzić rozmiaru po zakończeniu zapisu.", GetLastError());
    }
    if (bytes.QuadPart == 0) {
        impl_->fail("Plik tymczasowy jest pusty.");
    }
    impl_->flushedSize = bytes.QuadPart;
    impl_->reader.reset();
    impl_->writer.reset();
    impl_->state = Impl::State::Closed;
}

void OutputTransaction::verify(const Verifier& verifier)
{
    impl_->require(Impl::State::Closed, "Weryfikacja wymaga zakończenia zapisu pliku tymczasowego.");
    impl_->state = Impl::State::Verifying;
    try {
        impl_->checkClosedFile();
        if (!verifier || !verifier(impl_->partial)) {
            throw OutputError("Weryfikacja pliku wynikowego nie powiodła się.");
        }
        impl_->checkClosedFile();
    } catch (...) {
        if (const DWORD cleanup = impl_->discard(); cleanup != ERROR_SUCCESS) {
            std::throw_with_nested(OutputError("Nie można posprzątać pliku tymczasowego po "
                                               "nieudanej weryfikacji.", cleanup));
        }
        throw;
    }
    impl_->state = Impl::State::Verified;
}

void OutputTransaction::verifyBytes(std::span<const std::byte> bytes, std::stop_token stop)
{
    verify([&](const fs::path& path) {
        Handle reader(CreateFileW(path.c_str(), GENERIC_READ, shareAll, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!reader) {
            throw OutputError("Nie można otworzyć pliku tymczasowego do odczytu.", GetLastError());
        }
        if (!sameIdentity(identityOf(reader.get()), identityOf(impl_->file.get()))
            || bytes.size() != static_cast<std::uint64_t>(impl_->flushedSize)) {
            return false;
        }
        std::byte buffer[64 * 1024];
        while (!bytes.empty()) {
            if (stop.stop_requested()) {
                throw std::runtime_error("Anulowano weryfikację pliku wynikowego.");
            }
            const auto count = static_cast<DWORD>(std::min(bytes.size(), sizeof(buffer)));
            DWORD read = 0;
            if (!ReadFile(reader.get(), buffer, count, &read, nullptr)) {
                throw OutputError("Nie można sprawdzić zawartości pliku tymczasowego.", GetLastError());
            }
            if (read != count || std::memcmp(buffer, bytes.data(), count) != 0) {
                return false;
            }
            bytes = bytes.subspan(count);
        }
        return true;
    });
}

void OutputTransaction::publish()
{
    impl_->require(Impl::State::Verified, "Zatwierdzenie wymaga udanej weryfikacji pliku.");
    try {
        impl_->checkClosedFile();
    } catch (...) {
        if (const DWORD cleanup = impl_->discard(); cleanup != ERROR_SUCCESS) {
            std::throw_with_nested(OutputError("Nie można posprzątać pliku tymczasowego przed "
                                               "zatwierdzeniem.", cleanup));
        }
        throw;
    }
    const DWORD error = renameWithoutReplacing(impl_->file.get(), impl_->parent(), impl_->targetLeaf);
    if (nameConflict(error)) {
        impl_->fail("Nazwa pliku wynikowego została zajęta podczas eksportu. Wybierz inną nazwę.",
                    error);
    }
    if (error != ERROR_SUCCESS) {
        impl_->fail("Nie można zatwierdzić pliku wynikowego. Sprawdź dostęp do katalogu "
                    "lub wybierz inną nazwę.", error);
    }
}

void OutputTransaction::releasePublished() noexcept
{
    impl_->state = Impl::State::Committed;
    impl_->file.reset();
    impl_->parents.clear();
}

void OutputTransaction::commit()
{
    publish();
    releasePublished();
}

void OutputTransaction::commitWith(OutputTransaction& companion)
{
    if (&companion == this) {
        throw OutputError("Eksport wymaga dwóch różnych plików wynikowych.");
    }
    impl_->require(Impl::State::Verified, "Zatwierdzenie wymaga udanej weryfikacji filmu.");
    companion.publish();
    try {
        publish();
    } catch (...) {
        if (const auto cleanup = companion.impl_->discard(); cleanup != ERROR_SUCCESS) {
            std::throw_with_nested(OutputError("Nie można wycofać pliku napisów po błędzie zapisu filmu.",
                                               cleanup));
        }
        throw;
    }
    releasePublished();
    companion.releasePublished();
}

void OutputTransaction::rollback()
{
    if (impl_->state == Impl::State::Verifying) {
        throw OutputError("Zakończ weryfikację przed wycofaniem eksportu.");
    }
    if (const DWORD error = impl_->discard(); error != ERROR_SUCCESS) {
        throw OutputError("Nie można posprzątać pliku tymczasowego.", error);
    }
}

} // namespace montaz::exporting
