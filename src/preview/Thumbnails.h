#pragma once

#include "core/Evaluate.h"

#include <QImage>
#include <QString>

#include <stop_token>

namespace montaz::cache { class CacheStore; }

namespace montaz::preview {

inline constexpr int thumbnailWidth = 128;
inline constexpr int thumbnailHeight = 72;

struct ThumbnailResult {
    QImage image;
    QString error;
};

// Czas odczytu przekazany w planie przed skalowaniem i obrotem obrazu.
[[nodiscard]] ThumbnailResult readThumbnail(const core::PlannedClip& clip,
    std::stop_token stop = {});

[[nodiscard]] ThumbnailResult readThumbnail(const core::PlannedClip& clip,
    std::stop_token stop, cache::CacheStore* store, bool* cacheHit = nullptr);

} // namespace montaz::preview
