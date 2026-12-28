#pragma once

#include <array>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace montaz::media {

struct AvLibraryVersion {
    std::string_view name;
    // Numery w formacie AV_VERSION_INT(major, minor, micro).
    unsigned headerVersion;
    unsigned runtimeVersion;

    [[nodiscard]] bool majorMatches() const noexcept;
};

[[nodiscard]] std::array<AvLibraryVersion, 6> avLibraryVersions() noexcept;

// Zwracają wskaźnik należący do FFmpeg albo nullptr, gdy brakuje kodeka.
[[nodiscard]] const AVCodec* findH264Decoder() noexcept;
[[nodiscard]] const AVCodec* findAacEncoder() noexcept;
[[nodiscard]] std::string avError(std::string_view operation, int errorCode);

struct AvInputDeleter {
    void operator()(AVFormatContext* context) const noexcept;
    bool ownsSharedFileIo = false;
};

struct AvDecoderDeleter {
    void operator()(AVCodecContext* context) const noexcept;
};

struct AvFrameDeleter {
    void operator()(AVFrame* frame) const noexcept;
};

struct AvPacketDeleter {
    void operator()(AVPacket* packet) const noexcept;
};

using AvInput = std::unique_ptr<AVFormatContext, AvInputDeleter>;
using AvDecoder = std::unique_ptr<AVCodecContext, AvDecoderDeleter>;
using AvFrame = std::unique_ptr<AVFrame, AvFrameDeleter>;
using AvPacket = std::unique_ptr<AVPacket, AvPacketDeleter>;

class AvInputError : public std::runtime_error {
public:
    AvInputError(std::string_view operation, int errorCode);
    [[nodiscard]] int code() const noexcept { return errorCode_; }

private:
    int errorCode_;
};

// Funkcje tworzące uchwyty zwracają gotowy obiekt albo zgłaszają std::runtime_error.
// openInput odczytuje nagłówek samodzielnego, lokalnego pliku.
// Błędy wejścia zgłasza jako AvInputError. Analizę strumieni wykonuje wywołujący.
// Optional process-wide observer. The callback runs on the opening thread.
using InputOpenObserver = std::function<void(const std::string&)>;
void setInputOpenObserver(InputOpenObserver observer);

[[nodiscard]] AvInput openInput(const std::string& utf8Path);
[[nodiscard]] AvDecoder openDecoder(const AVCodecParameters& parameters,
                                    AVRational packetTimeBase = {0, 1});
[[nodiscard]] AvDecoder openSoftwareDecoder(const AVCodecParameters& parameters,
                                            AVRational packetTimeBase);
[[nodiscard]] AvFrame makeFrame();
[[nodiscard]] AvPacket makePacket();

namespace detail {

inline constexpr char mp4VideoRateTag[] = "montazfilmow.video_rate";

[[nodiscard]] AvInput openInterruptibleInput(const std::string& utf8Path,
                                             AVIOInterruptCB interrupt,
                                             bool shareDelete = false);
[[nodiscard]] AvDecoder openSoftwareDecoderWithFlags(const AVCodecParameters& parameters,
                                                     AVRational packetTimeBase, int codecFlags,
                                                     int threads = 1);

} // namespace detail

} // namespace montaz::media
