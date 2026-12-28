#include "core/FrameRange.h"
#include "core/Time.h"

#include <limits>
#include <stdexcept>

namespace montaz::core {

std::uint64_t FrameRange::frameCount() const noexcept
{
    const auto first = in.presentationIndex;
    const auto last = out.presentationIndex;
    return first <= last && last - first < std::numeric_limits<std::uint64_t>::max()
        ? last - first + 1 : 0;
}

std::int64_t FrameRange::durationUs() const noexcept
{
    return durationOnTimelineUs({});
}

std::int64_t FrameRange::durationOnTimelineUs(Submicrosecond startFraction) const noexcept
{
    if (!in.presentationPts) {
        return 0;
    }
    try {
        return timestampSpanOnTimelineUs(*in.presentationPts, end.pts, timeBaseNum, timeBaseDen, startFraction);
    } catch (const std::invalid_argument&) {
        return 0;
    } catch (const std::overflow_error&) {
        return 0;
    }
}

std::string validateFrameRange(const FrameRange& range)
{
    if (range.out.presentationIndex < range.in.presentationIndex) {
        return "O jest przed I. Ustaw ponownie początek lub koniec zakresu.";
    }
    if (range.frameCount() == 0 || range.streamIndex < 0
        || range.timeBaseNum <= 0 || range.timeBaseDen <= 0) {
        return "Nieprawidłowy indeks klatek lub podstawa czasu obrazu.";
    }
    const auto duration = range.durationUs();
    if (!range.in.presentationPts || !range.out.presentationPts
        || (range.in.presentationIndex == range.out.presentationIndex && range.in != range.out)
        || *range.out.presentationPts < *range.in.presentationPts
        || range.in.timeUs < 0 || range.out.timeUs < range.in.timeUs || range.end.timeUs < range.out.timeUs
        || range.end.pts < *range.out.presentationPts
        || duration == 0 || range.end.timeUs - range.in.timeUs < duration
        || range.end.timeUs - range.in.timeUs - duration > 1) {
        return "Nie można ustalić wiarygodnego, dodatniego czasu zakresu. Wybierz inne granice.";
    }
    // Wszystkie czasy źródła mają wspólne zero. Odejmowanie wartości
    // zaokrąglonych osobno może dać o jedną mikrosekundę więcej.
    const auto consistent = [&range](std::int64_t first, std::int64_t end, std::int64_t elapsed) {
        const auto ticksUs = timestampSpanUs(first, end, range.timeBaseNum, range.timeBaseDen);
        return elapsed >= ticksUs && elapsed - ticksUs <= 1;
    };
    if (!consistent(*range.in.presentationPts, *range.out.presentationPts, range.out.timeUs - range.in.timeUs)
        || !consistent(*range.out.presentationPts, range.end.pts, range.end.timeUs - range.out.timeUs)) {
        return "Czasy klatek nie zgadzają się z ich znacznikami PTS. Ustaw granice ponownie.";
    }
    return {};
}

} // namespace montaz::core
