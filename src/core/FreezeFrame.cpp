#include "core/FreezeFrame.h"
#include "core/Stabilization.h"

#include "core/ClipEdit.h"
#include "core/CueAnchor.h"
#include "core/Split.h"
#include "core/TransformAnimation.h"
#include "core/Validate.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

using detail::startOf;

constexpr auto durationError = "Podaj długość zamrożenia od 0,1 do 60 s.";
constexpr auto transitionError = "Zamrożenie zmieniłoby istniejące przejście. Wybierz inną pozycję lub długość.";

auto findClip(const Project& project, std::string_view id)
{
    return std::ranges::find_if(project.clips, [id](const Clip& clip) {
        return clip.track == TrackKind::Video && detail::sameId(clip.id, id);
    });
}

bool validDuration(TimeUs durationUs)
{
    return durationUs >= minFreezeFrameDurationUs && durationUs <= maxFreezeFrameDurationUs;
}

FreezeFrameEdit finish(Project next, Id id)
{
    if (const auto valid = validateProject(next); !valid) {
        return {{}, {}, valid.error};
    }
    const Rate fps(next.profile.fpsNum, next.profile.fpsDen);
    const auto& freeze = *findClip(next, id);
    if (frameIndexAtOrAfter(startOf(freeze), fps) == frameIndexAtOrAfter(clipEndTime(freeze), fps)) {
        return {{}, {}, "Zamrożenie musi obejmować co najmniej jedną klatkę filmu."};
    }
    static_cast<void>(frameIndexAtOrAfter(projectEndTime(next), fps));
    return {std::move(next), std::move(id), {}};
}

void shiftShots(Project& project, PreciseTimeUs from, PreciseTimeUs delta)
{
    for (auto& clip : project.clips) {
        if (detail::isShotMember(clip) && !(startOf(clip) < from)) {
            detail::shiftFreezeFrameShot(clip, delta);
        }
    }
}

} // namespace

