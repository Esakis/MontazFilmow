#pragma once

namespace montaz::exporting {

enum class VideoCodec { H264, Hevc, Av1 };

[[nodiscard]] constexpr const char* videoCodecName(VideoCodec codec) noexcept
{
    switch (codec) {
    case VideoCodec::H264: return "H.264";
    case VideoCodec::Hevc: return "HEVC";
    case VideoCodec::Av1: return "AV1";
    }
    return nullptr;
}

} // namespace montaz::exporting
