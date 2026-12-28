#pragma once

#include "export/VideoEncoder.h"

#include <stdexcept>
#include <string>

namespace montaz::exporting {

enum class EncoderPreference { Auto, Nvidia, Cpu };
enum class VideoEncodeRoute { Cpu, NvencRam, D3D11Nvenc };

struct GpuExportReport {
    std::uint64_t adapterLuid = 0;
    std::uint64_t decodedSurfaces = 0; // Użycia powierzchni źródłowych, również powtórzenia CFR.
    std::uint64_t decoderSurfaceCopies = 0; // Kopie do tekstury próbkowanej przez VideoPass.
    std::uint64_t compositeFrames = 0;
    std::uint64_t encoderSurfaceWrites = 0;
    std::uint64_t encoderSurfaceCopies = 0; // Konwersja pisze bezpośrednio do powierzchni kodera.
    std::uint64_t hardwareFrames = 0;
    std::uint64_t fullReadbacks = 0; // Pełne odczyty obrazu wykonane przez aplikację.
    std::uint64_t rgbUploads = 0;
    std::uint64_t captionUploads = 0;
    std::uint64_t captionUploadBytes = 0;
};

struct EncoderSettings {
    EncoderPreference preference = EncoderPreference::Cpu;
    // Test może wyłączyć NVENC dla pojedynczego zadania.
    bool allowNvenc = true;
    VideoCodec codec = VideoCodec::H264;
};

struct EncoderReport {
    EncoderPreference preference = EncoderPreference::Cpu;
    std::string name; // Faktycznie otwarty koder FFmpeg.
    std::string parameters;
    std::string fallbackReason; // Przyczyny zmiany trasy kodowania w Auto.
    std::uint64_t encodedFrames = 0; // Klatki przyjęte w tej próbie renderu.
    VideoEncodeRoute route = VideoEncodeRoute::Cpu;
    GpuExportReport gpu;
};

class NvidiaEncoderInitializationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct OpenedVideoEncoder {
    std::unique_ptr<VideoEncoder> encoder;
    EncoderReport report;
};

class EncoderFactory {
public:
    // Zwraca otwarty koder wybranego profilu, gotowy do przyjęcia CpuFrame.
    [[nodiscard]] static OpenedVideoEncoder open(
        const core::Profile& profile, detail::VideoTiming timing,
        EncoderSettings settings = {}, std::stop_token stop = {});
};

} // namespace montaz::exporting
