#include "core/Cue.h"

#include "core/ClipEdit.h"
#include "core/CueAnchor.h"
#include "core/Validate.h"

#include <limits>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

auto cuePosition(const Project& project, std::string_view id)
{
    return std::ranges::find_if(project.cues, [id](const Cue& cue) {
        return detail::sameId(cue.id, id);
    });
}

CueEditResult checked(Project project, Id id)
{
    if (const auto validation = validateProject(project); !validation) {
        return {{}, {}, "Nie można zmienić napisów. " + validation.error};
    }
    try {
        (void)frameIndexAtOrAfter(projectEndTime(project), Rate(project.profile.fpsNum, project.profile.fpsDen));
    } catch (const std::overflow_error&) {
        return {{}, {}, "Czas napisu wykracza poza zakres projektu. Wybierz wcześniejszą pozycję."};
    }
    return {std::move(project), std::move(id), {}};
}

CueEditResult missingCue()
{
    return {{}, {}, "Nie znaleziono napisu. Zaznacz napis na osi czasu."};
}

CueEditResult invalidRange()
{
    return {{}, {}, "Ustaw nieujemny początek i koniec późniejszy od początku napisu."};
}

} // namespace

const Cue* findCue(const Project& project, std::string_view cueId)
{
    const auto position = cuePosition(project, cueId);
    return position != project.cues.end() ? &*position : nullptr;
}

CueEditResult addCue(const Project& project, TimeUs startUs, std::string text,
                     TimeUs durationUs, CaptionStyle style)
{
    if (startUs < 0 || durationUs <= 0) {
        return invalidRange();
    }
    if (startUs > std::numeric_limits<TimeUs>::max() - durationUs) {
        return {{}, {}, "Napis wykracza poza zakres czasu. Wybierz wcześniejszy początek."};
    }
    auto next = project;
    auto& cue = next.cues.emplace_back(Cue{newId(), startUs, startUs + durationUs,
                                          std::move(text), std::move(style)});
    const auto id = cue.id;
    return checked(std::move(next), id);
}

CueEditResult setCueText(const Project& project, std::string_view cueId, std::string text)
{
    const auto position = cuePosition(project, cueId);
    if (position == project.cues.end()) {
        return missingCue();
    }
    auto next = project;
    next.cues[position - project.cues.begin()].text = std::move(text);
    return checked(std::move(next), position->id);
}

CueEditResult setCueStyle(const Project& project, std::string_view cueId, CaptionStyle style)
{
    const auto position = cuePosition(project, cueId);
    if (position == project.cues.end()) {
        return missingCue();
    }
    auto next = project;
    next.cues[position - project.cues.begin()].style = std::move(style);
    return checked(std::move(next), position->id);
}

CueEditResult setCueRange(const Project& project, std::string_view cueId, TimeUs startUs, TimeUs endUs)
{
    const auto* cue = findCue(project, cueId);
    return cue ? editCue(project, cueId, startUs, endUs, cue->text) : missingCue();
}

CueEditResult editCue(const Project& project, std::string_view cueId,
                      TimeUs startUs, TimeUs endUs, std::string text)
{
    const auto position = cuePosition(project, cueId);
    if (position == project.cues.end()) {
        return missingCue();
    }
    if (startUs < 0 || endUs <= startUs) {
        return invalidRange();
    }
    auto next = project;
    auto& cue = next.cues[position - project.cues.begin()];
    if (auto& anchor = cue.anchor) {
        try {
            const auto range = visibleCueRange(project, *position);
            const auto* clip = trimVideoClip(project, anchor->clipId);
            if (!range || !clip) {
                return {{}, {}, "Rozszerz ujęcie, aby odsłonić napis i zmienić jego czas."};
            }
            // Niezmienione pola zachowują pełną granicę, również poza przycięciem.
            if (startUs != range->start.wholeUs) {
                (clip->reversed ? anchor->sourceOut : anchor->sourceIn) =
                    detail::cueSourceAt(project, *clip, {startUs, {}});
            }
            if (endUs != detail::cueEndUs(range->end)) {
                (clip->reversed ? anchor->sourceIn : anchor->sourceOut) =
                    detail::cueSourceAt(project, *clip, {endUs, {}});
            }
            if (!detail::projectCueAnchor(project, *clip, *anchor)) {
                return {{}, {}, "Ustaw niepusty zakres napisu wewnątrz ujęcia."};
            }
        } catch (const std::exception& error) {
            return {{}, {}, "Nie można zmienić czasu napisu. " + std::string(error.what())};
        }
    } else {
        if (startUs != cue.startUs) {
            cue.startUs = startUs;
            cue.startFraction = {};
        }
        if (endUs != detail::cueEndUs({cue.endUs, cue.endFraction})) {
            cue.endUs = endUs;
            cue.endFraction = {};
        }
    }
    cue.text = std::move(text);
    return checked(std::move(next), position->id);
}

