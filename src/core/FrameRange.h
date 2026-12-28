#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace montaz::core {

class Submicrosecond;

// Indeks prezentacji od zera. pts to oryginalny PTS obrazu, a presentationPts
// to znacznik użyty przez dekoder do ustalenia chwili prezentacji.
struct SourceFramePoint {
    std::uint64_t presentationIndex = 0;
    std::optional<std::int64_t> pts;
    std::optional<std::int64_t> presentationPts;
    std::int64_t timeUs = 0;
    bool operator==(const SourceFramePoint&) const = default;
};

struct SourceFrameEnd {
    std::int64_t pts = 0;
    std::int64_t timeUs = 0;
    bool operator==(const SourceFrameEnd&) const = default;
};

// Obie klatki są włączone. end jest granicą wyłączną podaną przez indeks.
// Wszystkie PTS należą do jednego strumienia i jednej podstawy czasu.
struct FrameRange {
    int streamIndex = -1;
    int timeBaseNum = 0;
    int timeBaseDen = 1;
    SourceFramePoint in;
    SourceFramePoint out;
    SourceFrameEnd end;

    [[nodiscard]] std::uint64_t frameCount() const noexcept;
    // Długość na osi z różnicy PTS przeliczonej raz. Zero, gdy brak
    // reprezentowalnego czasu. Czasy obu granic źródła pozostają bezwzględne.
    [[nodiscard]] std::int64_t durationUs() const noexcept;
    [[nodiscard]] std::int64_t durationOnTimelineUs(Submicrosecond startFraction) const noexcept;
    bool operator==(const FrameRange&) const = default;
};

// Pusty tekst oznacza poprawny zakres. Funkcja nie otwiera pliku.
[[nodiscard]] std::string validateFrameRange(const FrameRange& range);

} // namespace montaz::core
