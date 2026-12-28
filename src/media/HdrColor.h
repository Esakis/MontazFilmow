#pragma once

#include "core/Project.h"
#include "media/AvSupport.h"

namespace montaz::media {

[[nodiscard]] inline core::HdrTransfer hdrTransfer(int transfer) noexcept
{
    switch (transfer) {
    case AVCOL_TRC_SMPTE2084: return core::HdrTransfer::Pq;
    case AVCOL_TRC_ARIB_STD_B67: return core::HdrTransfer::Hlg;
    default: return core::HdrTransfer::None;
    }
}

[[nodiscard]] inline core::HdrTransfer hdrTransfer(const core::VideoColor& color) noexcept
{
    const auto transfer = hdrTransfer(color.transfer.value_or(AVCOL_TRC_UNSPECIFIED));
    return transfer == core::HdrTransfer::None ? color.hdr : transfer;
}

[[nodiscard]] inline core::HdrTransfer hdrTransfer(const AVFrame& frame,
                                                  const core::VideoColor& fallback) noexcept
{
    return frame.color_trc == AVCOL_TRC_UNSPECIFIED ? hdrTransfer(fallback) : hdrTransfer(frame.color_trc);
}

[[nodiscard]] inline AVColorTransferCharacteristic avHdrTransfer(core::HdrTransfer transfer) noexcept
{
    switch (transfer) {
    case core::HdrTransfer::Pq: return AVCOL_TRC_SMPTE2084;
    case core::HdrTransfer::Hlg: return AVCOL_TRC_ARIB_STD_B67;
    default: return AVCOL_TRC_UNSPECIFIED;
    }
}

} // namespace montaz::media
