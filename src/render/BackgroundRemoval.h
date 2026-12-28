#pragma once

#include <cstddef>

struct AVFrame;
namespace montaz::core { struct BackgroundRemoval; }

namespace montaz::render {

inline constexpr int maxBackgroundExtent = 8192;
inline constexpr int maxBackgroundPixels = 4096 * 2304;
// BGRA z wyrównaniem wierszy i dopełnieniem FFmpeg oraz bufory tensorów.
inline constexpr std::size_t backgroundScratchBytes = maxBackgroundPixels * 4ULL + 4ULL * 1024 * 1024;

// Obraz BGRA jest prywatną, zapisywalną klatką w dodatnim układzie wierszy.
// Komunikat oznacza pominięcie maski. Klatka pozostaje wtedy bez zmian.
[[nodiscard]] const char* applyBackgroundMask(AVFrame& image, const core::BackgroundRemoval& settings,
                                              double cosine, double sine);

} // namespace montaz::render
