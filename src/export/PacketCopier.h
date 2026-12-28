#pragma once

#include "core/Project.h"

#include <memory>
#include <stdexcept>
#include <stop_token>

struct AVPacket;

namespace montaz::exporting {

class Mp4Muxer;
class RenderJob;

class CopyTimestampError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Czyta pakiety w kolejności dekodowania. Konstrukcja dostępna dla RenderJob
// po sprawdzeniu strumienia przez ExportPlanner.
class PacketCopier {
public:
    ~PacketCopier();
    [[nodiscard]] int addStream(Mp4Muxer& muxer) const;
    [[nodiscard]] bool next(AVPacket& packet);

private:
    friend class RenderJob;
    enum class Kind { Video, Audio };
    PacketCopier(const core::Project& project, Kind kind, core::PreciseTimeUs endTime,
                 std::stop_token stop);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace montaz::exporting
