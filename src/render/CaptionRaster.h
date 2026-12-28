#pragma once

#include "core/Project.h"

#include <QImage>
#include <QSize>

#include <span>

namespace montaz::render {

[[nodiscard]] bool captionHasInk(const core::Cue& cue);

// Nakładka ARGB z premultiplikowaną alfą, w pikselach kadru.
// Pusty obraz oznacza brak tekstu do narysowania. Tekst wymaga QGuiApplication.
[[nodiscard]] QImage rasterizeCaptions(QSize size, std::span<const core::Cue> captions);

} // namespace montaz::render
