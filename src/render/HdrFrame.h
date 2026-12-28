#pragma once

#include "media/HdrColor.h"

#include <stop_token>

namespace montaz::render {

// Rozmiar określa etap próbkowania używany przez kompozytor SDR.
[[nodiscard]] media::AvFrame mapHdrToRec709(const AVFrame& input, const core::VideoColor& fallback,
                                           int width, int height, core::HdrTransfer transfer);

// Pusty input przedstawia lukę na osi. Geometria i SAR odpowiadają kompozycji V1.
[[nodiscard]] media::AvFrame renderHdrFrame(const AVFrame* input, const core::Stream& stream,
    const core::Profile& profile, int rotationDegrees, core::HdrTransfer transfer, std::stop_token stop);

} // namespace montaz::render
