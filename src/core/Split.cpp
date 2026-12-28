#include "core/Split.h"
#include "core/AudioEdits.h"
#include "core/CueAnchor.h"
#include "core/TransformAnimation.h"
#include "core/Trim.h"
#include "core/Validate.h"

#include <algorithm>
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

SplitResult failure(std::string reason)
{
    return {{}, {}, "Nie można podzielić klipu. " + std::move(reason)};
}

SplitResult unrepresentable()
{
    return failure("Przy tym tempie i tej pozycji nie da się zapisać wspólnej granicy źródła "
                   "bez zmiany długości lub ciągłości obrazu. Wybierz inną klatkę filmu.");
}

std::optional<TimeUs> splitSourceAt(const Clip& clip, TimeUs leftDuration)
{
    const Rate rate(clip.rateNum, clip.rateDen);
    if (clip.frameRange && rate.numerator() == rate.denominator()) {
        // Zachowujemy fazę osi. Granica jest przesunięciem od prawdziwego I
        // i może wypadać wewnątrz obrazu z indeksu.
        if (leftDuration < clip.outUs - clip.inUs) {
            return clip.inUs + leftDuration;
        }
        return std::nullopt;
    }

    const TimeUs end = clipRateEndUs(clip);
    const auto anchor = clip.sourceAnchor.value_or(ClipSourceAnchor{clip.inUs, 0});
    const TimeUs sourceAtCut = anchor.inUs + sourceOffsetUs(anchor.elapsedUs + leftDuration, rate);
    const TimeUs previousSource = anchor.inUs + sourceOffsetUs(anchor.elapsedUs + leftDuration - 1, rate);
    // Największa granica, dla której lewa część nie przekracza czasu cięcia,
    // a prawa może pokazać obraz wynikający z pierwotnego odwzorowania.
    const TimeUs cut = std::min({clip.inUs + sourceOffsetUs(leftDuration, rate), sourceAtCut, end - 1});
    if (cut <= clip.inUs || cut <= previousSource || clipDurationUs(clip.inUs, cut, rate) != leftDuration) {
        return std::nullopt;
    }
    // Suma dwóch długości zaokrąglonych w górę jest co najmniej tak duża
    // jak pierwotna długość. Mniejsza granica może tylko wydłużyć prawą część.
    if (clipDurationUs(cut, end, rate) > clipDurationUs(clip.inUs, end, rate) - leftDuration) {
        return std::nullopt;
    }
    return cut;
}

