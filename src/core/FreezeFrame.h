#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

struct FreezeFrameEdit {
    std::optional<Project> project;
    Id clipId;
    std::string error;
};

[[nodiscard]] FreezeFrameEdit insertFreezeFrame(const Project& project, std::string_view clipId,
    PreciseTimeUs cut, const FrozenFrame& frame, TimeUs durationUs);
[[nodiscard]] FreezeFrameEdit resizeFreezeFrame(const Project& project, std::string_view clipId,
    TimeUs durationUs);

namespace detail {
void shiftFreezeFrameShot(Clip& clip, PreciseTimeUs delta);
void shiftFreezeFrameOverlays(Project& project, PreciseTimeUs first, PreciseTimeUs boundary,
                              PreciseTimeUs delta);
}

} // namespace montaz::core
