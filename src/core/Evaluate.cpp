#include "core/Evaluate.h"
#include "core/TransformAnimation.h"
#include "core/CueAnchor.h"
#include "core/Trim.h"
#include "core/Validate.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace montaz::core {
namespace {

Id sourceKey(Id id)
{
    // Po validateProject identyfikatory zawierają wyłącznie znaki UUID.
    for (char& digit : id) {
        if (digit >= 'A' && digit <= 'F') {
            digit = static_cast<char>(digit - 'A' + 'a');
        }
    }
    return id;
}

constexpr std::size_t trackIndex(TrackKind kind) noexcept
{
    return static_cast<std::size_t>(kind);
}

constexpr std::array audioTracks{TrackKind::Original, TrackKind::Music, TrackKind::Voice};

struct ClipRange {
    const Clip* clip;
    const Source* source;
    const Stream* stream;
    PreciseTimeUs end;
    Rate rate;
    std::optional<ClipTrimTiming> reverseTiming;

    [[nodiscard]] TimeUs startUs() const noexcept { return clip->startUs; }
    [[nodiscard]] PreciseTimeUs start() const noexcept { return {clip->startUs, clip->startFraction}; }
};

struct TrackRanges {
    const Track* track = nullptr;
    std::vector<ClipRange> clips;
    bool exactBounds = false;

