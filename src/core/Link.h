#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

struct LinkResult {
    std::optional<Project> project;
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return project.has_value(); }
};

// Rozłącza parę wskazaną przez UUID dowolnego z jej klipów.
[[nodiscard]] LinkResult unlinkClips(const Project& project, std::string_view clipId);

// Pusty komunikat oznacza zgodną parę. UUID można podać w dowolnej kolejności.
[[nodiscard]] std::string linkClipsError(const Clip& first, const Clip& second);
[[nodiscard]] std::string linkClipsError(const Project& project, std::string_view firstClipId,
                                        std::string_view secondClipId);
[[nodiscard]] LinkResult linkClips(const Project& project, std::string_view firstClipId,
                                   std::string_view secondClipId);

} // namespace montaz::core
