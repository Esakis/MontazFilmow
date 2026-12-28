#pragma once

#include <functional>
#include <cstdint>
#include <memory>
#include <span>

struct AVCodecContext;
struct AVPacket;

namespace montaz::exporting {

// Synchroniczny koder AAC-LC, 192 kb/s, 48 kHz, stereo. Wejście to
// przeplatane próbki float L/R od pozycji zero, w blokach dowolnej długości.
// Pakiety mają znaczniki próbek, w tym ujemny PTS/DTS primingu.
class AudioEncoder {
public:
    using PacketSink = std::function<void(AVPacket&)>;

    AudioEncoder();
    ~AudioEncoder();

    [[nodiscard]] const AVCodecContext& context() const noexcept;
    [[nodiscard]] std::uint64_t inputCalls() const noexcept;
    [[nodiscard]] int frameSize() const noexcept;
    void encode(std::span<const float> samples, const PacketSink& sink);
    // Opróżnia FIFO i koder. Odbiorca może przejąć zawartość pakietu.
    // Błędy są zgłaszane wyjątkami. Po błędzie należy porzucić przebieg.
    void finish(const PacketSink& sink);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace montaz::exporting
