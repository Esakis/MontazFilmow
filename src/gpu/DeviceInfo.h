#pragma once

#include <QString>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

class QQuickWindow;

namespace montaz::gpu {

enum class Support { Unchecked, Unsupported, Supported };
enum class Override { None, NoHardware, DifferentAdapter, UnsupportedCodec };

struct AdapterInfo {
    QString name;
    quint64 luid = 0;
    quint32 vendorId = 0;
    quint32 deviceId = 0;
    bool software = false;
    bool operator==(const AdapterInfo&) const = default;
};

struct RendererInfo {
    QString backend;
    std::optional<AdapterInfo> adapter;
    Support d3d11 = Support::Unchecked;
    bool operator==(const RendererInfo&) const = default;
};

struct StreamInput {
    std::filesystem::path path;
    int index = -1;
    bool operator==(const StreamInput&) const = default;
};

struct DeviceInfo {
    RendererInfo renderer;
    std::vector<AdapterInfo> adapters;
    std::optional<AdapterInfo> decoderAdapter;
    Support decoder = Support::Unchecked;
    Support nvenc = Support::Unchecked;
    bool nvencEncoderRegistered = false;
    QString codec;
    QString decoderReason;
    QString nvencReason;
};

// Wywołanie podczas renderowania sceny okna.
[[nodiscard]] RendererInfo inspectRenderer(QQuickWindow& window);
// Wywołanie poza wątkiem GUI i poza kolejką klatek podglądu.
[[nodiscard]] DeviceInfo inspectDevice(RendererInfo renderer, const StreamInput& stream,
                                       const std::atomic_bool& cancelled);

} // namespace montaz::gpu
