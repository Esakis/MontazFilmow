#include "media/SeekIndex.h"
#include "core/Evaluate.h"
#include "core/Time.h"
#include "core/Trim.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace montaz::media::detail {

bool KeyPacket::matches(const KeyPacket& other) const noexcept
{
    // Po skoku demukser może odtworzyć DTS inaczej, np. przy brakujących DTS w kontenerze.
    return pts == other.pts && (position >= 0 && other.position >= 0
        ? position == other.position : timestamp == other.timestamp);
}

void SeekIndex::append(const VideoFrame& frame, std::optional<KeyPacket> keyPacket,
                       std::int64_t packetPosition)
{
    const auto best = frame.image->best_effort_timestamp;
    append(frame, keyPacket, packetPosition, best == AV_NOPTS_VALUE
        ? std::nullopt : std::optional<std::int64_t>{best});
}

void SeekIndex::appendTiming(const VideoFrame& frame)
{
    append(frame, {}, -1, frame.presentationPts);
}

void SeekIndex::append(const VideoFrame& frame, std::optional<KeyPacket> keyPacket,
                       std::int64_t packetPosition, std::optional<std::int64_t> best)
{
    const auto index = frames_.size();
    const bool cleanProgressive = frame.image && !(frame.image->flags & (AV_FRAME_FLAG_INTERLACED
        | AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) && !frame.image->decode_error_flags;
    frames_.push_back({frame.pts, best, frame.presentationUs, frame.duration,
                       packetPosition, frame.keyFrame, cleanProgressive,
                       frame.image && frame.image->pict_type == AV_PICTURE_TYPE_B});
    const auto timedCount = timedFrames_.size();
    try {
        if (frame.presentationUs) {
            timedFrames_.push_back(index);
        }
        // Pozycja z demuksera jednoznacznie odróżnia pakiety o tym samym PTS.
        // Bez niej zachowujemy ostatnią kotwicę z potwierdzoną pozycją.
        if (keyPacket && keyPacket->position >= 0
            && (keys_.empty() || !keys_.back().packet.matches(*keyPacket))) {
            keys_.push_back({index, *keyPacket});
        }
    } catch (...) {
        timedFrames_.resize(timedCount);
        frames_.pop_back();
        throw;
    }
    if (frame.presentationUs && timedCount != 0) {
        const auto previous = timedFrames_[timedCount - 1];
        orderedTimes_ = orderedTimes_ && frame.presentationUs >= timeUs(previous)
            && frame.presentationPts >= pts(previous);
    }
    streamIndex_ = frame.streamIndex;
    timeBase_ = frame.timeBase;
}

std::size_t SeekIndex::findInRange(std::size_t first, std::size_t last,
    std::int64_t offsetUs, core::Submicrosecond startFraction, const core::ProjectFrameSample* sample,
    const core::PreciseTimeUs* exactOffset, bool before) const
{
    if (exactOffset ? *exactOffset == core::PreciseTimeUs{} : offsetUs == 0) {
        return first;
    }

    const auto startPts = *pts(first);
    const auto due = [this, startPts, offsetUs, startFraction, sample, exactOffset, before](std::size_t index) {
        const auto timestamp = *pts(index);
        if (timestamp <= startPts) {
            return true;
        }
        try {
            if (exactOffset) {
                const auto time = core::addTimestampSpan({}, startPts, timestamp, timeBase_.num, timeBase_.den);
                return before ? time < *exactOffset : !(*exactOffset < time);
            }
            const auto time = core::timestampSpanOnTimelineUs(startPts, timestamp, timeBase_.num,
                                                              timeBase_.den, startFraction);
            if (!sample || time != offsetUs) {
                return time <= offsetUs;
            }
        } catch (const std::overflow_error&) {
            return false;
        } catch (const std::invalid_argument&) {
            return false;
        }
        // Gdy całkowite µs są równe, ułamek rozstrzyga, czy obraz już się zaczął.
        const auto boundary = core::addTimestampSpan({0, startFraction}, startPts, timestamp,
                                                     timeBase_.num, timeBase_.den);
        return core::frameIndexAtOrAfter({sample->timeUs, boundary.fraction}, sample->fps)
            <= sample->index;
    };
    const auto begin = std::lower_bound(timedFrames_.begin(), timedFrames_.end(), first);
    const auto end = std::upper_bound(begin, timedFrames_.end(), last);
    if (orderedTimes_) {
        const auto after = std::partition_point(begin, end, due);
        return after == begin ? first : *std::prev(after);
    }
    auto best = first;
    for (auto it = begin; it != end; ++it) {
        if (due(*it) && pts(*it) >= pts(best)) {
            best = *it;
        }
    }
    return best;
}

bool SeekIndex::covers(std::int64_t timeUs) const noexcept
{
    // Równość nie wystarcza: następny obraz może mieć ten sam czas prezentacji.
    return orderedTimes_ && !timedFrames_.empty() && this->timeUs(timedFrames_.back()) > timeUs;
}

const SeekPoint* SeekIndex::keyAtOrBefore(std::size_t index) const noexcept
{
    const auto after = std::upper_bound(keys_.begin(), keys_.end(), index,
        [](std::size_t frame, const SeekPoint& key) { return frame < key.presentationIndex; });
    return after == keys_.begin() ? nullptr : &*std::prev(after);
}

FrameIndexEntry SeekIndex::entry(std::size_t index) const noexcept
{
    const auto& frame = frames_[index];
    FrameIndexEntry result{index, streamIndex_, timeBase_, frame.pts,
        frame.bestEffortTimestamp, frame.presentationUs, frame.duration, frame.keyFrame, {}};
    if (const auto* key = keyAtOrBefore(index)) {
        const auto& packet = key->packet;
        result.seekPoint = FrameSeekPoint{key->presentationIndex, packet.timestamp, packet.position,
            packet.pts == AV_NOPTS_VALUE ? std::nullopt : std::optional<std::int64_t>{packet.pts}};
    }
    return result;
}

std::optional<std::int64_t> SeekIndex::pts(std::size_t index) const noexcept
{
    const auto& frame = frames_[index];
    return frame.bestEffortTimestamp ? frame.bestEffortTimestamp : frame.pts;
}

bool SeekIndex::hasExactProgressivePacket(std::size_t index) const noexcept
{
    const auto& frame = frames_[index];
    return frame.cleanProgressive && frame.packetPosition >= 0 && frame.pts
        && frame.bestEffortTimestamp == frame.pts;
}

SeekIndex::TimeLookup SeekIndex::lookupTime(std::int64_t time, const TimelinePhase* phase,
    const core::PreciseTimeUs* exact, std::int64_t rawOrigin, bool before) const
{
    if (!complete && !covers(time)) {
        if (!error.empty()) {
            return {VideoReadStatus::Error, {}, error};
        }
        return {VideoReadStatus::NoData, {}, {}};
    }
    const auto due = [&](std::int64_t presentationUs, std::int64_t timestamp) {
        if (exact) {
            const core::Stream stream{.startUs = 0, .timeBaseNum = timeBase_.num,
                .timeBaseDen = timeBase_.den, .startPts = rawOrigin};
            const auto time = core::trimFrameTime(stream, presentationUs, timestamp);
            return before ? time < *exact : !(*exact < time);
        }
        if (!phase || time != presentationUs) {
            return presentationUs <= time;
        }
        // Reszta PTS po odjęciu początku używanego przez VideoReader::presentationTime.
        const auto den = std::int64_t{timeBase_.den};
        const auto ticks = (timestamp % den - phase->rawOrigin % den + 2 * den) % den;
        const auto scale = (std::int64_t{timeBase_.num} * 1'000'000) % den;
        const core::Submicrosecond fraction(static_cast<std::uint64_t>(ticks * scale % den),
                                             static_cast<std::uint64_t>(den));
        const auto boundary = core::addPreciseTime({0, phase->startFraction}, {0, fraction});
        const auto& sample = phase->sample;
        const auto borrowUs = sample.index < core::frameIndexAtOrAfter(
            {sample.timeUs, phase->startFraction}, sample.fps) ? std::int64_t{1} : std::int64_t{0};
        if (boundary.wholeUs != borrowUs) {
            return boundary.wholeUs < borrowUs;
        }
        return core::frameIndexAtOrAfter({sample.timeUs, boundary.fraction}, sample.fps) <= sample.index;
    };
    const bool pastEnd = end && due(end->timeUs, end->pts);
    if (size() == 0 || (pastEnd && (exact || phase || end->timeUs > timeUs(size() - 1)))) {
        return {VideoReadStatus::EndOfStream, {}, {}};
    }
    const auto isDue = [&](std::size_t index) {
        return due(*timeUs(index), *pts(index));
    };
    std::optional<std::size_t> target;
    if (orderedTimes_) {
        const auto after = std::partition_point(timedFrames_.begin(), timedFrames_.end(), isDue);
        if (after != timedFrames_.begin()) {
            target = *std::prev(after);
        }
    } else {
        for (const auto index : timedFrames_) {
            if (isDue(index) && (!target || timeUs(*target) <= timeUs(index))) {
                target = index;
            }
        }
    }
    if (!target) {
        if (timedFrames_.empty() || timedFrames_.front() != 0) {
            return {VideoReadStatus::Error, {}, "Brak znaczników czasu na początku obrazu."};
        }
        return {VideoReadStatus::BeforeFirstFrame, {}, {}};
    }
    if (complete && !covers(time) && (!end || pastEnd) && time > timeUs(*target)) {
        return {VideoReadStatus::Error, {}, "Nie można ustalić końca ostatniej klatki obrazu."};
    }
    return {VideoReadStatus::Frame, target, {}};
}

void SeekIndex::boundaryAfter(std::size_t index, FrameIndexResult& result) const
{
    if (index + 1 < size()) {
        const auto following = index + 1;
        if (pts(index) && pts(following) >= pts(index) && timeUs(following)) {
            result.boundary = FrameBoundary{*pts(following), timeBase_, *timeUs(following),
                                            entry(following)};
        }
    } else if (complete) {
        result.boundary = end;
    } else {
        result.status = error.empty() ? VideoReadStatus::NoData : VideoReadStatus::Error;
        result.error = error;
        return;
    }
    if (!result.boundary) {
        result.status = VideoReadStatus::Error;
        result.error = "Nie można ustalić granicy prezentacji po wybranej klatce.";
    }
}

} // namespace montaz::media::detail
