#include "core/Time.h"

#include <intrin.h>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace montaz::core {
namespace {

using UInt64 = std::uint64_t;

constexpr UInt64 microsecondsPerSecond = 1'000'000;
constexpr UInt64 sampleRate = 48'000;
constexpr auto maxTime = std::numeric_limits<std::int64_t>::max();
constexpr auto minTime = std::numeric_limits<std::int64_t>::min();

struct WideUnsigned {
    UInt64 high;
    UInt64 low;
};

struct Division {
    WideUnsigned quotient;
    UInt64 remainder;
};

WideUnsigned multiply(UInt64 left, UInt64 right) noexcept
{
    UInt64 high;
    const UInt64 low = _umul128(left, right, &high);
    return {high, low};
}

Division divide(WideUnsigned dividend, UInt64 divisor) noexcept
{
    if (dividend.high == 0) {
        return {{0, dividend.low / divisor}, dividend.low % divisor};
    }

    // Reszta z górnej części jest mniejsza od dzielnika, więc dolny iloraz
    // zawsze mieści się w 64 bitach, czego wymaga _udiv128.
    const UInt64 high = dividend.high / divisor;
    const UInt64 highRemainder = dividend.high % divisor;
    UInt64 remainder;
    const UInt64 low = _udiv128(highRemainder, dividend.low, divisor, &remainder);
    return {{high, low}, remainder};
}

std::int64_t checkedResult(WideUnsigned quotient, UInt64 increment = 0)
{
    const auto limit = static_cast<UInt64>(maxTime);
    if (increment > limit || quotient.high != 0 || quotient.low > limit - increment) {
        throw std::overflow_error("Wynik przeliczenia czasu przekracza zakres int64.");
    }
    return static_cast<std::int64_t>(quotient.low + increment);
}

UInt64 nonNegative(std::int64_t value)
{
    if (value < 0) {
        throw std::invalid_argument("Czas ani indeks nie może być ujemny.");
    }
    return static_cast<UInt64>(value);
}

Division timestampSpan(std::int64_t first, std::int64_t end, int timeBaseNum, int timeBaseDen)
{
    if (end < first || timeBaseNum <= 0 || timeBaseDen <= 0) {
        throw std::invalid_argument("Nieprawidłowa kolejność znaczników lub podstawa czasu.");
    }
    const auto ticks = static_cast<UInt64>(end) - static_cast<UInt64>(first);
    const auto scale = static_cast<UInt64>(timeBaseNum) * microsecondsPerSecond;
    return divide(multiply(ticks, scale), static_cast<UInt64>(timeBaseDen));
}

} // namespace

Rate::Rate(std::int64_t numerator, std::int64_t denominator)
{
    if (numerator <= 0 || denominator <= 0) {
        throw std::invalid_argument("Licznik i mianownik ułamka muszą być dodatnie.");
    }

    const std::int64_t divisor = std::gcd(numerator, denominator);
    numerator_ = numerator / divisor;
    denominator_ = denominator / divisor;
}

Submicrosecond::Submicrosecond(UInt64 numerator, UInt64 denominator)
{
    if (numerator >= denominator) {
        throw std::invalid_argument("Część ułamkowa czasu musi mieścić się w przedziale [0, 1).");
    }
    const auto divisor = std::gcd(numerator, denominator);
    if (denominator / divisor > std::numeric_limits<std::uint32_t>::max()) {
        throw std::overflow_error("Ułamek mikrosekundy na osi ma zbyt duży mianownik.");
    }
    numerator_ = static_cast<std::uint32_t>(numerator / divisor);
    denominator_ = static_cast<std::uint32_t>(denominator / divisor);
}

bool PreciseTimeUs::operator<(const PreciseTimeUs& other) const noexcept
{
    if (wholeUs != other.wholeUs) {
        return wholeUs < other.wholeUs;
    }
    return UInt64{fraction.numerator()} * other.fraction.denominator()
        < UInt64{other.fraction.numerator()} * fraction.denominator();
}

std::int64_t frameStartUs(std::int64_t frameIndex, Rate fps)
{
    const auto numerator = static_cast<UInt64>(fps.numerator());
    const auto denominator = static_cast<UInt64>(fps.denominator());
    // Rozdziel pełne sekundy i resztę przed przejściem na mikrosekundy.
    // Pomnożenie wszystkich trzech czynników mogłoby przekroczyć 128 bitów.
    const Division seconds = divide(multiply(nonNegative(frameIndex), denominator), numerator);
    const Division fraction = divide(multiply(seconds.remainder, microsecondsPerSecond), numerator);
    const auto wholeSeconds = static_cast<UInt64>(checkedResult(seconds.quotient));
    return checkedResult(multiply(wholeSeconds, microsecondsPerSecond), fraction.quotient.low);
}

std::int64_t sampleStartUs(std::int64_t sampleIndex)
{
    const Division time = divide(multiply(nonNegative(sampleIndex), microsecondsPerSecond), sampleRate);
    return checkedResult(time.quotient);
}

