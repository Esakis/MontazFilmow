#pragma once

#include "audio/AudioReader.h"
#include "core/Evaluate.h"

namespace montaz::audio {

struct StereoPeak {
    float left = 0.0f;
    float right = 0.0f;

    [[nodiscard]] bool clipped() const noexcept { return left > 1.0f || right > 1.0f; }
    bool operator==(const StereoPeak&) const = default;
};

struct AudioMixResult {
    AudioReadStatus status;
    std::string error; // Komunikat UTF-8 dla statusu Error.
    float peakBeforeLimit = 0.0f;
    StereoPeak stereoPeakBeforeLimit;

    [[nodiscard]] explicit operator bool() const noexcept { return status == AudioReadStatus::Ok; }
};

struct AudioMixBlock {
    AudioReadStatus status;
    std::vector<float> samples; // Przeplatane L, R. Puste w razie błędu lub anulowania.
    std::string error;
    float peakBeforeLimit = 0.0f;
    StereoPeak stereoPeakBeforeLimit;

    [[nodiscard]] explicit operator bool() const noexcept { return status == AudioReadStatus::Ok; }
};

// Synchroniczny mikser migawki projektu. Odczyty i zniszczenie należą do jednego
// wątku pracownika. Konstrukcja planuje zakresy w pamięci, a pliki otwiera odczyt.
class AudioMixer {
public:
    static constexpr int sampleRate = AudioReader::sampleRate;
    static constexpr int channelCount = AudioReader::channelCount;

    // Konstruktor projektu waliduje migawkę tak jak ProjectEvaluator.
    explicit AudioMixer(const core::Project& project, std::stop_token shutdown = {});
    explicit AudioMixer(const core::ProjectEvaluator& project, std::stop_token shutdown = {});
    ~AudioMixer();

    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    // Wyłączny koniec projektu na osi próbek, z uwzględnieniem obrazu i napisów.
    [[nodiscard]] std::int64_t endSample() const noexcept;

    // Pozycje i długości w ramkach stereo, początek nieujemny. Luki i obszar
    // za końcem projektu są wypełniane ciszą. Szczyt to maksimum modułu sumy
    // obu kanałów liczonych osobno przed ograniczeniem, dla całego odczytu.
    // Tempo zachowuje wysokość; niesekwencyjny odczyt odbudowuje stan strumienia.
    // Redukcja szumów działa na zamapowanych próbkach klipu przed obwiednią i gain.
    // Ściszanie klipu Muzyka korzysta z energii przetworzonego Lektora.
    // Przy skoku detektor i obwiednia odtwarzają ograniczoną historię na osi PCM.
    [[nodiscard]] AudioMixBlock read(std::int64_t firstSample, std::size_t sampleCount,
                                     std::stop_token request = {});
    // Bufor wywołującego musi mieć parzystą liczbę floatów.
    // Po Error lub Cancelled zawartość bufora jest nieokreślona.
    [[nodiscard]] AudioMixResult readInto(std::int64_t firstSample, std::span<float> destination,
                                          std::stop_token request = {});
    // Jeden pomiar przed ograniczeniem na każdą ramkę stereo bufora.
    [[nodiscard]] AudioMixResult readIntoMetered(std::int64_t firstSample,
        std::span<float> destination, std::span<StereoPeak> peaks, std::stop_token request = {});

private:
    [[nodiscard]] AudioMixResult mix(std::int64_t firstSample, std::span<float> destination,
        std::span<StereoPeak> peaks, std::stop_token request);
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace montaz::audio
