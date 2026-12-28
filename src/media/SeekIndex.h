#pragma once

#include "media/FrameIndex.h"
#include "core/Time.h"

#include <vector>

namespace montaz::media::detail {

struct KeyPacket {
    std::int64_t timestamp; // DTS, a gdy go brakuje, PTS w podstawie czasu strumienia.
    std::int64_t position;  // Pozycja z demuksera, -1 przy braku danych.
    std::int64_t pts;

    [[nodiscard]] bool matches(const KeyPacket& other) const noexcept;
};

struct SeekPoint {
    std::size_t presentationIndex;
    KeyPacket packet;
};

struct TimelinePhase {
    const core::ProjectFrameSample& sample;
    core::Submicrosecond startFraction;
    std::int64_t rawOrigin;
};

// Metadane w kolejności prezentacji. Skan może kończyć się w dowolnym miejscu.
class SeekIndex {
public:
    void append(const VideoFrame& frame, std::optional<KeyPacket> keyPacket,
                std::int64_t packetPosition);
    void appendTiming(const VideoFrame& frame);
    [[nodiscard]] bool covers(std::int64_t timeUs) const noexcept;
    [[nodiscard]] std::size_t findInRange(std::size_t first, std::size_t last,
        std::int64_t offsetUs, core::Submicrosecond startFraction,
        const core::ProjectFrameSample* sample = nullptr,
        const core::PreciseTimeUs* exactOffset = nullptr, bool before = false) const;
    [[nodiscard]] const SeekPoint* keyAtOrBefore(std::size_t index) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return frames_.size(); }
    [[nodiscard]] FrameIndexEntry entry(std::size_t index) const noexcept;
    [[nodiscard]] std::optional<std::int64_t> pts(std::size_t index) const noexcept;
    [[nodiscard]] std::int64_t packetPosition(std::size_t index) const noexcept
    {
        return frames_[index].packetPosition;
    }
    [[nodiscard]] bool hasExactProgressivePacket(std::size_t index) const noexcept;
    [[nodiscard]] bool isBPicture(std::size_t index) const noexcept { return frames_[index].bPicture; }
    [[nodiscard]] std::optional<std::int64_t> timeUs(std::size_t index) const noexcept
    {
        return frames_[index].presentationUs;
    }

    struct TimeLookup {
        VideoReadStatus status;
        std::optional<std::size_t> index;
        std::string error;
    };
    [[nodiscard]] TimeLookup lookupTime(std::int64_t timeUs, const TimelinePhase* phase = nullptr,
        const core::PreciseTimeUs* exact = nullptr, std::int64_t rawOrigin = 0, bool before = false) const;
    void boundaryAfter(std::size_t index, FrameIndexResult& result) const;

    std::optional<FrameBoundary> end;
    bool complete = false;
    std::string error;

private:
    void append(const VideoFrame& frame, std::optional<KeyPacket> keyPacket,
                std::int64_t packetPosition, std::optional<std::int64_t> best);
    struct FrameTime {
        std::optional<std::int64_t> pts;
        std::optional<std::int64_t> bestEffortTimestamp;
        std::optional<std::int64_t> presentationUs;
        std::optional<std::int64_t> duration;
        std::int64_t packetPosition;
        bool keyFrame;
        bool cleanProgressive;
        bool bPicture;
    };

    std::vector<FrameTime> frames_;
    std::vector<SeekPoint> keys_;
    std::vector<std::size_t> timedFrames_;
    bool orderedTimes_ = true;
    int streamIndex_ = -1;
    AVRational timeBase_{0, 1};
};

} // namespace montaz::media::detail