    [[nodiscard]] const ClipRange* activeAt(TimeUs tUs, std::optional<std::int64_t> frameIndex,
                                           Rate fps) const
    {
        if (track->muted) {
            return nullptr;
        }
        const PreciseTimeUs time{tUs, {}};
        const auto next = frameIndex ? std::ranges::upper_bound(clips, *frameIndex, {},
            [fps](const ClipRange& range) {
                return frameIndexAtOrAfter(range.start(), fps);
            }) : std::ranges::upper_bound(clips, time, std::less<PreciseTimeUs>{}, &ClipRange::start);
        if (!frameIndex && !exactBounds) {
            if (next != clips.begin()) {
                const auto& candidate = *std::prev(next);
                if (candidate.clip->trimTiming && time < candidate.end) {
                    return &candidate;
                }
            }
            // Zwykłe klipy w zapytaniu TimeUs używają całkowitych granic.
            // Dokładny początek kolejnego klipu może mieć tę samą część całkowitą.
            if (next != clips.end() && next->startUs() == tUs) {
                const auto after = std::ranges::upper_bound(next, clips.end(), tUs, {}, &ClipRange::startUs);
                const auto& candidate = *std::prev(after);
                if (!candidate.clip->trimTiming && tUs < candidate.end.wholeUs) {
                    return &candidate;
                }
            }
        }
        if (next == clips.begin()) {
            return nullptr;
        }
        const ClipRange& candidate = *std::prev(next);
        const bool active = frameIndex ? *frameIndex < frameIndexAtOrAfter(candidate.end, fps)
            : exactBounds ? time < candidate.end : tUs < candidate.end.wholeUs;
        return active ? &candidate : nullptr;
    }
};

PlannedClip planClip(const ClipRange& range, const Track& track, TimeUs tUs,
                     std::optional<std::int64_t> frameIndex, Rate fps)
{
    const Clip& clip = *range.clip;
    const Source& source = *range.source;
    // Przeniesienie ułamka na osi może dodać mikrosekundę do długości
    // klipu. Pozycja A/V we wspólnej bazie nadal należy do [inUs, outUs).
    const bool exactRange = clip.frameRange && range.rate.numerator() == range.rate.denominator();
    // Przy odejmowaniu dokładnego początku klipu zachowaj fazę klatki projektu.
    const bool borrow = frameIndex && clip.startFraction.numerator() != 0
        && !exactRange && (clip.rateNum == clip.rateDen || tUs == range.end.wholeUs)
        && *frameIndex < frameIndexAtOrAfter({tUs, clip.startFraction}, fps);
    const TimeUs elapsed = tUs - clip.startUs - borrow;
    const auto anchor = clip.sourceAnchor.value_or(ClipSourceAnchor{clip.inUs, 0});
    TimeUs sourceUs = clip.trimTiming ? clip.inUs : exactRange
        ? clip.inUs + std::min(elapsed, clip.outUs - clip.inUs - 1)
        : anchor.inUs + sourceOffsetUs(anchor.elapsedUs + elapsed, range.rate);
    std::optional<PreciseTimeUs> exactOffset;
    std::optional<PreciseTimeUs> exactSourceTime;
    const auto& timing = range.reverseTiming ? range.reverseTiming : clip.trimTiming;
    if (timing) {
        const auto time = frameIndex ? preciseFrameStart(*frameIndex, fps) : PreciseTimeUs{tUs, {}};
        const auto fromStart = std::max(PreciseTimeUs{},
            subtractPreciseTime(time, {clip.startUs, clip.startFraction}));
        const auto offset = scalePreciseTime(fromStart, range.rate);
        const auto sourceTime = clip.reversed
            ? std::max(timing->sourceIn, subtractPreciseTime(timing->sourceOut, offset))
            : addPreciseTime(timing->sourceIn, offset);
        sourceUs = sourceTime.wholeUs;
        if (track.kind == TrackKind::Video) {
            if (clip.frameRange) {
                exactOffset = subtractPreciseTime(sourceTime, timing->frameIn);
            } else {
                exactSourceTime = sourceTime;
            }
        }
    }
    return {
        .clipId = clip.id,
        .sourceId = source.id,
        .trackId = track.id,
        .track = track.kind,
        .linkId = clip.linkId,
        .sourcePath = source.path,
        .availability = source.availability,
        .stream = *range.stream,
        .sourceUs = clip.freezeFrame ? clip.freezeFrame->source.frame.timeUs : sourceUs,
        .startUs = clip.startUs,
        .endUs = range.end.wholeUs,
        .inUs = clip.inUs,
        .outUs = clip.outUs,
        .rate = range.rate,
        .frameRange = clip.frameRange,
        .startFraction = clip.startFraction,
        .frameRangeOffsetUs = clip.frameRange
            ? (exactOffset ? exactOffset->wholeUs
                : exactRange ? (clip.inUs - clip.frameRange->in.timeUs) + elapsed
                          : sourceUs - clip.frameRange->in.timeUs)
            : 0,
        .videoSample = track.kind == TrackKind::Video && !timing && !clip.freezeFrame
            && clip.rateNum == clip.rateDen && frameIndex
            ? std::optional{ProjectFrameSample{*frameIndex, tUs, fps}} : std::nullopt,
        .exactFrameRangeOffset = exactOffset,
        .fileStamp = source.fileStamp ? source.fileStamp : source.stillFileStamp,
        .exactSourceTime = exactSourceTime,
        .isStill = source.isStill,
        .beforeSourceBoundary = clip.reversed,
        .frozenFrame = clip.freezeFrame ? std::optional{clip.freezeFrame->source} : std::nullopt,
    };
}

PlannedClip planHeldFrame(const ClipRange& range, const Track& track, bool first, Rate fps)
{
    auto plan = planClip(range, track, range.startUs(), {}, fps);
    if (plan.frozenFrame) {
        return plan;
    }
    const auto& clip = *range.clip;
    const auto& timing = range.reverseTiming ? range.reverseTiming : clip.trimTiming;
    // Pierwszy i ostatni obraz przejścia odnoszą się do kierunku na osi.
    const bool sourceFirst = first != clip.reversed;
    plan.beforeSourceBoundary = !sourceFirst;
    if (const auto& frames = clip.frameRange) {
        auto boundary = PreciseTimeUs{(sourceFirst ? clip.inUs : clip.outUs) - frames->in.timeUs, {}};
        if (timing) {
            boundary = subtractPreciseTime(sourceFirst ? timing->sourceIn : timing->sourceOut, timing->frameIn);
        } else if (!sourceFirst && clip.outUs == frames->end.timeUs) {
            boundary = addTimestampSpan({}, *frames->in.presentationPts, frames->end.pts,
                                        frames->timeBaseNum, frames->timeBaseDen);
        }
        plan.exactFrameRangeOffset = boundary;
    } else {
        const auto sourceOut = timing ? timing->sourceOut
            : clip.metadataSourceEnd && clip.metadataSourceEnd->wholeUs == clip.outUs
                ? *clip.metadataSourceEnd : PreciseTimeUs{clip.outUs, {}};
        if (sourceFirst) {
            plan.exactSourceTime = timing ? timing->sourceIn : PreciseTimeUs{clip.inUs, {}};
            plan.heldFirstFrameLimit = sourceOut;
        } else {
            plan.exactSourceTime = sourceOut;
        }
        plan.sourceUs = plan.exactSourceTime->wholeUs;
    }
    return plan;
}

double timeFromCut(PreciseTimeUs time, PreciseTimeUs cut)
{
    return static_cast<double>(time.wholeUs - cut.wholeUs)
        + double(time.fraction.numerator()) / time.fraction.denominator()
        - double(cut.fraction.numerator()) / cut.fraction.denominator();
}

struct IndexedTransition {
    const ClipRange* from;
    const ClipRange* to;
    const VideoTransition* transition;
};

struct IndexedCue {
    const Cue* cue;
    CueRange range;
    PreciseTimeUs maxEnd;
};

// Środek każdego podzakresu przechowuje maksimum końców całego podzakresu.
// Napisy mogą się nakładać, także gdy krótszy napis mieści się w dłuższym.
PreciseTimeUs indexCues(std::span<IndexedCue> ranges)
{
    if (ranges.empty()) {
        return {};
    }
    const std::size_t middle = ranges.size() / 2;
    IndexedCue& node = ranges[middle];
    node.maxEnd = std::max({
        node.range.end,
        indexCues(ranges.first(middle)),
        indexCues(ranges.subspan(middle + 1)),
    });
    return node.maxEnd;
}

void appendActiveCues(std::span<const IndexedCue> ranges, PreciseTimeUs time, std::vector<Cue>& captions)
{
    if (ranges.empty() || time < ranges.front().range.start) {
        return;
    }
    const std::size_t middle = ranges.size() / 2;
    const IndexedCue& node = ranges[middle];
    if (!(time < node.maxEnd)) {
        return;
    }
    appendActiveCues(ranges.first(middle), time, captions);
    if (!(time < node.range.start) && time < node.range.end) {
        auto& caption = captions.emplace_back(*node.cue);
        if (caption.anchor) {
            caption.startUs = node.range.start.wholeUs;
            caption.startFraction = node.range.start.fraction;
            caption.endUs = node.range.end.wholeUs;
            caption.endFraction = node.range.end.fraction;
        }
    }
    appendActiveCues(ranges.subspan(middle + 1), time, captions);
}

} // namespace

