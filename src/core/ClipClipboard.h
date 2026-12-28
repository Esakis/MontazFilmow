#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

struct ClipClipboard {
    std::vector<Clip> clips;
    std::vector<Cue> cues;
    std::optional<std::size_t> videoLayer;
};

struct PasteClipResult {
    std::optional<Project> project;
    Id selectedClipId;
    std::string error;
};

[[nodiscard]] ClipClipboard snapshotClip(const Project& project, std::string_view selectedId);
// Pusty kursor oznacza duplikowanie migawki aktualnie wybranego klipu.
[[nodiscard]] PasteClipResult insertClipSnapshot(const Project& project, const ClipClipboard& snapshot,
                                                std::optional<PreciseTimeUs> cursor);

} // namespace montaz::core
