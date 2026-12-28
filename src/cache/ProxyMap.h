#pragma once

#include <cstdint>
#include <optional>
#include <limits>
#include <vector>

namespace montaz::cache {

struct ProxyFrame {
    static constexpr auto missing = (std::numeric_limits<std::int64_t>::min)();
    std::int64_t sourcePts;
    std::int64_t presentationPts;
    std::int64_t sourceTimeUs;
    std::int64_t sourceIndex;
    std::int64_t proxyIndex;
};

struct ProxyMap {
    int sourceStreamIndex = -1;
    int sourceTimeBaseNum = 0;
    int sourceTimeBaseDen = 0;
    int proxyFramesPerSecond = 30;
    std::vector<ProxyFrame> frames;
    bool orderedTimes = true;
    std::int64_t sourceEndPts = ProxyFrame::missing;
    std::int64_t sourceEndUs = ProxyFrame::missing;

    // Ostatnia prezentacja na dany czas, również przy powtarzającym się PTS.
    // Granice klipu i koniec obrazu ustala oryginalny plan podglądu.
    [[nodiscard]] const ProxyFrame* atTime(std::int64_t sourceTimeUs) const noexcept;
    [[nodiscard]] std::optional<std::int64_t> proxyTimeUs(std::int64_t sourceIndex) const noexcept;
};

} // namespace montaz::cache
