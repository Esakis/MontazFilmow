#pragma once

#include <cstdint>

namespace montaz::core {

// Dodatni, skrócony ułamek. Może oznaczać klatki na sekundę lub mnożnik tempa.
class Rate {
public:
    // std::invalid_argument, jeśli licznik lub mianownik nie jest dodatni.
    Rate(std::int64_t numerator, std::int64_t denominator);

    [[nodiscard]] std::int64_t numerator() const noexcept { return numerator_; }
    [[nodiscard]] std::int64_t denominator() const noexcept { return denominator_; }

private:
    std::int64_t numerator_;
    std::int64_t denominator_;
};

// Skrócona część ułamkowa mikrosekundy z przedziału [0, 1).
class Submicrosecond {
public:
    Submicrosecond() = default;
    Submicrosecond(std::uint64_t numerator, std::uint64_t denominator);

    [[nodiscard]] std::uint32_t numerator() const noexcept { return numerator_; }
    [[nodiscard]] std::uint32_t denominator() const noexcept { return denominator_; }
    bool operator==(const Submicrosecond&) const = default;

private:
    std::uint32_t numerator_ = 0;
    std::uint32_t denominator_ = 1;
};

struct PreciseTimeUs {
    std::int64_t wholeUs = 0;
    Submicrosecond fraction;

    [[nodiscard]] bool operator<(const PreciseTimeUs& other) const noexcept;
    bool operator==(const PreciseTimeUs&) const = default;
};

// Indeksy liczymy od zera, a czasy podajemy w całkowitych mikrosekundach.
// Funkcje zgłaszają std::invalid_argument dla ujemnych czasów lub indeksów
// oraz std::overflow_error, gdy wymagany czas lub indeks przekracza INT64_MAX.

// Początki klatek i próbek 48 kHz liczone od zera, zaokrąglone w dół.
[[nodiscard]] std::int64_t frameStartUs(std::int64_t frameIndex, Rate fps);
[[nodiscard]] std::int64_t sampleStartUs(std::int64_t sampleIndex);

// Różnica znaczników w jednej podstawie czasu, przeliczona w dół na µs.
[[nodiscard]] std::int64_t timestampSpanUs(std::int64_t first, std::int64_t end,
                                           int timeBaseNum, int timeBaseDen);
// floor(część ułamkowa początku + różnica PTS), bez zapisywania reszty.
[[nodiscard]] std::int64_t timestampSpanOnTimelineUs(std::int64_t first, std::int64_t end,
    int timeBaseNum, int timeBaseDen, Submicrosecond startFraction);
// Dodaje nieujemną różnicę PTS do dokładnej kotwicy, która może być ujemna.
// Błąd przepełnienia także wtedy, gdy skrócony mianownik nie mieści się w uint32.
[[nodiscard]] PreciseTimeUs addTimestampSpan(PreciseTimeUs start, std::int64_t first,
                                              std::int64_t end, int timeBaseNum, int timeBaseDen);
// Oba argumenty muszą być nieujemne.
[[nodiscard]] PreciseTimeUs addPreciseTime(PreciseTimeUs left, PreciseTimeUs right);
// Dopuszcza ujemne kotwice i przesunięcia. wholeUs jest zaokrąglone w dół.
[[nodiscard]] PreciseTimeUs addSignedPreciseTime(PreciseTimeUs left, PreciseTimeUs right);
[[nodiscard]] PreciseTimeUs subtractPreciseTime(PreciseTimeUs left, PreciseTimeUs right);
[[nodiscard]] PreciseTimeUs scalePreciseTime(PreciseTimeUs time, Rate rate);
[[nodiscard]] PreciseTimeUs preciseFrameStart(std::int64_t index, Rate fps);

// Najmniejszy indeks z początkiem >= timeUs. Granice przedziałów liczy się
// osobno od zera, zaokrąglając dokładny indeks w górę.
[[nodiscard]] std::int64_t frameIndexAtOrAfter(std::int64_t timeUs, Rate fps);
[[nodiscard]] std::int64_t frameIndexAtOrAfter(PreciseTimeUs time, Rate fps);
[[nodiscard]] std::int64_t sampleIndexAtOrAfter(std::int64_t timeUs);
// Dokładna granica próbek. Ujemny czas jest dozwolony dla kotwicy audio.
[[nodiscard]] std::int64_t sampleIndexAtOrAfter(PreciseTimeUs time);

// Czas trwania na osi dla niepustego zakresu źródła [inUs, outUs), w górę.
// std::invalid_argument dla outUs <= inUs.
[[nodiscard]] std::int64_t clipDurationUs(std::int64_t inUs, std::int64_t outUs, Rate rate);

// Przesunięcie w źródle dla podanego czasu na osi, w dół.
[[nodiscard]] std::int64_t sourceOffsetUs(std::int64_t elapsedUs, Rate rate);

// Odwzorowuje timelineUs na źródło, zaokrąglając przesunięcie w dół.
// Wymaga reprezentowalnego końca klipu i timelineUs w zakresie
// [startUs, startUs + clipDurationUs(inUs, outUs, rate)).
// std::out_of_range dla nieujemnego timelineUs poza klipem.
[[nodiscard]] std::int64_t sourceTimeUs(std::int64_t timelineUs, std::int64_t startUs,
                                       std::int64_t inUs, std::int64_t outUs, Rate rate);

} // namespace montaz::core
