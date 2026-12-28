#pragma once

#include "audio/AudioReader.h"

namespace montaz::audio {

// Strumieniowy atempo dla ramek 48 kHz, stereo, float. Wynik należy
// odbierać po każdym push; finish dostarcza pozostałe próbki. Liczbę próbek
// na osi klipu wyznacza mikser na podstawie granic projektu.
class TempoFilter {
public:
    TempoFilter();
    ~TempoFilter();

    TempoFilter(const TempoFilter&) = delete;
    TempoFilter& operator=(const TempoFilter&) = delete;

    [[nodiscard]] AudioOpenResult reset(std::int64_t numerator, std::int64_t denominator);
    [[nodiscard]] AudioBlock push(std::span<const float> samples);
    [[nodiscard]] AudioBlock finish();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace montaz::audio