// Projekt jest kopią roboczą. Wywołujący publikuje ją po walidacji całej operacji.
SplitResult splitClipImpl(Project& next, std::string_view clipId, TimeUs cutUs,
                          std::optional<PreciseTimeUs> exactCut, PreciseTimeUs* batchSourceCut = nullptr)
{
    const Project& project = next;
    const auto matches = [clipId](const Clip& clip) { return sameId(clip.id, clipId); };
    const auto* clips = &project.clips;
    auto video = std::ranges::find_if(*clips, matches);
    std::optional<std::size_t> layer;
    for (std::size_t i = 0; video == clips->end() && i < project.videoLayers.size(); ++i) {
        clips = &project.videoLayers[i];
        video = std::ranges::find_if(*clips, matches);
        layer = i;
    }
    if (video != clips->end() && video->track == TrackKind::Original && video->linkId) {
        video = std::ranges::find_if(project.clips, [&link = *video->linkId](const Clip& clip) {
            return clip.track == TrackKind::Video && clip.linkId && sameId(*clip.linkId, link);
        });
    }
    const bool independent = independentAudioClip(project, clipId) != nullptr;
    if (video == clips->end() || (video->track != TrackKind::Video && !independent)) {
        return failure("Zaznacz klip obrazu lub dźwięku na osi.");
    }

    try {
        const auto oldEnd = clipEndTime(*video);
        const PreciseTimeUs start{video->startUs, video->startFraction};
        if (video->freezeFrame) {
            if (cutUs < 0) {
                return failure("Wybierz klatkę wewnątrz zamrożenia.");
            }
            const Rate fps(project.profile.fpsNum, project.profile.fpsDen);
            const auto frame = frameIndexAtOrAfter(cutUs, fps);
            const auto cut = exactCut.value_or(frameStartUs(frame, fps) == cutUs
                ? preciseFrameStart(frame, fps) : PreciseTimeUs{cutUs, {}});
            if (cut == start || cut == oldEnd) {
                return {};
            }
            if (!(start < cut && cut < oldEnd)) {
                return failure("Wybierz klatkę wewnątrz zamrożenia.");
            }
            auto& left = next.clips[&*video - project.clips.data()];
            Clip right = left;
            right.id = newId();
            left.freezeFrame->duration = subtractPreciseTime(cut, start);
            right.freezeFrame->duration = subtractPreciseTime(oldEnd, cut);
            right.startUs = cut.wholeUs;
            right.startFraction = cut.fraction;
            const auto rightId = right.id;
            for (auto& transition : next.videoTransitions) {
                if (sameId(transition.fromId, left.id)) {
                    transition.fromId = rightId;
                }
            }
            const auto transitionCount = next.videoTransitions.size();
            next.clips.push_back(std::move(right));
            pruneVideoTransitions(next);
            if (next.videoTransitions.size() != transitionCount) {
                return failure("Podział skróciłby ujęcie poniżej długości przejścia.");
            }
            return {{}, rightId, {}};
        }
        auto cutTime = PreciseTimeUs{cutUs, start.fraction};
        std::optional<PreciseTimeUs> exactSourceCut;
        auto timing = video->trimTiming;
        if (!timing && (video->reversed || (exactCut && video->rateNum == video->rateDen))) {
            const auto source = std::ranges::find_if(project.sources, [&](const Source& item) {
                return sameId(item.id, video->sourceId);
            });
            const auto stream = std::ranges::find(source->streams,
                video->frameRange ? video->frameRange->streamIndex : video->streamIndex, &Stream::index);
            timing = trimTimingForRate(*video, *source, *stream);
        }
        if (timing) {
            if (cutUs < 0) {
                return failure("Wybierz klatkę wewnątrz zaznaczonego klipu.");
            }
            const Rate fps(project.profile.fpsNum, project.profile.fpsDen);
            const auto frame = frameIndexAtOrAfter(cutUs, fps);
            if (exactCut) {
                cutTime = *exactCut;
            } else if (frameStartUs(frame, fps) == cutUs) {
                cutTime = preciseFrameStart(frame, fps);
            } else {
                if (cutUs == start.wholeUs || cutUs == oldEnd.wholeUs) {
                    return {};
                }
                if (video->rateNum != video->rateDen || (video->track == TrackKind::Video && !video->linkId)) {
                    cutTime = {cutUs, {}};
                }
            }
            if (cutTime == start || cutTime == oldEnd) {
                return {};
            }
            if (cutTime < start || oldEnd < cutTime) {
                return failure("Wybierz klatkę wewnątrz zaznaczonego klipu.");
            }
            const auto offset = scalePreciseTime(subtractPreciseTime(cutTime, start),
                                                 Rate(video->rateNum, video->rateDen));
            exactSourceCut = video->reversed ? subtractPreciseTime(timing->sourceOut, offset)
                                             : addPreciseTime(timing->sourceIn, offset);
        } else {
            if (exactCut && *exactCut != cutTime) {
                return unrepresentable();
            }
            if (cutUs == video->startUs || cutUs == oldEnd.wholeUs) {
                return {};
            }
            if (cutUs < video->startUs || cutUs > oldEnd.wholeUs) {
                return failure("Wybierz klatkę wewnątrz zaznaczonego klipu.");
            }
        }
        const TimeUs elapsed = cutUs - video->startUs;
        const auto sourceCut = exactSourceCut ? std::optional{exactSourceCut->wholeUs}
                                             : splitSourceAt(*video, elapsed);
        if (!sourceCut) {
            return unrepresentable();
        }

        auto& nextClips = layer ? next.videoLayers[*layer] : next.clips;
        const auto videoIndex = static_cast<std::size_t>(video - clips->begin());
        const auto videoId = video->id;
        const bool reversed = video->reversed;
        const bool primaryVideo = !layer && video->track == TrackKind::Video;
        const auto rightLink = video->linkId ? std::optional<Id>(newId()) : std::nullopt;
        Id rightVideoId;
        std::vector<Clip> rightClips;
        rightClips.reserve(rightLink ? 2 : 1);
        for (std::size_t i = 0; i < nextClips.size(); ++i) {
            const auto& original = (*clips)[i];
            if (&original != &*video
                && !(video->linkId && original.linkId && sameId(*video->linkId, *original.linkId))) {
                continue;
            }
            Clip left = original;
            Clip right = original;
            right.id = newId();
            right.linkId = rightLink;
            right.startUs = cutTime.wholeUs;
            if (exactSourceCut) {
                left.trimTiming = right.trimTiming = timing;
                right.startFraction = cutTime.fraction;
                if (exactCut) {
                    left.inUs = right.inUs = timing->sourceIn.wholeUs;
                    left.outUs = right.outUs = timing->sourceOut.wholeUs;
                }
                if (original.reversed) {
                    left.inUs = right.outUs = *sourceCut;
                    left.trimTiming->sourceIn = right.trimTiming->sourceOut = *exactSourceCut;
                    if (original.linkId || original.track == TrackKind::Original) {
                        preserveReversedAudioPhase(left, *timing, start, oldEnd);
                        preserveReversedAudioPhase(right, *timing, start, oldEnd);
                    }
                } else {
                    left.outUs = right.inUs = *sourceCut;
                    left.trimTiming->sourceOut = right.trimTiming->sourceIn = *exactSourceCut;
                }
            } else {
                left.outUs = right.inUs = *sourceCut;
                auto anchor = original.sourceAnchor.value_or(ClipSourceAnchor{original.inUs, 0});
                if (!original.frameRange && !anchor.audioEndUs) {
                    anchor.audioEndUs = original.outUs;
                }
                left.sourceAnchor = anchor;
                anchor.elapsedUs += elapsed;
                right.sourceAnchor = anchor;
            }
            if (clipEndTime(left) != cutTime || clipEndTime(right) != oldEnd) {
                return unrepresentable();
            }
            if (!original.transformKeyframes.empty()) {
                const auto leftDuration = exactCut ? transformDurationUs(left, cutTime) : elapsed;
                trimTransformAnimation(left, original, 0, leftDuration);
                trimTransformAnimation(right, original, elapsed, transformDurationUs(right, oldEnd));
            }
            if (streamKindForTrack(original.track) == StreamKind::Audio) {
                // Cięcie tworzy suche brzegi wewnętrzne. Dotychczasowe rampy
                // należą do zewnętrznych brzegów i mieszczą się w nowych klipach.
                left.audio.fadeOutUs = 0;
                right.audio.fadeInUs = 0;
                fitAudioFades(left, TrimEdge::End);
                fitAudioFades(right, TrimEdge::Start);
                if (batchSourceCut && (left.audio.fadeInUs != original.audio.fadeInUs
                                      || right.audio.fadeOutUs != original.audio.fadeOutUs)) {
                    return failure("Wybrane cięcie koliduje z rampą dźwięku. Zmień wybór granic scen.");
                }
            }
            if (right.track == TrackKind::Video || independent) {
                rightVideoId = right.id;
            }
            nextClips[i] = std::move(left);
            rightClips.push_back(std::move(right));
        }
        for (auto& right : rightClips) {
            nextClips.push_back(std::move(right));
        }
        if (primaryVideo && (batchSourceCut || std::ranges::any_of(next.cues, [&](const Cue& cue) {
                return cue.anchor && sameId(cue.anchor->clipId, videoId);
            }))) {
            const auto& left = next.clips[videoIndex];
            const auto range = detail::cueClipSourceRange(next, left);
            const auto sourceTime = reversed ? range.start : range.end;
            if (batchSourceCut) {
                *batchSourceCut = sourceTime;
            } else {
                detail::splitCueAnchors(next, videoId, rightVideoId, sourceTime, reversed);
            }
        }
        if (primaryVideo && !next.videoTransitions.empty()) {
            for (auto& transition : next.videoTransitions) {
                if (sameId(transition.fromId, videoId)) {
                    transition.fromId = rightVideoId;
                }
            }
            if (!batchSourceCut) {
                pruneVideoTransitions(next);
            }
        }
        return {{}, std::move(rightVideoId), {}};
    } catch (const std::logic_error& error) {
        return failure(error.what());
    } catch (const std::runtime_error& error) {
        return failure(error.what());
    }
}