CueEditResult moveCue(const Project& project, std::string_view cueId, TimeUs startUs)
{
    const auto* cue = findCue(project, cueId);
    if (!cue) {
        return missingCue();
    }
    if (cue->anchor) {
        try {
            const auto range = visibleCueRange(project, *cue);
            const auto* clip = trimVideoClip(project, cue->anchor->clipId);
            if (!range || !clip || startUs < 0) {
                return {{}, {}, "Ustaw początek napisu wewnątrz widocznego ujęcia."};
            }
            const auto delta = PreciseTimeUs{startUs - range->start.wholeUs, {}};
            if (addSignedPreciseTime(range->start, delta) < detail::startOf(*clip)
                || clipEndTime(*clip) < addSignedPreciseTime(range->end, delta)) {
                return {{}, {}, "Przesuń napis wewnątrz przypiętego ujęcia."};
            }
            const auto sourceDelta = scalePreciseTime(clip->reversed ? subtractPreciseTime({}, delta) : delta,
                                                      Rate(clip->rateNum, clip->rateDen));
            auto next = project;
            auto& anchor = *next.cues[static_cast<std::size_t>(cue - project.cues.data())].anchor;
            anchor.sourceIn = addSignedPreciseTime(anchor.sourceIn, sourceDelta);
            anchor.sourceOut = addSignedPreciseTime(anchor.sourceOut, sourceDelta);
            return checked(std::move(next), cue->id);
        } catch (const std::exception& error) {
            return {{}, {}, "Nie można przesunąć napisu. " + std::string(error.what())};
        }
    }
    if (cue->startUs < 0 || startUs < 0) {
        return invalidRange();
    }
    const auto delta = startUs - cue->startUs;
    if (delta > 0 && cue->endUs > std::numeric_limits<TimeUs>::max() - delta) {
        return {{}, {}, "Napis wykracza poza zakres czasu. Wybierz wcześniejszy początek."};
    }
    auto next = project;
    auto& moved = next.cues[static_cast<std::size_t>(cue - project.cues.data())];
    moved.startUs = startUs;
    moved.endUs += delta;
    return checked(std::move(next), cue->id);
}

CueEditResult trimCue(const Project& project, std::string_view cueId, TrimEdge edge, TimeUs timeUs)
{
    const auto* cue = findCue(project, cueId);
    if (!cue) {
        return missingCue();
    }
    const auto range = visibleCueRange(project, *cue);
    if (!range) {
        return {{}, {}, "Rozszerz ujęcie, aby odsłonić napis i zmienić jego czas."};
    }
    return setCueRange(project, cueId, edge == TrimEdge::Start ? timeUs : range->start.wholeUs,
        edge == TrimEdge::End ? timeUs : detail::cueEndUs(range->end));
}

CueEditResult splitCue(const Project& project, std::string_view cueId, TimeUs timeUs)
{
    const auto position = cuePosition(project, cueId);
    if (position == project.cues.end()) {
        return missingCue();
    }
    try {
        const auto range = visibleCueRange(project, *position);
        const auto cut = detail::cueSplitTime(project, *position, timeUs);
        if (!range || !(range->start < cut && cut < range->end)) {
            return {{}, {}, "Ustaw kursor wewnątrz napisu, żeby go podzielić."};
        }
        auto next = project;
        auto left = next.cues.begin() + (position - project.cues.begin());
        Cue right = *left;
        right.id = newId();
        if (left->anchor) {
            const auto* clip = trimVideoClip(project, left->anchor->clipId);
            const auto sourceCut = detail::cueSourceAt(project, *clip, cut);
            if (clip->reversed) {
                left->anchor->sourceIn = right.anchor->sourceOut = sourceCut;
            } else {
                left->anchor->sourceOut = right.anchor->sourceIn = sourceCut;
            }
        } else {
            right.startUs = cut.wholeUs;
            right.startFraction = cut.fraction;
            left->endUs = cut.wholeUs;
            left->endFraction = cut.fraction;
        }
        const auto id = right.id;
        next.cues.insert(left + 1, std::move(right));
        return checked(std::move(next), id);
    } catch (const std::exception& error) {
        return {{}, {}, "Nie można podzielić napisu. " + std::string(error.what())};
    }
}

CueEditResult removeCue(const Project& project, std::string_view cueId)
{
    const auto position = cuePosition(project, cueId);
    if (position == project.cues.end()) {
        return missingCue();
    }
    auto next = project;
    next.cues.erase(next.cues.begin() + (position - project.cues.begin()));
    return checked(std::move(next), {});
}

} // namespace montaz::core