std::int64_t timestampSpanUs(std::int64_t first, std::int64_t end, int timeBaseNum, int timeBaseDen)
{
    return checkedResult(timestampSpan(first, end, timeBaseNum, timeBaseDen).quotient);
}

std::int64_t timestampSpanOnTimelineUs(std::int64_t first, std::int64_t end,
    int timeBaseNum, int timeBaseDen, Submicrosecond startFraction)
{
    const auto span = timestampSpan(first, end, timeBaseNum, timeBaseDen);
    const auto denominator = static_cast<UInt64>(timeBaseDen);
    const bool carry = UInt64{startFraction.numerator()} * denominator
        >= (denominator - span.remainder) * startFraction.denominator();
    return checkedResult(span.quotient, carry);
}

PreciseTimeUs addTimestampSpan(PreciseTimeUs start, std::int64_t first, std::int64_t end,
                               int timeBaseNum, int timeBaseDen)
{
    const auto span = timestampSpan(first, end, timeBaseNum, timeBaseDen);
    return addSignedPreciseTime(start, {checkedResult(span.quotient),
        Submicrosecond(span.remainder, static_cast<UInt64>(timeBaseDen))});
}

PreciseTimeUs addPreciseTime(PreciseTimeUs left, PreciseTimeUs right)
{
    nonNegative(left.wholeUs);
    nonNegative(right.wholeUs);
    return addSignedPreciseTime(left, right);
}

PreciseTimeUs addSignedPreciseTime(PreciseTimeUs left, PreciseTimeUs right)
{
    const auto leftDen = UInt64{left.fraction.denominator()};
    const auto rightDen = UInt64{right.fraction.denominator()};
    const auto common = std::gcd(leftDen, rightDen);
    const auto denominator = leftDen / common * rightDen;
    const auto a = left.fraction.numerator() * (rightDen / common);
    const auto b = right.fraction.numerator() * (leftDen / common);
    // Sprawdź przeniesienie przed dodaniem dwóch potencjalnie 64-bitowych liczników.
    const bool carry = a >= denominator - b;
    const auto remainder = carry ? a - (denominator - b) : a + b;
    if (carry && left.wholeUs < maxTime) {
        ++left.wholeUs;
    } else if (carry && right.wholeUs < maxTime) {
        ++right.wholeUs;
    } else if (carry) {
        throw std::overflow_error("Wynik przeliczenia czasu przekracza zakres int64.");
    }
    if ((right.wholeUs > 0 && left.wholeUs > maxTime - right.wholeUs)
        || (right.wholeUs < 0 && left.wholeUs < minTime - right.wholeUs)) {
        throw std::overflow_error("Wynik przeliczenia czasu przekracza zakres int64.");
    }
    return {left.wholeUs + right.wholeUs, Submicrosecond(remainder, denominator)};
}

PreciseTimeUs subtractPreciseTime(PreciseTimeUs left, PreciseTimeUs right)
{
    const auto den = right.fraction.denominator();
    const auto num = right.fraction.numerator();
    if (num == 0) {
        if (right.wholeUs == minTime) {
            // Rozłóż -INT64_MIN na dwa składniki, żeby sprawdzić zakres wyniku.
            return addSignedPreciseTime(addSignedPreciseTime(left, {maxTime, {}}), {1, {}});
        }
        return addSignedPreciseTime(left, {-right.wholeUs, {}});
    }
    return addSignedPreciseTime(left, {-1 - right.wholeUs, Submicrosecond(den - num, den)});
}

PreciseTimeUs scalePreciseTime(PreciseTimeUs time, Rate rate)
{
    const auto numerator = static_cast<UInt64>(rate.numerator());
    const auto denominator = static_cast<UInt64>(rate.denominator());
    if (numerator == denominator) {
        return time;
    }
    const bool negative = time.wholeUs < 0;
    if (negative) {
        time = subtractPreciseTime({}, time);
    }
    const auto whole = divide(multiply(nonNegative(time.wholeUs), numerator), denominator);
    const auto fracDen = UInt64{time.fraction.denominator()};
    const auto partial = divide(multiply(time.fraction.numerator(), numerator), fracDen);
    const auto extra = divide({0, whole.remainder + partial.quotient.low}, denominator);
    const auto wholeUs = checkedResult(whole.quotient, extra.quotient.low);
    if (extra.remainder == 0 && partial.remainder == 0) {
        return {negative ? -wholeUs : wholeUs, {}};
    }
    const auto common = std::gcd(partial.remainder, fracDen);
    const auto reducedDen = fracDen / common;
    if (denominator > std::numeric_limits<UInt64>::max() / reducedDen) {
        throw std::overflow_error("Ułamek mikrosekundy na osi ma zbyt duży mianownik.");
    }
    const PreciseTimeUs result{wholeUs, Submicrosecond(
        extra.remainder * reducedDen + partial.remainder / common, denominator * reducedDen)};
    return negative ? subtractPreciseTime({}, result) : result;
}

