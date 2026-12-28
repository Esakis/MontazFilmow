#include "preview/PlaybackClock.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace montaz::preview {

PlaybackClock::PlaybackClock(core::Rate fps, core::TimeUs durationUs, core::TimeUs startUs,
                             TimePoint now)
    : PlaybackClock(fps, core::PreciseTimeUs{durationUs, {}}, startUs, now)
{
}

PlaybackClock::PlaybackClock(core::Rate fps, core::PreciseTimeUs end, core::TimeUs startUs,
                             TimePoint now)
    : fps_(fps), durationUs_(end.wholeUs), startUs_(startUs), startedAt_(now)
{
    if (durationUs_ <= 0) {
        throw std::invalid_argument("Oś odtwarzania musi mieć dodatni czas trwania.");
    }
    // Zegar urządzenia audio kończy na end.wholeUs. Ostatni obraz wynika
    // z dokładnej granicy projektu, także gdy przypada w tej mikrosekundzie.
    lastFrameIndex_ = core::frameIndexAtOrAfter(end, fps_) - 1;
    startUs_ = std::clamp(startUs_, core::TimeUs{0}, durationUs_ - 1);
}

std::int64_t PlaybackClock::frameIndexAt(core::TimeUs timeUs, core::Rate fps)
{
    if (timeUs < 0 || timeUs == std::numeric_limits<core::TimeUs>::max()) {
        throw std::invalid_argument("Czas obrazu jest poza zakresem zegara podglądu.");
    }
    // Pierwszy indeks z floor(startu) > t ma dokładny początek >= t + 1 µs.
    return core::frameIndexAtOrAfter(timeUs + 1, fps) - 1;
}

PlaybackPosition PlaybackClock::positionAt(TimePoint now) const
{
    using Tick = std::make_unsigned_t<Clock::rep>;
    using UnsignedDuration = std::chrono::duration<Tick, Clock::period>;
    using UnsignedMicroseconds = std::chrono::duration<Tick, std::micro>;
    // Różnica skrajnych chwil może przekraczać zakres signed rep zegara.
    const auto elapsedUs = now > startedAt_
        ? std::chrono::duration_cast<UnsignedMicroseconds>(UnsignedDuration{
            static_cast<Tick>(now.time_since_epoch().count())
            - static_cast<Tick>(startedAt_.time_since_epoch().count())}).count()
        : Tick{0};
    const auto remainingUs = durationUs_ - startUs_;
    return positionAtTime(elapsedUs >= static_cast<Tick>(remainingUs)
        ? durationUs_ : startUs_ + static_cast<core::TimeUs>(elapsedUs));
}

PlaybackPosition PlaybackClock::positionAtTime(core::TimeUs timeUs) const
{
    const bool atEnd = timeUs >= durationUs_;
    const auto index = atEnd ? lastFrameIndex_
        : std::min(lastFrameIndex_, frameIndexAt(std::max(startUs_, timeUs), fps_));
    return {index, core::frameStartUs(index, fps_), atEnd};
}

} // namespace montaz::preview
