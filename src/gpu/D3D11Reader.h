#pragma once

#include "media/VideoReader.h"

#include <cstdint>
#include <memory>

struct ID3D11Device;
struct ID3D11Texture2D;

namespace montaz::gpu {

enum class D3D11Output { Surface, Readback };
enum class DecodeBackend { Cpu, D3D11VA };

struct D3D11Options {
    // Przy przekazanym urządzeniu 0 oznacza odczyt LUID z tego urządzenia.
    std::uint64_t adapterLuid = 0;
    // Opcjonalne urządzenie renderera. Podczas open() czytnik przejmuje własną referencję COM.
    ID3D11Device* device = nullptr;
    bool primaryPreviewIndex = false;
    std::stop_token openRequest;
    bool requireHardware = false;
    // Uchwyt kopii roboczej współdzieli usunięcie z zarządcą pamięci podręcznej.
    bool shareDelete = false;
};

struct D3D11Surface {
    std::shared_ptr<const AVFrame> frame;
    ID3D11Texture2D* texture = nullptr;
    unsigned arraySlice = 0;
};

[[nodiscard]] std::optional<D3D11Surface> d3d11Surface(const media::VideoFrame& frame) noexcept;

// Synchroniczny czytnik dla wątku pracownika. Domyślne open() korzysta z CPU.
class D3D11Reader {
public:
    D3D11Reader();
    ~D3D11Reader();

    [[nodiscard]] media::VideoOpenResult open(const std::filesystem::path& path,
        std::optional<int> streamIndex = {}, std::optional<D3D11Options> hardware = {},
        std::stop_token shutdown = {});
    // Surface zwraca NoData, gdy odbiorcy trzymają osiem powierzchni. Zwolnienie
    // odwołania pozwala ponowić operację. CPU zwraca obraz w RAM w obu trybach.
    [[nodiscard]] media::VideoReadResult seek(std::int64_t timeUs,
        D3D11Output output = D3D11Output::Surface, std::stop_token request = {});
    [[nodiscard]] media::VideoReadResult next(D3D11Output output = D3D11Output::Surface);
    [[nodiscard]] media::VideoReadResult readPlanned(const core::PlannedClip& clip,
        D3D11Output output = D3D11Output::Surface, std::stop_token request = {},
        media::SeekPreroll preroll = media::SeekPreroll::Full);
    [[nodiscard]] media::VideoReadResult seekByIndex(std::uint64_t index,
        D3D11Output output = D3D11Output::Surface, std::stop_token request = {});
    [[nodiscard]] std::optional<std::int64_t> indexedFrameCount() const noexcept;
    [[nodiscard]] std::optional<std::int64_t> indexedEndUs() const noexcept;
    void close() noexcept;

    [[nodiscard]] DecodeBackend backend() const noexcept;
    [[nodiscard]] std::optional<std::uint64_t> adapterLuid() const noexcept;
    // Udane transfery D3D11VA do RAM od open(). Odczyty CPU licznika nie zmieniają.
    [[nodiscard]] std::uint64_t readbackCount() const noexcept;
    [[nodiscard]] const std::string& fallbackReason() const noexcept;
    [[nodiscard]] bool hardwareFailure() const noexcept;
    void simulateDeviceLoss() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
    bool hardwareOpenFailure_ = false;
};

} // namespace montaz::gpu
