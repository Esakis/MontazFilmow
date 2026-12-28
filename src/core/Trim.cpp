#include "core/Trim.h"
#include "core/AudioEdits.h"
#include "core/ClipEdit.h"
#include "core/TransformAnimation.h"
#include "core/Validate.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

bool sameId(std::string_view left, std::string_view right)
{
    const auto lower = [](char digit) {
        return digit >= 'A' && digit <= 'F' ? digit + ('a' - 'A') : digit;
    };
    return std::ranges::equal(left, right, [lower](char a, char b) {
        return lower(a) == lower(b);
    });
}

bool paired(const Clip& video, const Clip& clip)
{
    return &video == &clip || (video.linkId && clip.linkId && sameId(*video.linkId, *clip.linkId));
}

TrimResult failure(std::string reason)
{
    return {{}, {}, "Nie można przyciąć klipu. " + std::move(reason)};
}

PreciseTimeUs timeFromPts(PreciseTimeUs origin, std::int64_t originPts,
                         std::int64_t pts, const Stream& stream)
{
    constexpr auto missingPts = std::numeric_limits<std::int64_t>::min();
    if (originPts == missingPts || pts == missingPts) {
        throw std::invalid_argument("Brak wiarygodnego znacznika PTS obrazu.");
    }
    if (pts >= originPts) {
        return addTimestampSpan(origin, originPts, pts, stream.timeBaseNum, stream.timeBaseDen);
    }
    return subtractPreciseTime(origin,
        addTimestampSpan({}, pts, originPts, stream.timeBaseNum, stream.timeBaseDen));
}

TimeUs roundTimestamp(PreciseTimeUs time)
{
    const PreciseTimeUs half{0, Submicrosecond(1, 2)};
    const PreciseTimeUs fraction{0, time.fraction};
    if (time.wholeUs < 0 ? half < fraction : !(fraction < half)) {
        return addSignedPreciseTime({time.wholeUs, {}}, {1, {}}).wholeUs;
    }
    return time.wholeUs;
}

Stream streamForRange(const Source& source, Stream stream, const FrameRange& range)
{
    if ((stream.timeBaseNum != 0 || stream.timeBaseDen != 1)
        && (stream.timeBaseNum <= 0 || stream.timeBaseDen <= 0
            || std::int64_t{stream.timeBaseNum} * range.timeBaseDen
                != std::int64_t{stream.timeBaseDen} * range.timeBaseNum)) {
        throw std::invalid_argument("Podstawa czasu zakresu I/O różni się od podstawy strumienia obrazu.");
    }
    stream.timeBaseNum = range.timeBaseNum;
    stream.timeBaseDen = range.timeBaseDen;
    if (stream.startUs && !stream.startPts) {
        // Starsze metadane zapisują początek strumienia zaokrąglony do µs.
        // Odtwórz PTS tylko wtedy, gdy sąsiednie znaczniki nie dają tego samego wyniku.
        const auto absolute = addSignedPreciseTime({source.ptsOriginUs, {}}, {*stream.startUs, {}});
        const auto ticks = roundTimestamp(scalePreciseTime(absolute,
            Rate(stream.timeBaseDen, std::int64_t{stream.timeBaseNum} * 1'000'000)));
        const auto matches = [&](std::int64_t pts) {
            return roundTimestamp(timeFromPts({}, 0, pts, stream)) == absolute.wholeUs;
        };
        if (!matches(ticks)
            || (ticks > std::numeric_limits<std::int64_t>::min() + 1 && matches(ticks - 1))
            || (ticks < std::numeric_limits<std::int64_t>::max() && matches(ticks + 1))) {
            throw std::invalid_argument("Nie można odtworzyć dokładnego początku obrazu. Zaimportuj nagranie ponownie.");
        }
        stream.startPts = ticks;
    }
    return stream;
}

} // namespace