void detail::shiftFreezeFrameShot(Clip& clip, PreciseTimeUs delta)
{
    const auto oldStart = startOf(clip);
    const auto oldTiming = clip.trimTiming;
    shiftClip(clip, delta);
    if (oldTiming && clip.linkId) {
        // Po zmianie położenia granica cięcia i kotwica mogą zaokrąglić się
        // inaczej na siatce PCM. Pierwsza próbka po pauzie zachowuje adres źródła.
        auto& origin = clip.trimTiming->audioTimelineOrigin;
        const auto startShift = sampleIndexAtOrAfter(startOf(clip)) - sampleIndexAtOrAfter(oldStart);
        const auto originShift = sampleIndexAtOrAfter(origin) - sampleIndexAtOrAfter(oldTiming->audioTimelineOrigin);
        const auto correction = scalePreciseTime({startShift - originShift, {}}, Rate(1'000'000, 48'000));
        origin = addSignedPreciseTime(origin, correction);
    }
}

void detail::shiftFreezeFrameOverlays(Project& project, PreciseTimeUs first, PreciseTimeUs boundary,
                                      PreciseTimeUs delta)
{
    const auto overlaps = [&](PreciseTimeUs start, PreciseTimeUs end) {
        return start < boundary && first < end;
    };
    for (auto& lane : project.videoLayers) {
        for (auto& clip : lane) {
            if (overlaps(startOf(clip), clipEndTime(clip))) {
                throw std::invalid_argument("Granica zamrożenia przecina klip na V2 lub V3.");
            }
            if (!(startOf(clip) < boundary)) {
                shiftClip(clip, delta);
            }
        }
    }
    for (auto& cue : project.cues) {
        if (cue.anchor) {
            continue;
        }
        if (overlaps({cue.startUs, cue.startFraction}, {cue.endUs, cue.endFraction})) {
            throw std::invalid_argument("Granica zamrożenia przecina napis na osi czasu.");
        }
        if (!(PreciseTimeUs{cue.startUs, cue.startFraction} < boundary)) {
            const auto start = addSignedPreciseTime({cue.startUs, cue.startFraction}, delta);
            const auto end = addSignedPreciseTime({cue.endUs, cue.endFraction}, delta);
            cue.startUs = start.wholeUs;
            cue.startFraction = start.fraction;
            cue.endUs = end.wholeUs;
            cue.endFraction = end.fraction;
        }
    }
}

FreezeFrameEdit insertFreezeFrame(const Project& project, std::string_view clipId,
                                  PreciseTimeUs cut, const FrozenFrame& frame, TimeUs durationUs)
{
    if (!validDuration(durationUs)) {
        return {{}, {}, durationError};
    }
    if (const auto valid = validateProject(project); !valid) {
        return {{}, {}, valid.error};
    }
    try {
        const auto shot = findClip(project, clipId);
        if (shot == project.clips.end() || shot->freezeFrame || cut < startOf(*shot)
            || !(cut < clipEndTime(*shot))) {
            return {{}, {}, "Wybierz klatkę wewnątrz nagrania na ścieżce V1."};
        }
        const auto source = std::ranges::find_if(project.sources, [&](const Source& item) {
            return detail::sameId(item.id, shot->sourceId);
        });
        if (source->isStill) {
            return {{}, {}, "Zamrożenie klatki wymaga nagrania wideo na V1."};
        }
        for (const auto& layer : project.videoLayers) {
            if (std::ranges::any_of(layer, [&](const Clip& clip) {
                    return !(cut < startOf(clip)) && cut < clipEndTime(clip);
                })) {
                return {{}, {}, "Klatkę na V1 pokrywa klip na V2 lub V3. Wybierz inną pozycję."};
            }
        }
        for (const auto& cue : project.cues) {
            const auto range = visibleCueRange(project, cue);
            if (range && !(cut < range->start) && cut < range->end) {
                return {{}, {}, "W tej pozycji jest napis. Wybierz klatkę poza zakresem napisu."};
            }
        }

        Project next;
        if (cut == startOf(*shot)) {
            next = project;
        } else {
            auto split = splitClipAtTime(project, shot->id, cut);
            if (!split.project) {
                return {{}, {}, split.error.empty() ? "Nie udało się rozdzielić nagrania w tej pozycji."
                                                     : std::move(split.error)};
            }
            next = std::move(*split.project);
        }
        const PreciseTimeUs duration{durationUs, {}};
        detail::shiftFreezeFrameOverlays(next, cut, cut, duration);
        shiftShots(next, cut, duration);
        pruneVideoTransitions(next);
        if (next.videoTransitions.size() != project.videoTransitions.size()) {
            return {{}, {}, transitionError};
        }

        Clip hold;
        hold.sourceId = shot->sourceId;
        hold.streamIndex = shot->streamIndex;
        hold.startUs = cut.wholeUs;
        hold.startFraction = cut.fraction;
        hold.effects = shot->effects;
        hold.backgroundRemoval = shot->backgroundRemoval;
        hold.fitOverride = shot->fitOverride;
        hold.videoTransform = evaluateTransform(*shot, cut.wholeUs - shot->startUs);
        hold.freezeFrame = FreezeFrame{frame, duration};
        if (const auto& curve = shot->stabilization.curve) {
            if (const auto* sample = curve->at(frame.frame.presentationIndex, frame.frame.timeUs);
                sample && sample->zoom > 1) {
                // Zamrożenie utrwala korekcję tej klatki niezależnie od późniejszych edycji ujęcia.
                auto frozen = std::make_shared<StabilizationCurve>();
                frozen->stamp = curve->stamp;
                frozen->streamIndex = curve->streamIndex;
                frozen->sourceIn = curve->sourceIn;
                frozen->sourceOut = curve->sourceOut;
                frozen->strength = curve->strength;
                frozen->firstIndex = frame.frame.presentationIndex;
                frozen->samples.push_back(*sample);
                hold.stabilization.curve = std::move(frozen);
            }
        }
        const auto id = hold.id;
        next.clips.push_back(std::move(hold));
        return finish(std::move(next), id);
    } catch (const std::exception& error) {
        return {{}, {}, error.what()};
    }
}

FreezeFrameEdit resizeFreezeFrame(const Project& project, std::string_view clipId, TimeUs durationUs)
{
    if (!validDuration(durationUs)) {
        return {{}, {}, durationError};
    }
    const auto current = findClip(project, clipId);
    if (current == project.clips.end() || !current->freezeFrame) {
        return {{}, {}, "Wybierz zamrożenie na ścieżce V1."};
    }
    try {
        Project next = project;
        auto& changed = next.clips[current - project.clips.begin()];
        const auto oldEnd = clipEndTime(*current);
        changed.freezeFrame->duration = {durationUs, {}};
        const auto newEnd = clipEndTime(changed);
        const auto delta = subtractPreciseTime(newEnd, oldEnd);
        if (delta != PreciseTimeUs{}) {
            detail::shiftFreezeFrameOverlays(next, std::min(newEnd, oldEnd), oldEnd, delta);
            shiftShots(next, oldEnd, delta);
            pruneVideoTransitions(next);
            if (next.videoTransitions.size() != project.videoTransitions.size()) {
                return {{}, {}, transitionError};
            }
        }
        return finish(std::move(next), current->id);
    } catch (const std::exception& error) {
        return {{}, {}, error.what()};
    }
}

} // namespace montaz::core
