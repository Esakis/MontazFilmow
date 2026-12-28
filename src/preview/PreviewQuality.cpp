#include "preview/PreviewQuality.h"

namespace montaz::preview {

int qualityDivisor(PreviewQuality quality) noexcept
{
    switch (quality) {
    case PreviewQuality::Half: return 2;
    case PreviewQuality::Quarter: return 4;
    default: return 1;
    }
}

void AutoPreviewQuality::reset() noexcept
{
    *this = {};
}

void AutoPreviewQuality::restartWindow() noexcept
{
    started_ = false;
}

bool AutoPreviewQuality::observe(Time elapsed, std::uint64_t expected, std::uint64_t lost) noexcept
{
    using namespace std::chrono_literals;
    if (!started_ || elapsed < lastTime_ || expected < lastExpected_ || lost < lastLost_) {
        started_ = true;
        windowStart_ = cleanStart_ = lastTime_ = elapsed;
        windowExpected_ = lastExpected_ = expected;
        windowLost_ = lastLost_ = lost;
        return false;
    }

    if (lost != lastLost_) {
        cleanStart_ = elapsed;
    }
    const bool newFrame = expected > lastExpected_;
    lastTime_ = elapsed;
    lastExpected_ = expected;
    lastLost_ = lost;
    if (elapsed - windowStart_ >= 2s) {
        const auto frames = expected - windowExpected_;
        const auto losses = lost - windowLost_;
        windowStart_ = elapsed;
        windowExpected_ = expected;
        windowLost_ = lost;
        // losses > frames / 20 jest ścisłym progiem 5%, również dla niepełnych wielokrotności 20.
        if (frames && losses > frames / 20 && level_ != PreviewQuality::Quarter) {
            level_ = level_ == PreviewQuality::Full ? PreviewQuality::Half : PreviewQuality::Quarter;
            cleanStart_ = elapsed;
            return true;
        }
    }
    if (newFrame && elapsed - cleanStart_ >= 10s && level_ != PreviewQuality::Full) {
        level_ = level_ == PreviewQuality::Quarter ? PreviewQuality::Half : PreviewQuality::Full;
        cleanStart_ = windowStart_ = elapsed;
        windowExpected_ = expected;
        windowLost_ = lost;
        return true;
    }
    return false;
}

} // namespace montaz::preview