namespace detail {

std::pair<PreciseTimeUs, PreciseTimeUs> trimFrameBounds(
    const Source& source, const Stream& stream, const FrameRange& range)
{
    const auto indexed = streamForRange(source, stream, range);
    const auto originPts = indexed.startUs ? *indexed.startPts : 0;
    const PreciseTimeUs origin = indexed.startUs ? PreciseTimeUs{*indexed.startUs, {}}
        : subtractPreciseTime({}, {source.ptsOriginUs, {}});
    const auto exact = [&](TimeUs timeUs, std::int64_t pts) {
        const auto time = timeFromPts(origin, originPts, pts, indexed);
        if (time.wholeUs != timeUs) {
            throw std::invalid_argument("Czasy granic I/O nie zgadzają się z PTS obrazu. Ustaw granice ponownie.");
        }
        return time;
    };
    const auto first = exact(range.in.timeUs, *range.in.presentationPts);
    static_cast<void>(exact(range.out.timeUs, *range.out.presentationPts));
    return {first, exact(range.end.timeUs, range.end.pts)};
}

} // namespace detail

const Clip* trimVideoClip(const Project& project, std::string_view clipId, bool includeLayers)
{
    const auto matches = [clipId](const Clip& item) {
        return sameId(clipId, item.id);
    };
    const auto clip = std::ranges::find_if(project.clips, matches);
    if (clip == project.clips.end()) {
        if (const auto layer = includeLayers ? detail::videoLayerOf(project, clipId) : std::nullopt) {
            return &*std::ranges::find_if(project.videoLayers[*layer], matches);
        }
        return nullptr;
    }
    if (clip->track == TrackKind::Video) {
        return &*clip;
    }
    if (clip->track == TrackKind::Original && clip->linkId) {
        const auto video = std::ranges::find_if(project.clips, [&clip](const Clip& item) {
            return item.track == TrackKind::Video && paired(item, *clip);
        });
        if (video != project.clips.end()) {
            return &*video;
        }
    }
    return nullptr;
}

PreciseTimeUs trimFrameTime(const Stream& stream, TimeUs timeUs, std::int64_t pts)
{
    const auto den = std::int64_t{stream.timeBaseDen};
    if (den <= 0 || stream.timeBaseNum <= 0) {
        throw std::invalid_argument("Brak podstawy czasu obrazu.");
    }
    const auto origin = stream.startUs ? stream.startPts.value_or(0) : 0;
    const auto ticks = (pts % den - origin % den + 2 * den) % den;
    const auto scale = (std::int64_t{stream.timeBaseNum} * 1'000'000) % den;
    return {timeUs, Submicrosecond(ticks * scale % den, den)};
}

ClipTrimTiming trimTiming(const Clip& clip, const Stream& stream)
{
    if (clip.trimTiming) {
        return *clip.trimTiming;
    }
    const auto anchor = clip.sourceAnchor.value_or(ClipSourceAnchor{clip.inUs, 0});
    const Rate rate(clip.rateNum, clip.rateDen);
    ClipTrimTiming result{
        .sourceIn = {clip.inUs, {}},
        .sourceOut = {clip.outUs, {}},
        .audioSourceOrigin = {anchor.inUs, {}},
        .audioTimelineOrigin = {clip.startUs - anchor.elapsedUs, clip.startFraction},
        .audioSourceEnd = clip.metadataSourceEnd.value_or(
            PreciseTimeUs{anchor.audioEndUs.value_or(clip.outUs), {}}),
    };
    if (const auto& range = clip.frameRange) {
        auto indexedStream = stream;
        indexedStream.timeBaseNum = range->timeBaseNum;
        indexedStream.timeBaseDen = range->timeBaseDen;
        result.frameIn = trimFrameTime(indexedStream, range->in.timeUs, *range->in.presentationPts);
        result.audioSourceOrigin = result.frameIn;
        result.audioSourceEnd = trimFrameTime(indexedStream, range->end.timeUs, range->end.pts);
        if (stream.startUs && !stream.startPts) {
            result.frameIn.fraction = {};
            result.audioSourceOrigin = result.frameIn;
            result.audioSourceEnd = std::max(PreciseTimeUs{range->end.timeUs, {}},
                addTimestampSpan(result.frameIn, *range->in.presentationPts,
                                 range->end.pts, range->timeBaseNum, range->timeBaseDen));
        }
        result.sourceIn.fraction = result.frameIn.fraction;
    }
    if (rate.numerator() == rate.denominator()) {
        result.sourceOut = addPreciseTime(result.sourceIn, subtractPreciseTime(
            clipEndTime(clip), {clip.startUs, clip.startFraction}));
    } else {
        result.sourceIn = addPreciseTime(result.audioSourceOrigin,
                                        scalePreciseTime({anchor.elapsedUs, {}}, rate));
    }
    return result;
}