struct ProjectEvaluator::Index {
    explicit Index(const Project& project)
        : snapshot(project)
    {
        if (const auto validation = validateProject(snapshot); !validation) {
            throw std::invalid_argument(validation.error);
        }

        for (const Track& track : snapshot.tracks) {
            tracks[trackIndex(track.kind)].track = &track;
        }

        std::unordered_map<Id, const Source*> sources;
        sources.reserve(snapshot.sources.size());
        for (const Source& source : snapshot.sources) {
            sources.emplace(sourceKey(source.id), &source);
        }
        const auto indexClip = [&](const Clip& clip, TrackRanges& lane) {
            const Source* source = sources.at(sourceKey(clip.sourceId));
            const auto stream = std::ranges::find(source->streams, clip.streamIndex, &Stream::index);
            const PreciseTimeUs end = clipEndTime(clip);
            std::optional<ClipTrimTiming> reverseTiming;
            if (clip.reversed) {
                const auto timingStream = clip.frameRange
                    ? std::ranges::find(source->streams, clip.frameRange->streamIndex, &Stream::index) : stream;
                reverseTiming = trimTimingForRate(clip, *source, *timingStream);
            }
            lane.clips.push_back({
                &clip, source, &*stream, end, Rate(clip.rateNum, clip.rateDen), reverseTiming,
            });
            endTime = std::max(endTime, end);
        };
        for (const Clip& clip : snapshot.clips) {
            indexClip(clip, tracks[trackIndex(clip.track)]);
            if (clip.freezeFrame) {
                tracks[trackIndex(TrackKind::Video)].exactBounds = true;
            }
        }
        for (std::size_t i = 0; i < layers.size(); ++i) {
            auto& lane = layers[i];
            lane.track = &layerTracks[i];
            lane.exactBounds = true;
            for (const Clip& clip : snapshot.videoLayers[i]) {
                indexClip(clip, lane);
            }
            std::ranges::sort(lane.clips, std::less<PreciseTimeUs>{}, &ClipRange::start);
        }
        for (TrackRanges& track : tracks) {
            std::ranges::sort(track.clips, std::less<PreciseTimeUs>{}, &ClipRange::start);
        }

        std::unordered_map<Id, const VideoTransition*> outgoing;
        for (const auto& transition : snapshot.videoTransitions) {
            outgoing.emplace(transition.fromId, &transition);
        }
        const auto& video = tracks[trackIndex(TrackKind::Video)].clips;
        for (std::size_t i = 1; i < video.size() && !outgoing.empty(); ++i) {
            const auto& from = video[i - 1];
            const auto& to = video[i];
            const auto found = outgoing.find(from.clip->id);
            if (found == outgoing.end()) {
                continue;
            }
            const auto& transition = *found->second;
            if (transition.toId != to.clip->id || transition.kind < 1 || transition.kind > 4
                || transition.durationUs < minVideoTransitionUs
                || transition.durationUs > videoTransitionLimit(*from.clip, *to.clip)) {
                continue;
            }
            if (transition.kind != 4) {
                transitions.push_back({&from, &to, &transition});
            }
            if (transition.fadeAudio || transition.kind == 4) {
                if (from.clip->linkId) {
                    audioOut.emplace(sourceKey(*from.clip->linkId), TransitionAudioFade{to.start(), transition.durationUs});
                }
                if (to.clip->linkId) {
                    audioIn.emplace(sourceKey(*to.clip->linkId), TransitionAudioFade{to.start(), transition.durationUs});
                }
            }
        }

        cues.reserve(snapshot.cues.size());
        for (const Cue& cue : snapshot.cues) {
            if (const auto range = visibleCueRange(snapshot, cue)) {
                cues.push_back({&cue, *range, {}});
            }
        }
        std::stable_sort(cues.begin(), cues.end(), [](const IndexedCue& left, const IndexedCue& right) {
            return left.range.start < right.range.start;
        });
        endTime = std::max(endTime, indexCues(cues));
    }

