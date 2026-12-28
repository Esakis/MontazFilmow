#pragma once

#include "core/Lut3D.h"

#include <QString>
#include <QUrl>

namespace montaz::storage {

struct CubeLutResult {
    core::ClipLut lut;
    QString error;
};

[[nodiscard]] CubeLutResult loadCubeLut(const QUrl& file);

} // namespace montaz::storage