ClipTrimTiming trimTiming(const Clip& clip, const Source& source, const Stream& stream)
{
    if (!clip.frameRange || clip.trimTiming || !stream.startUs || stream.startPts) {
        return trimTiming(clip, stream);
    }
    const auto legacy = trimTiming(clip, stream);
    auto exact = trimTiming(clip, streamForRange(source, stream, *clip.frameRange));
    // Odtworzony PTS doprecyzowuje obraz. Dźwięk starszego dokumentu
    // zachowuje indeksy próbek użyte przez mikser przed edycją.
    exact.audioSourceOrigin = legacy.audioSourceOrigin;
    exact.audioSourceEnd = legacy.audioSourceEnd;
    return exact;
}

ClipTrimTiming trimTimingForRate(const Clip& clip, const Source& source, const Stream& stream)
{
    auto timing = trimTiming(clip, source, stream);
    if (!clip.trimTiming && clip.rateNum != clip.rateDen) {
        // I/O określają zakres starszego klipu, a ułamek zachowuje fazę podziału.
        timing.sourceIn.wholeUs = clip.inUs;
        if (clip.frameRange && clip.outUs == clip.frameRange->end.timeUs) {
            timing.sourceOut = addTimestampSpan(timing.frameIn, *clip.frameRange->in.presentationPts,
                clip.frameRange->end.pts, clip.frameRange->timeBaseNum, clip.frameRange->timeBaseDen);
        } else if (clip.metadataSourceEnd && clip.outUs == clip.metadataSourceEnd->wholeUs) {
            timing.sourceOut = *clip.metadataSourceEnd;
        }
    }
    timing.audioSourceEnd = std::max(timing.audioSourceEnd, timing.sourceOut);
    return timing;
}