    const Project snapshot;
    std::array<TrackRanges, trackIndex(TrackKind::Captions) + 1> tracks{};
    // Plan korzysta z istniejącego odwzorowania czasu dla strumienia obrazu.
    std::array<Track, 2> layerTracks{Track{TrackKind::Video, {}}, Track{TrackKind::Video, {}}};
    std::array<TrackRanges, 2> layers{};
    std::vector<IndexedTransition> transitions;
    std::unordered_map<Id, TransitionAudioFade> audioIn;
    std::unordered_map<Id, TransitionAudioFade> audioOut;
    std::vector<IndexedCue> cues;
    PreciseTimeUs endTime;
};

ProjectEvaluator::ProjectEvaluator(const Project& project)
    : index_(std::make_shared<const Index>(project))
{
}

TimeUs ProjectEvaluator::endUs() const noexcept
{
    return endTime().wholeUs;
}

PreciseTimeUs ProjectEvaluator::endTime() const noexcept
{
    return index_ ? index_->endTime : PreciseTimeUs{};
}

std::array<std::vector<AudioClipRange>, 3> ProjectEvaluator::audioClips() const
{
    std::array<std::vector<AudioClipRange>, audioTracks.size()> result;
    if (index_) {
        for (std::size_t i = 0; i < audioTracks.size(); ++i) {
            const auto& track = index_->tracks[trackIndex(audioTracks[i])];
            if (!track.track->muted) {
                result[i].reserve(track.clips.size());
                for (const ClipRange& range : track.clips) {
                    std::optional<std::int64_t> frameOriginPts;
                    if (const auto& frames = range.clip->frameRange) {
                        const auto video = std::ranges::find(range.source->streams,
                            frames->streamIndex, &Stream::index);
                        // Ten sam punkt odniesienia co przy zapisie timeUs z PTS.
                        frameOriginPts = video->startUs ? video->startPts : std::optional<std::int64_t>{0};
                    }
                    const auto fade = [&](const auto& fades) -> std::optional<TransitionAudioFade> {
                        if (audioTracks[i] == TrackKind::Original && range.clip->linkId) {
                            const auto found = fades.find(sourceKey(*range.clip->linkId));
                            if (found != fades.end()) {
                                return found->second;
                            }
                        }
                        return {};
                    };
                    result[i].push_back({*range.clip, range.source->path, range.end, frameOriginPts,
                                         range.source->availability, range.source->fileStamp,
                                         fade(index_->audioIn), fade(index_->audioOut)});
                }
            }
        }
    }
    return result;
}

