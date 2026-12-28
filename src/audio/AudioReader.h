#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace montaz::audio {

struct AudioOpenResult {
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return error.empty(); }
};

enum class AudioReadStatus { Ok, Error, Cancelled };

struct AudioReadResult {
    AudioReadStatus status;
    std::string error; // Komunikat UTF-8 dla statusu Error.

    [[nodiscard]] explicit operator bool() const noexcept { return status == AudioReadStatus::Ok; }
};

struct AudioBlock {
    AudioReadStatus status;
    std::vector<float> samples; // Przeplatane L, R. Puste w razie błędu lub anulowania.
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return status == AudioReadStatus::Ok; }
};

struct AudioTimelineResult {
    std::int64_t firstSample = 0;
    std::int64_t endSample = 0;
    std::string error;
    explicit operator bool() const noexcept { return error.empty(); }
};

enum class AudioSeekFallback {
    None,
    UnsupportedInput,
    NearStart,
    UnverifiedTimestamp,
    MissingMp3Anchor,
    DemuxSeekFailed,
    UnverifiedLanding,
    PrerollDecodeFailed
};

struct AudioReaderStats {
    std::uint64_t seekCalls = 0;      // Wywołania av_seek_frame, także nieudane.
    std::uint64_t verifiedSeeks = 0;  // Skoki potwierdzone po dekodowaniu prerollu.
    std::uint64_t decodedFrames = 0;
    std::uint64_t decodedInputSamples = 0; // Ramki próbek przed resamplingiem.
    std::uint64_t fallbacks = 0;
    AudioSeekFallback lastFallback = AudioSeekFallback::None;
};

// Synchroniczny czytnik. Operacje i zniszczenie należą do jednego wątku pracownika.
class AudioReader {
public:
    static constexpr int sampleRate = 48'000;
    static constexpr int channelCount = 2;

    AudioReader();
    ~AudioReader();

    AudioReader(const AudioReader&) = delete;
    AudioReader& operator=(const AudioReader&) = delete;

    // Brak indeksu wybiera domyślne audio wg Probe. Plik bez audio otwiera się
    // poprawnie. Podanie indeksu wymaga istniejącego strumienia audio.
    // Nieudane otwarcie pozostawia czytnik zamknięty.
    [[nodiscard]] AudioOpenResult open(const std::filesystem::path& path,
                                       std::optional<int> streamIndex = std::nullopt);
    // shutdown dotyczy całej sesji, request tylko otwierania.
    [[nodiscard]] AudioOpenResult openInterruptibly(const std::filesystem::path& path,
        std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request = {});
    // W miksie brak zapisanego strumienia oznacza ciszę danej warstwy.
    // Pozostałe błędy otwarcia zachowują swój status.
    [[nodiscard]] AudioOpenResult openForMixing(const std::filesystem::path& path,
        int streamIndex, std::stop_token shutdown, std::stop_token request = {});
    [[nodiscard]] bool hasAudio() const noexcept;
    // Statystyki bieżącej sesji, także po wewnętrznym ponownym otwarciu.
    [[nodiscard]] AudioReaderStats stats() const noexcept;
    // Dekoduje strumień do EOF. Granice używają tej samej siatki 48 kHz
    // oraz korekty primingu i końca AAC co odczyt na potrzeby miksu.
    [[nodiscard]] static AudioTimelineResult inspectTimeline(const std::filesystem::path& path,
        int streamIndex, std::stop_token stop = {});

    // Zakres od firstSample, liczony w ramkach stereo względem wspólnego początku
    // A/V z Probe. Dopuszcza ujemne pozycje. Luki, brak audio i koniec dają ciszę.
    // Odczyt sekwencyjny zachowuje stan. Skoki używają prerollu lub odczytu
    // awaryjnego. Błąd dekodowania jest trwały do ponownego open().
    [[nodiscard]] AudioBlock read(std::int64_t firstSample, std::size_t sampleCount,
                                  std::stop_token request = {});
    // Wariant bez alokacji wyjścia. destination musi mieć parzystą liczbę floatów.
    // Po Error lub Cancelled zawartość destination jest nieokreślona.
    [[nodiscard]] AudioReadResult readInto(std::int64_t firstSample, std::span<float> destination,
                                           std::stop_token request = {});
    // Odczyt osi czasu. Przy odległym celu wymaga zweryfikowanego skoku
    // i nie wraca do liniowego dekodowania od początku pliku.
    [[nodiscard]] AudioReadResult readPreviewInto(std::int64_t firstSample,
        std::span<float> destination, std::stop_token request = {});
    void close() noexcept;

private:
    [[nodiscard]] AudioReadResult readIntoImpl(std::int64_t firstSample,
        std::span<float> destination, std::stop_token request, bool bounded);
    [[nodiscard]] AudioOpenResult openImpl(const std::filesystem::path& path,
        std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
        bool allowMissingStream);
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace montaz::audio