void preserveReversedAudioPhase(Clip& clip, const ClipTrimTiming& previous,
                                 PreciseTimeUs oldStart, PreciseTimeUs oldEnd)
{
    auto& timing = *clip.trimTiming;
    const auto newStart = detail::startOf(clip);
    const auto oldFirst = sampleIndexAtOrAfter(oldStart);
    const auto oldLast = sampleIndexAtOrAfter(oldEnd);
    const auto newFirst = sampleIndexAtOrAfter(newStart);
    const auto newLast = sampleIndexAtOrAfter(clipEndTime(clip));
    // Odbicie w mikserze używa sumy obu brzegów i przesunięcia źródła.
    // Zapamiętaj fazę po cięciu pomiędzy próbkami, także po przesunięciu klipu.
    const auto origin = sampleIndexAtOrAfter(previous.audioTimelineOrigin);
    const auto relative = origin - oldFirst + newLast - oldLast;
    timing.audioTimelineOrigin = addSignedPreciseTime(newStart,
        scalePreciseTime({relative, {}}, Rate(1'000'000, 48'000)));
}

TrimResult trimClip(const Project& project, std::string_view clipId, const TrimSelection& selection,
                    const Clip* animationOriginal)
{
    if (const auto valid = validateProject(project); !valid) {
        return failure(valid.error);
    }
    const auto* video = trimVideoClip(project, clipId, true);
    if (!video) {
        return failure("Zaznacz klip obrazu lub jego dźwięk na osi.");
    }
    if (video->freezeFrame) {
        return failure("Zmień długość zamrożenia w jego właściwościach.");
    }
    try {
        const auto& frames = selection.frames;
        if (const auto reason = validateFrameRange(frames); !reason.empty()) {
            return failure(reason);
        }
        if (frames.streamIndex != video->streamIndex) {
            return failure("Granice dotyczą innego strumienia obrazu.");
        }
        const auto source = std::ranges::find_if(project.sources, [video](const Source& item) {
            return sameId(item.id, video->sourceId);
        });
        const auto& stream = *std::ranges::find(source->streams, video->streamIndex, &Stream::index);
        const auto [frameIn, frameEnd] = detail::trimFrameBounds(*source, stream, frames);
        const auto previous = trimTimingForRate(*video, *source, stream);
        auto timing = previous;
        const auto oldIn = timing.sourceIn;
        const auto oldOut = timing.sourceOut;
        timing.frameIn = frameIn;
        if (selection.snapStart) {
            timing.sourceIn = timing.frameIn;
        }
        if (selection.snapEnd) {
            timing.sourceOut = frameEnd;
        }
        const bool sameStartIndex = !selection.snapStart || !video->frameRange
            || video->frameRange->in.presentationIndex == frames.in.presentationIndex;
        const bool sameEndIndex = !selection.snapEnd || !video->frameRange
            || video->frameRange->out.presentationIndex == frames.out.presentationIndex;
        const bool unchanged = timing.sourceIn == oldIn && timing.sourceOut == oldOut
            && sameStartIndex && sameEndIndex;
        if (!(timing.sourceIn < timing.sourceOut) || timing.sourceIn.wholeUs < 0
            || timing.sourceOut.wholeUs > source->durationUs) {
            return failure("Wybierz niepusty zakres w granicach źródła.");
        }
        const auto displacement = video->reversed ? subtractPreciseTime(oldOut, timing.sourceOut)
                                                   : subtractPreciseTime(timing.sourceIn, oldIn);
        const auto start = addSignedPreciseTime({video->startUs, video->startFraction},
            scalePreciseTime(displacement,
                             Rate(video->rateDen, video->rateNum)));
        if (start.wholeUs < 0) {
            return failure("Początek wypadłby przed zerem osi.");
        }
        if (video->rateNum != video->rateDen && timing.sourceIn < timing.audioSourceOrigin) {
            timing.audioSourceOrigin = timing.sourceIn;
            timing.audioTimelineOrigin = start;
        }
        timing.audioSourceEnd = std::max(timing.audioSourceEnd, timing.sourceOut);

        Project next = project;
        const auto layer = detail::videoLayerOf(project, video->id);
        const auto& clips = layer ? project.videoLayers[*layer] : project.clips;
        auto& nextClips = layer ? next.videoLayers[*layer] : next.clips;
        for (std::size_t i = 0; i < clips.size(); ++i) {
            const auto& original = clips[i];
            if (!paired(*video, original)) {
                continue;
            }
            auto& clip = nextClips[i];
            clip.startUs = start.wholeUs;
            clip.startFraction = start.fraction;
            clip.inUs = timing.sourceIn.wholeUs;
            clip.outUs = timing.sourceOut.wholeUs;
            clip.frameRange = frames;
            clip.trimTiming = timing;
            const auto end = clipEndTime(clip);
            const auto oldEnd = clipEndTime(original);
            const PreciseTimeUs oldStart{original.startUs, original.startFraction};
            if (clip.reversed && clip.linkId) {
                preserveReversedAudioPhase(clip, previous, oldStart, oldEnd);
            }
            if (&original == video) {
                const auto& animation = animationOriginal ? *animationOriginal : original;
                trimTransformAnimation(clip, animation, clip.startUs - animation.startUs,
                                       transformDurationUs(clip, end));
            }
            fitAudioFades(clip, start != oldStart ? TrimEdge::Start : TrimEdge::End);
            for (const Clip& neighbor : clips) {
                if (&neighbor == &original || neighbor.track != original.track) {
                    continue;
                }
                const PreciseTimeUs neighborStart{neighbor.startUs, neighbor.startFraction};
                if ((start < oldStart && neighborStart < oldStart && start < clipEndTime(neighbor))
                    || (oldEnd < end && !(neighborStart < oldStart) && neighborStart < end)) {
                    return failure("Krawędź napotkała sąsiedni klip na osi.");
                }
            }
        }
        if (const auto valid = validateProject(next); !valid) {
            return failure(valid.error);
        }
        if (unchanged) {
            return {{}, video->id, {}};
        }
        return {std::move(next), video->id, {}};
    } catch (const std::exception& error) {
        return failure(error.what());
    }
}

} // namespace montaz::core