std::optional<FramePlan> ProjectEvaluator::evaluate(TimeUs tUs) const
{
    if (!index_ || tUs < 0) {
        return std::nullopt;
    }
    const bool exactEnd = index_->snapshot.hasVideoLayers()
        || index_->tracks[trackIndex(TrackKind::Video)].exactBounds;
    if (exactEnd ? !(PreciseTimeUs{tUs, {}} < endTime()) : tUs >= endUs()) {
        return std::nullopt;
    }
    return evaluateAt(tUs, std::nullopt);
}

std::optional<FramePlan> ProjectEvaluator::evaluateFrame(std::int64_t frameIndex) const
{
    if (!index_ || frameIndex < 0) {
        return std::nullopt;
    }
    const auto& profile = index_->snapshot.profile;
    const Rate fps(profile.fpsNum, profile.fpsDen);
    if (frameIndex >= frameIndexAtOrAfter(endTime(), fps)) {
        return std::nullopt;
    }
    return evaluateAt(frameStartUs(frameIndex, fps), frameIndex);
}

std::optional<FramePlan> ProjectEvaluator::evaluateAt(
    TimeUs tUs, std::optional<std::int64_t> frameIndex) const
{
    FramePlan plan{tUs, index_->snapshot.profile, {}, {}, {}};
    const Rate fps(plan.profile.fpsNum, plan.profile.fpsDen);
    const auto& tracks = index_->tracks;
    const auto makeVideo = [&](const ClipRange* range, PlannedClip clip, TimeUs offsetUs) {
        const Source& source = *range->source;
        const Stream& stream = *range->stream;
        // Starsze rekordy zawierają geometrię domyślnego obrazu w Source.
        const bool useSourceGeometry = (stream.width <= 0 || stream.height <= 0)
            && stream.rotationDegrees == 0
            && defaultStreamIndex(source, TrackKind::Video) == stream.index;
        const VideoGeometry geometry = useSourceGeometry
            ? VideoGeometry{source.width, source.height, source.rotationDegrees}
            : VideoGeometry{stream.width, stream.height, stream.rotationDegrees};
        if (clip.stream.sarNum == 0 && defaultStreamIndex(source, TrackKind::Video) == stream.index) {
            clip.stream.sarNum = source.sarNum;
            clip.stream.sarDen = source.sarDen;
        }
        return PlannedVideo{std::move(clip), geometry, range->clip->effects,
                            evaluateTransform(*range->clip, offsetUs), !range->clip->transformKeyframes.empty(),
                            range->clip->stabilization, range->clip->backgroundRemoval, range->clip->fitOverride};
    };
    const auto planVideo = [&](const TrackRanges& videoTrack) -> std::optional<PlannedVideo> {
        const auto* range = videoTrack.activeAt(tUs, frameIndex, fps);
        return range ? std::optional{makeVideo(range, planClip(*range, *videoTrack.track, tUs, frameIndex, fps),
                                               tUs - range->startUs())}
                     : std::nullopt;
    };
    const auto& base = tracks[trackIndex(TrackKind::Video)];
    plan.video = planVideo(base);
    if (!base.track->muted && !index_->transitions.empty()) {
        const auto time = frameIndex ? preciseFrameStart(*frameIndex, fps) : PreciseTimeUs{tUs, {}};
        const auto& cuts = index_->transitions;
        const auto next = std::ranges::lower_bound(cuts, time, std::less<PreciseTimeUs>{},
            [](const IndexedTransition& cut) { return cut.to->start(); });
        const auto applyCut = [&](const IndexedTransition& cut) {
            const auto duration = cut.transition->durationUs;
            const auto offset = timeFromCut(time, cut.to->start());
            const double half = duration / 2.0;
            if (offset < -half || offset >= half) {
                return;
            }
            const bool beforeCut = time < cut.to->start();
            auto outgoing = beforeCut ? planClip(*cut.from, *base.track, tUs, frameIndex, fps)
                                       : planHeldFrame(*cut.from, *base.track, false, fps);
            auto incoming = beforeCut ? planHeldFrame(*cut.to, *base.track, true, fps)
                                      : planClip(*cut.to, *base.track, tUs, frameIndex, fps);
            const auto outgoingOffset = beforeCut ? tUs - cut.from->startUs()
                : transformDurationUs(*cut.from->clip, cut.from->end);
            const auto incomingOffset = beforeCut ? 0 : tUs - cut.to->startUs();
            plan.video = makeVideo(cut.from, std::move(outgoing), outgoingOffset);
            plan.transition = PlannedTransition{makeVideo(cut.to, std::move(incoming), incomingOffset),
                                                cut.transition->kind, 0.5 + offset / duration};
        };
        if (next != cuts.begin()) {
            applyCut(*std::prev(next));
        }
        if (!plan.transition && next != cuts.end()) {
            applyCut(*next);
        }
    }
    for (std::size_t i = 0; i < plan.videoLayers.size(); ++i) {
        plan.videoLayers[i] = planVideo(index_->layers[i]);
    }
    for (const TrackKind kind : audioTracks) {
        const TrackRanges& track = tracks[trackIndex(kind)];
        if (const ClipRange* range = track.activeAt(tUs, frameIndex, fps)) {
            plan.audio.push_back({planClip(*range, *track.track, tUs, frameIndex, fps), range->clip->audio});
        }
    }
    if (!index_->cues.empty() && !tracks[trackIndex(TrackKind::Captions)].track->muted) {
        const auto time = frameIndex ? preciseFrameStart(*frameIndex, fps) : PreciseTimeUs{tUs, {}};
        appendActiveCues(index_->cues, time, plan.captions);
    }
    return plan;
}

std::optional<FramePlan> evaluate(const Project& project, TimeUs tUs)
{
    return ProjectEvaluator(project).evaluate(tUs);
}

} // namespace montaz::core