PreciseTimeUs preciseFrameStart(std::int64_t index, Rate fps)
{
    const auto numerator = static_cast<UInt64>(fps.numerator());
    const auto seconds = divide(multiply(nonNegative(index), fps.denominator()), numerator);
    const auto fraction = divide(multiply(seconds.remainder, microsecondsPerSecond), numerator);
    return {frameStartUs(index, fps), Submicrosecond(fraction.remainder, numerator)};
}

std::int64_t frameIndexAtOrAfter(std::int64_t timeUs, Rate fps)
{
    return frameIndexAtOrAfter(PreciseTimeUs{timeUs, {}}, fps);
}

std::int64_t frameIndexAtOrAfter(PreciseTimeUs time, Rate fps)
{
    const auto numerator = static_cast<UInt64>(fps.numerator());
    const auto denominator = static_cast<UInt64>(fps.denominator());
    // Dzielenie w dwóch krokach daje ten sam iloraz co dzielenie przez
    // 1 000 000 * fps.denominator(). Obie reszty decydują o zaokrągleniu.
    auto scale = divide(multiply(nonNegative(time.wholeUs), numerator), microsecondsPerSecond);
    bool fractionalRemainder = false;
    if (time.fraction.numerator() != 0) {
        const auto fraction = divide(multiply(time.fraction.numerator(), numerator),
                                     time.fraction.denominator());
        const auto sum = scale.remainder + fraction.quotient.low;
        const auto carry = sum / microsecondsPerSecond;
        scale.quotient.low += carry;
        scale.quotient.high += scale.quotient.low < carry;
        scale.remainder = sum % microsecondsPerSecond;
        fractionalRemainder = fraction.remainder != 0;
    }
    const auto frames = divide(scale.quotient, denominator);
    return checkedResult(frames.quotient, fractionalRemainder || scale.remainder != 0 || frames.remainder != 0);
}

std::int64_t sampleIndexAtOrAfter(std::int64_t timeUs)
{
    const Division samples = divide(multiply(nonNegative(timeUs), sampleRate), microsecondsPerSecond);
    return checkedResult(samples.quotient, samples.remainder != 0);
}

std::int64_t sampleIndexAtOrAfter(PreciseTimeUs time)
{
    // 48 kHz to 6 próbek na 125 µs. Po wydzieleniu pełnych okresów
    // iloczyny reszt mieszczą się w int64 również przy ujemnej kotwicy.
    constexpr std::int64_t periodUs = 125;
    constexpr std::int64_t periodSamples = 6;
    static_assert(periodSamples * microsecondsPerSecond == sampleRate * periodUs);
    const std::int64_t denominator = time.fraction.denominator();
    const auto scaled = (time.wholeUs % periodUs * denominator + time.fraction.numerator()) * periodSamples;
    const auto divisor = periodUs * denominator;
    return time.wholeUs / periodUs * periodSamples + scaled / divisor + (scaled % divisor > 0);
}

std::int64_t clipDurationUs(std::int64_t inUs, std::int64_t outUs, Rate rate)
{
    if (inUs < 0 || outUs <= inUs) {
        throw std::invalid_argument("Zakres źródła musi być nieujemny i niepusty.");
    }

    const Division duration = divide(multiply(static_cast<UInt64>(outUs - inUs),
                                             static_cast<UInt64>(rate.denominator())),
                                     static_cast<UInt64>(rate.numerator()));
    return checkedResult(duration.quotient, duration.remainder != 0);
}

std::int64_t sourceOffsetUs(std::int64_t elapsedUs, Rate rate)
{
    const Division offset = divide(multiply(nonNegative(elapsedUs),
                                            static_cast<UInt64>(rate.numerator())),
                                   static_cast<UInt64>(rate.denominator()));
    return checkedResult(offset.quotient);
}

std::int64_t sourceTimeUs(std::int64_t timelineUs, std::int64_t startUs,
                          std::int64_t inUs, std::int64_t outUs, Rate rate)
{
    if (timelineUs < 0 || startUs < 0) {
        throw std::invalid_argument("Czasy klipu i pozycji na osi muszą być nieujemne.");
    }

    const std::int64_t duration = clipDurationUs(inUs, outUs, rate);
    if (startUs > maxTime - duration) {
        throw std::overflow_error("Koniec klipu na osi przekracza zakres int64.");
    }
    if (timelineUs < startUs || timelineUs >= startUs + duration) {
        throw std::out_of_range("Pozycja na osi jest poza zakresem klipu.");
    }

    // Przesunięcie projektu jest mniejsze od dokładnego czasu trwania,
    // więc przesunięcie źródła jest mniejsze od outUs - inUs.
    return inUs + sourceOffsetUs(timelineUs - startUs, rate);
}

} // namespace montaz::core
