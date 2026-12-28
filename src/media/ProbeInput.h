#pragma once

#include "core/Project.h"
#include "media/AvSupport.h"

namespace montaz::media::detail {

// Wspólna analiza wejścia dla Probe i czytników, na tym samym kontekście demuksera.
[[nodiscard]] AvInput openProbedInput(const std::string& utf8Path, AVIOInterruptCB interrupt = {},
                                      bool shareDelete = false);
void readStreams(core::Source& source, AVFormatContext& input);
void readTiming(core::Source& source, const AVFormatContext& input);
[[nodiscard]] core::TimeUs relativeTime(core::TimeUs time, core::TimeUs origin);

} // namespace montaz::media::detail
