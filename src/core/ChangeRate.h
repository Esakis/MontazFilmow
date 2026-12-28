#pragma once

#include "core/Project.h"

#include <string_view>

namespace montaz::core {

struct ChangeRateResult {
    std::optional<Project> project;
    Id clipId;
    std::string error;

    [[nodiscard]] bool ok() const noexcept { return project.has_value(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

[[nodiscard]] const Clip* rateEditableVideoClip(const Project& project, std::string_view clipId);
[[nodiscard]] const Clip* rateEditableAudioClip(const Project& project, std::string_view clipId);

// Ustawia tempo 1/4–4. Dla ujęcia lub pary przesuwa dalsze ujęcia wraz
// z ich dźwiękiem. Samodzielny klip audio zmienia tylko własny zakres na osi.
[[nodiscard]] ChangeRateResult changeRate(const Project& project, std::string_view clipId,
    std::int64_t numerator, std::int64_t denominator);

} // namespace montaz::core