SplitResult validateSplit(Project next, SplitResult result)
{
    if (!result.rightVideoClipId.empty()) {
        if (const auto validation = validateProject(next); !validation) {
            return failure(validation.error);
        }
        result.project = std::move(next);
    }
    return result;
}

SplitResult splitOnce(const Project& project, std::string_view clipId, TimeUs cutUs,
                      std::optional<PreciseTimeUs> exactCut)
{
    if (const auto validation = validateProject(project); !validation) {
        return failure(validation.error);
    }
    Project next = project;
    auto result = splitClipImpl(next, clipId, cutUs, exactCut);
    return validateSplit(std::move(next), std::move(result));
}

} // namespace

SplitResult splitClip(const Project& project, std::string_view clipId, TimeUs cutUs)
{
    return splitOnce(project, clipId, cutUs, {});
}

SplitResult splitClipAtTime(const Project& project, std::string_view clipId, PreciseTimeUs cut)
{
    return splitOnce(project, clipId, cut.wholeUs, cut);
}

SplitResult splitClipAtTimes(const Project& project, std::string_view clipId,
                            std::span<const PreciseTimeUs> cuts)
{
    if (cuts.empty()) {
        return {};
    }
    if (const auto validation = validateProject(project); !validation) {
        return failure(validation.error);
    }
    const auto video = std::ranges::find_if(project.clips, [clipId](const Clip& clip) {
        return clip.track == TrackKind::Video && sameId(clip.id, clipId);
    });
    if (video == project.clips.end() || video->freezeFrame) {
        return failure("Wybierz ruchome ujęcie na ścieżce V1.");
    }
    const PreciseTimeUs start{video->startUs, video->startFraction};
    const auto end = clipEndTime(*video);
    auto previous = start;
    for (const auto& cut : cuts) {
        if (!(previous < cut && cut < end)) {
            return failure("Granice scen muszą rosnąć i mieścić się wewnątrz ujęcia.");
        }
        previous = cut;
    }

    Project next = project;
    next.clips.reserve(next.clips.size() + cuts.size() * (video->linkId ? 2 : 1));
    std::vector<detail::CueSplitBoundary> cueCuts;
    cueCuts.reserve(cuts.size());
    SplitResult result;
    for (auto cut = cuts.rbegin(); cut != cuts.rend(); ++cut) {
        PreciseTimeUs sourceCut;
        result = splitClipImpl(next, clipId, cut->wholeUs, *cut, &sourceCut);
        if (!result) {
            return result;
        }
        if (result.rightVideoClipId.empty()) {
            return unrepresentable();
        }
        cueCuts.push_back({sourceCut, result.rightVideoClipId});
    }
    pruneVideoTransitions(next);
    if (next.videoTransitions.size() != project.videoTransitions.size()) {
        return failure("Wybrane cięcie koliduje z istniejącym przejściem. Zmień wybór granic scen.");
    }
    std::ranges::reverse(cueCuts);
    // Ogranicz pamięć przed skopiowaniem długich napisów do wielu nowych fragmentów.
    constexpr std::size_t captionGrowthLimit = 32 * 1024 * 1024;
    try {
        detail::splitCueAnchors(next, video->id, cueCuts, video->reversed, captionGrowthLimit);
    } catch (const std::invalid_argument& error) {
        return failure(error.what());
    }
    return validateSplit(std::move(next), std::move(result));
}

} // namespace montaz::core
