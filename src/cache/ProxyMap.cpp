#include "cache/ProxyMap.h"

#include "media/AvSupport.h"

#include <algorithm>
#include <iterator>

namespace montaz::cache {

const ProxyFrame* ProxyMap::atTime(std::int64_t sourceTimeUs) const noexcept
{
    if (orderedTimes) {
        const auto after = std::upper_bound(frames.begin(), frames.end(), sourceTimeUs,
            [](auto time, const ProxyFrame& frame) { return time < frame.sourceTimeUs; });
        if (after != frames.begin() && std::prev(after)->sourceTimeUs != ProxyFrame::missing) {
            return &*std::prev(after);
        }
        return nullptr;
    }
    const ProxyFrame* selected = nullptr;
    for (const auto& frame : frames) {
        if (frame.sourceTimeUs != ProxyFrame::missing && frame.sourceTimeUs <= sourceTimeUs
            && (!selected || selected->sourceTimeUs <= frame.sourceTimeUs)) {
            selected = &frame;
        }
    }
    return selected;
}

std::optional<std::int64_t> ProxyMap::proxyTimeUs(std::int64_t sourceIndex) const noexcept
{
    if (sourceIndex < 0 || std::uint64_t(sourceIndex) >= frames.size() || proxyFramesPerSecond <= 0) {
        return {};
    }
    // VideoReader stosuje dolną granicę mikrosekundy na osi strumienia.
    return av_rescale_rnd(frames[std::size_t(sourceIndex)].proxyIndex, 1'000'000,
                          proxyFramesPerSecond, AV_ROUND_DOWN);
}

} // namespace montaz::cache
