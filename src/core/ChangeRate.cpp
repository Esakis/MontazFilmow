#include "core/ChangeRate.h"

#include "core/AudioEdits.h"
#include "core/ClipEdit.h"
#include "core/TransformAnimation.h"
#include "core/Trim.h"
#include "core/Validate.h"

#include <exception>
#include <utility>

namespace montaz::core {
namespace {

ChangeRateResult failure(std::string reason)
{
    return {{}, {}, "Nie udało się zmienić tempa klipu. " + std::move(reason)};
}

bool inRange(std::int64_t numerator, std::int64_t denominator)
{
    // ceil(x / 4) <= y jest równoważne x <= 4*y bez ryzyka przepełnienia.
    const auto quarterUp = [](std::int64_t value) { return value / 4 + (value % 4 != 0); };
    return numerator > 0 && denominator > 0
        && quarterUp(numerator) <= denominator && quarterUp(denominator) <= numerator;
}

ClipTrimTiming timingForRate(const Clip& clip, const Project& project)
{
    const auto source = std::ranges::find_if(project.sources, [&clip](const Source& item) {
        return detail::sameId(item.id, clip.sourceId);
    });
    const auto stream = std::ranges::find(source->streams,
        clip.frameRange ? clip.frameRange->streamIndex : clip.streamIndex, &Stream::index);
    return trimTimingForRate(clip, *source, *stream);
}

} // namespace

const Clip* rateEditableVideoClip(const Project& project, std::string_view clipId)
{
    const auto selected = std::ranges::find_if(project.clips, [clipId](const Clip& clip) {
        return detail::sameId(clip.id, clipId);
    });
    if (selected == project.clips.end()) {
        return nullptr;
    }
    if (selected->track == TrackKind::Video) {
        return &*selected;
    }
    if (selected->track != TrackKind::Original || !selected->linkId) {
        return nullptr;
    }
    const auto video = std::ranges::find_if(project.clips, [selected](const Clip& clip) {
        return clip.track == TrackKind::Video && detail::belongsTo(clip, *selected);
    });
    return video == project.clips.end() ? nullptr : &*video;
}

const Clip* rateEditableAudioClip(const Project& project, std::string_view clipId)
{
    const auto selected = std::ranges::find_if(project.clips, [clipId](const Clip& clip) {
        return streamKindForTrack(clip.track) == StreamKind::Audio && detail::sameId(clip.id, clipId);
    });
    return selected == project.clips.end() ? nullptr : &*selected;
}

ChangeRateResult changeRate(const Project& project, std::string_view clipId,
    std::int64_t numerator, std::int64_t denominator)
{
    if (!inRange(numerator, denominator)) {
        return failure("Ustaw tempo od 0,25 do 4×.");
    }
    if (const auto valid = validateProject(project); !valid) {
        return failure(valid.error);
    }
    const auto* audio = rateEditableAudioClip(project, clipId);
    const auto* video = trimVideoClip(project, clipId, true);
    const auto* selected = video ? video : audio;
    if (!selected) {
        return failure("Wybierz klip obrazu lub dźwięku.");
    }
    if (selected->freezeFrame) {
        return failure("Ustaw długość zamrożenia w jego właściwościach.");
    }
    const auto source = std::ranges::find_if(project.sources, [selected](const Source& item) {
        return detail::sameId(item.id, selected->sourceId);
    });
    if (source != project.sources.end() && source->isStill) {
        return failure("Ustaw długość zdjęcia w jego właściwościach.");
    }
    const auto& id = audio ? audio->id : selected->id;
    const Rate rate(numerator, denominator);
    if (selected->reversed && rate.numerator() != rate.denominator()
        && (selected->linkId || selected->track == TrackKind::Original)) {
        return failure("Odwrócony dźwięk filmu wymaga tempa 1×. Wyłącz odtwarzanie wstecz przed zmianą tempa.");
    }
    if (selected->rateNum == rate.numerator() && selected->rateDen == rate.denominator()) {
        return {project, id, {}};
    }
    try {
        Project next = project;
        const auto layer = detail::videoLayerOf(project, selected->id);
        const auto& clips = layer ? project.videoLayers[*layer] : project.clips;
        auto& nextClips = layer ? next.videoLayers[*layer] : next.clips;
        auto& changed = nextClips[static_cast<std::size_t>(selected - clips.data())];
        changed.trimTiming = selected->trimTiming ? *selected->trimTiming : timingForRate(*selected, project);
        auto& timing = *changed.trimTiming;
        // Nowe tempo zaczyna własne odwzorowanie na granicy wybranego fragmentu.
        // Podział i przycięcie dziedziczą te kotwice do następnej zmiany tempa.
        timing.audioSourceOrigin = timing.sourceIn;
        timing.audioTimelineOrigin = detail::startOf(changed);
        timing.audioSourceEnd = timing.sourceOut;
        changed.rateNum = rate.numerator();
        changed.rateDen = rate.denominator();
        if (changed.rateNum == changed.rateDen && !changed.sourceAnchor && changed.inUs < changed.outUs
            && (!changed.metadataSourceEnd || changed.outUs == changed.metadataSourceEnd->wholeUs)
            && (!changed.frameRange || (changed.inUs == changed.frameRange->in.timeUs
                && changed.outUs == changed.frameRange->end.timeUs))) {
            auto legacy = changed;
            legacy.trimTiming.reset();
            const auto prior = timingForRate(legacy, project);
            if (prior.sourceIn == timing.sourceIn && prior.sourceOut == timing.sourceOut
                && prior.frameIn == timing.frameIn) {
                changed.trimTiming.reset();
            }
        }
        for (auto& clip : nextClips) {
            if (&clip != &changed && detail::belongsTo(clip, *selected)) {
                clip.rateNum = changed.rateNum;
                clip.rateDen = changed.rateDen;
                clip.trimTiming = changed.trimTiming;
            }
            if (detail::belongsTo(clip, *selected)) {
                fitAudioFades(clip, TrimEdge::End);
            }
        }
        const auto oldEnd = clipEndTime(*selected);
        const auto newEnd = clipEndTime(changed);
        if (!changed.transformKeyframes.empty()) {
            retimeTransformAnimation(changed, transformDurationUs(*selected, oldEnd),
                                     transformDurationUs(changed, newEnd));
        }
        const auto delta = subtractPreciseTime(newEnd, oldEnd);
        if (video && !layer && delta != PreciseTimeUs{}) {
            const auto selectedStart = detail::startOf(*selected);
            for (auto& clip : next.clips) {
                if (detail::isShotMember(clip) && selectedStart < detail::startOf(clip)) {
                    detail::shiftClip(clip, delta);
                }
            }
        }
        if (!layer && detail::hasClipCollision(next, video ? TrackKind::Original : selected->track)) {
            return failure(video ? "Przesunięty dźwięk filmu koliduje z innym klipem na tej ścieżce."
                                 : "Klipy dźwięku nachodziłyby na siebie na tej samej ścieżce.");
        }
        if (const auto valid = validateProject(next); !valid) {
            return failure(valid.error);
        }
        // Kontroler i eksport muszą móc wyznaczyć liczbę klatek z nowej osi.
        static_cast<void>(frameIndexAtOrAfter(projectEndTime(next), Rate(next.profile.fpsNum, next.profile.fpsDen)));
        return {std::move(next), id, {}};
    } catch (const std::exception& error) {
        return failure(error.what());
    }
}

} // namespace montaz::core
