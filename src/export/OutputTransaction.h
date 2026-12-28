#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>

namespace montaz::cache { class CacheStore; }

namespace montaz::exporting {

class OutputError : public std::runtime_error {
public:
    OutputError(const std::string& operation, unsigned long windowsCode = 0);
    [[nodiscard]] unsigned long windowsCode() const noexcept { return windowsCode_; }

private:
    unsigned long windowsCode_;
};

struct OutputOptions {
    // Limit łącznej liczby zapisanych bajtów, także po zmianie pozycji.
    // Zapis przekraczający limit zapisuje dostępny prefiks i zgłasza błąd.
    std::optional<std::uint64_t> failAfterBytes;
    bool failFlush = false;
    std::optional<std::uint64_t> maxFileBytes;
    // Brakujący katalog ścieżki chronionej nie może być katalogiem docelowym.
    bool allowMissingProtectedParents = false;
};

enum class SeekOrigin { Begin, Current, End };

// Obiekt i wszystkie operacje należą do jednego wątku. Błędy zgłasza OutputError.
// Przyszłe procedury wywoływane z C muszą przechwycić wyjątki i zwrócić kod błędu.
class OutputTransaction {
public:
    using Verifier = std::function<bool(const std::filesystem::path&)>;

    // Cele lokalne na dysku z literą. Katalogi plików chronionych muszą
    // być dostępne także wtedy, gdy sam plik jeszcze nie istnieje.
    explicit OutputTransaction(const std::filesystem::path& target,
                               std::span<const std::filesystem::path> protectedPaths = {},
                               OutputOptions options = {});
    ~OutputTransaction();

    OutputTransaction(const OutputTransaction&) = delete;
    OutputTransaction& operator=(const OutputTransaction&) = delete;

    // Sprawdzenie nazwy bez tworzenia pliku roboczego. Zwraca ścieżkę z
    // rzeczywistą nazwą katalogu. Transakcja powtarza kontrolę przy zapisie.
    [[nodiscard]] static std::filesystem::path checkTarget(const std::filesystem::path& target,
        std::span<const std::filesystem::path> protectedPaths = {},
        bool allowMissingProtectedParents = false);
    // Kontrola również dla zarezerwowanego celu, który może już istnieć.
    static void checkProtection(const std::filesystem::path& target,
                                std::span<const std::filesystem::path> protectedPaths);

    [[nodiscard]] const std::filesystem::path& targetPath() const noexcept;
    [[nodiscard]] const std::filesystem::path& partialPath() const noexcept;

    void write(std::span<const std::byte> bytes);
    [[nodiscard]] std::int64_t seek(std::int64_t offset, SeekOrigin origin);
    // Dostępny także po zakończeniu zapisu, aż do commit albo rollback.
    [[nodiscard]] std::int64_t size();

    // Opróżnia zapis systemowy i zamyka uchwyt zapisu. Transakcja zachowuje
    // rezerwację współdzielenia i uchwyt własności aż do commit albo rollback.
    void closeForVerification();
    // Weryfikator otwiera plik tylko do odczytu i zamyka go przed powrotem.
    // Na Windows utrzymana rezerwacja wymaga otwarcia pliku roboczego
    // do odczytu z flagami FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE.
    // Do tego odczytu służą media::probe i VideoReader. Zwykłe otwarcie przez
    // QFile może zgłosić ERROR_SHARING_VIOLATION.
    // Może zgłosić własny wyjątek z przyczyną. Nie wywołuje metod transakcji.
    void verify(const Verifier& verifier);
    // Weryfikuje bajty przez uchwyt chronionego, zamkniętego pliku roboczego.
    void verifyBytes(std::span<const std::byte> bytes, std::stop_token stop = {});
    void commit();
    // Obie transakcje muszą być zweryfikowane. Przy błędzie drugiej zmiany
    // nazwy pierwsza jest wycofywana przez zachowany uchwyt własności.
    void commitWith(OutputTransaction& companion);
    // Można powtórzyć po błędzie sprzątania. Destruktor podejmuje próbę bez wyjątku.
    void rollback();

private:
    void publish();
    void releasePublished() noexcept;
    friend class Mp4Muxer;
    friend class montaz::cache::CacheStore;
    [[nodiscard]] void* nativeFile() const noexcept;
    // Odczyt metadanych kontenera przed zamknięciem własnego zapisu.
    void readWritten(std::int64_t offset, std::span<std::byte> bytes);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace montaz::exporting
