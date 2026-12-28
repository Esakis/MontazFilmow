#include "render/Geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace montaz::render {
namespace {

struct Rotation {
    double cosine;
    double sine;
};

Rotation clockwiseRotation(int degrees)
{
    switch (degrees) {
    case 0: return {1, 0};
    case 90: return {0, 1};
    case 180: return {-1, 0};
    case 270: return {0, -1};
    default:
        const double radians = degrees * std::numbers::pi / 180;
        return {std::cos(radians), std::sin(radians)};
    }
}

int rasterExtent(double extent, int limit)
{
    return static_cast<int>(std::round(std::clamp(extent, 1.0, static_cast<double>(limit))));
}

} // namespace

FrameGeometry frameGeometry(int sourceWidth, int sourceHeight, int sarNum, int sarDen,
                            int rotationDegrees, int canvasWidth, int canvasHeight, core::Fit fit,
                            bool snapToPixels)
{
    if (sourceWidth <= 0 || sourceHeight <= 0 || canvasWidth <= 0 || canvasHeight <= 0) {
        throw std::invalid_argument("Wymiary obrazu i płótna muszą być dodatnie.");
    }
    if (sarNum < 0 || sarDen <= 0) {
        throw std::invalid_argument("Nieprawidłowe proporcje piksela źródłowego.");
    }

    const int degrees = (rotationDegrees % 360 + 360) % 360;
    const auto [cosine, sine] = clockwiseRotation(degrees);
    const double displayWidth = sarNum == 0 ? sourceWidth
        : static_cast<double>(sourceWidth) * sarNum / sarDen;
    const double displayHeight = sourceHeight;
    const double boundsWidth = std::abs(cosine) * displayWidth + std::abs(sine) * displayHeight;
    const double boundsHeight = std::abs(sine) * displayWidth + std::abs(cosine) * displayHeight;
    const bool cover = fit == core::Fit::Cover;
    // Przy wypełnianiu wszystkie rogi płótna muszą leżeć w obróconym obrazie.
    const double scale = cover
        ? std::max((std::abs(cosine) * canvasWidth + std::abs(sine) * canvasHeight) / displayWidth,
                   (std::abs(sine) * canvasWidth + std::abs(cosine) * canvasHeight) / displayHeight)
        : std::min(canvasWidth / boundsWidth, canvasHeight / boundsHeight);
    constexpr int maxExtent = std::numeric_limits<int>::max();
    const int width = rasterExtent(boundsWidth * scale, cover ? maxExtent : canvasWidth);
    const int height = rasterExtent(boundsHeight * scale, cover ? maxExtent : canvasHeight);

    double scaledWidth = displayWidth * scale;
    double scaledHeight = displayHeight * scale;
    if (snapToPixels && degrees % 90 == 0) {
        // Dla pełnych ćwierćobrotów środek każdego piksela trafia w środek piksela.
        const bool swapAxes = degrees % 180 != 0;
        if (scaledWidth <= maxExtent) {
            scaledWidth = swapAxes ? height : width;
        }
        if (scaledHeight <= maxExtent) {
            scaledHeight = swapAxes ? width : height;
        }
    }

    return {(canvasWidth - width) / 2, (canvasHeight - height) / 2, width, height,
            scaledWidth, scaledHeight, degrees, cosine, sine};
}

FrameGeometry containGeometry(int sourceWidth, int sourceHeight, int sarNum, int sarDen,
                              int rotationDegrees, int canvasWidth, int canvasHeight)
{
    return frameGeometry(sourceWidth, sourceHeight, sarNum, sarDen, rotationDegrees,
                         canvasWidth, canvasHeight, core::Fit::Contain);
}

FrameGeometry coverGeometry(int sourceWidth, int sourceHeight, int sarNum, int sarDen,
                            int rotationDegrees, int canvasWidth, int canvasHeight)
{
    return frameGeometry(sourceWidth, sourceHeight, sarNum, sarDen, rotationDegrees,
                         canvasWidth, canvasHeight, core::Fit::Cover);
}

} // namespace montaz::render
