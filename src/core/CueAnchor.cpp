#include "core/CueAnchor.h"

#include "core/ClipEdit.h"
#include "core/Validate.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

const Clip* videoClip(const Project& project, std::string_view id)
{
    const auto clip = std::ranges::find_if(project.clips, [id](const Clip& item) {
        return item.track == TrackKind::Video && detail::sameId(item.id, id);
    });
    return clip == project.clips.end() ? nullptr : &*clip;
}

PreciseTimeUs sourceAt(const Clip& clip, const CueRange& source, PreciseTimeUs time)
{
    const auto end = clipEndTime(clip);
    const Rate rate(clip.rateNum, clip.rateDen);
    if (clip.reversed) {
        return !(time < end)
            ? subtractPreciseTime(source.start, scalePreciseTime(subtractPreciseTime(time, end), rate))
            : std::max(source.start, subtractPreciseTime(source.end,
                scalePreciseTime(subtractPreciseTime(time, detail::startOf(clip)), rate)));
    }
    if (!(time < end)) {
        return addPreciseTime(source.end, scalePreciseTime(subtractPreciseTime(time, end), rate));
    }
    return std::min(source.end, addSignedPreciseTime(source.start,
        scalePreciseTime(subtractPreciseTime(time, detail::startOf(clip)), rate)));
}

CueEditResult failure(std::string error)
{
    return {{}, {}, std::move(error)};
}

} // namespace

namespace detail {

CueRange cueClipSourceRange(const Project& project, const Clip& clip)
{
    if (clip.trimTiming) {
        return {clip.trimTiming->sourceIn, clip.trimTiming->sourceOut};
    }
    const auto source = std::ranges::find_if(project.sources, [&](const Source& item) {
        return sameId(item.id, clip.sourceId);
    });
    if (source == project.sources.end()) {
        throw std::invalid_argument("Brak źródła ujęcia.");
    }
    const auto stream = std::ranges::find(source->streams, clip.streamIndex, &Stream::index);
    if (stream == source->streams.end()) {
        throw std::invalid_argument("Brak strumienia obrazu ujęcia.");
    }
    const auto timing = trimTimingForRate(clip, *source, *stream);
    return {timing.sourceIn, timing.sourceOut};
}

PreciseTimeUs cueSourceAt(const Project& project, const Clip& clip, PreciseTimeUs time)
{
    const auto start = startOf(clip);
    const auto end = clipEndTime(clip);
    if (time < start || end < time) {
        throw std::invalid_argument("Ustaw zakres napisu wewnątrz wybranego ujęcia.");
    }
    return sourceAt(clip, cueClipSourceRange(project, clip), time);
}

std::optional<CueRange> projectCueAnchor(const Project& project, const Clip& clip, const CueAnchor& anchor)
{
    const auto source = cueClipSourceRange(project, clip);
    const auto in = std::max(anchor.sourceIn, source.start);
    const auto out = std::min(anchor.sourceOut, source.end);
    if (!(in < out)) {
        return std::nullopt;
    }
    const auto start = startOf(clip);
    const auto end = clipEndTime(clip);
    const Rate inverse(clip.rateDen, clip.rateNum);
    const auto onTimeline = [&](PreciseTimeUs point) {
        // Zachowaj dokładną granicę klipu także dla starszych zakresów
        // z długością zaokrąglaną do całej mikrosekundy.
        const auto offset = clip.reversed ? subtractPreciseTime(source.end, point)
                                          : subtractPreciseTime(point, source.start);
        return point == (clip.reversed ? source.start : source.end)
            ? end : std::min(end, addPreciseTime(start, scalePreciseTime(offset, inverse)));
    };
    const CueRange range{onTimeline(clip.reversed ? out : in), onTimeline(clip.reversed ? in : out)};
    return range.start < range.end ? std::optional{range} : std::nullopt;
}

TimeUs cueEndUs(PreciseTimeUs end)
{
    if (end.fraction.numerator() == 0) {
        return end.wholeUs;
    }
    if (end.wholeUs == std::numeric_limits<TimeUs>::max()) {
        throw std::overflow_error("Koniec napisu przekracza zakres czasu projektu.");
    }
    return end.wholeUs + 1;
}

PreciseTimeUs cueSplitTime(const Project& project, const Cue& cue, TimeUs timeUs)
{
    if (timeUs >= 0 && (cue.anchor || cue.startFraction.numerator() || cue.endFraction.numerator())) {
        const Rate fps(project.profile.fpsNum, project.profile.fpsDen);
        const auto frame = frameIndexAtOrAfter(timeUs, fps);
        if (frameStartUs(frame, fps) == timeUs) {
            return preciseFrameStart(frame, fps);
        }
    }
    return {timeUs, {}};
}

void splitCueAnchors(Project& project, const Id& leftClipId, const Id& rightClipId,
                     PreciseTimeUs sourceCut, bool reversed)
{
    const CueSplitBoundary cut{sourceCut, rightClipId};
    splitCueAnchors(project, leftClipId, std::span{&cut, 1}, reversed, std::numeric_limits<std::size_t>::max());
}

void splitCueAnchors(Project& project, const Id& clipId, std::span<const CueSplitBoundary> cuts,
                     bool reversed, std::size_t extraTextBytes)
{
    const auto belongs = [&clipId](const Cue& cue) {
        return cue.anchor && sameId(cue.anchor->clipId, clipId);
    };
    if (cuts.empty() || !std::ranges::any_of(project.cues, belongs)) {
        return;
    }
    const auto precedes = [reversed](PreciseTimeUs a, PreciseTimeUs b) { return reversed ? b < a : a < b; };
    std::vector<Cue> cues;
    cues.reserve(project.cues.size());
    for (auto& cue : project.cues) {
        if (belongs(cue)) {
            const auto first = reversed ? cue.anchor->sourceOut : cue.anchor->sourceIn;
            const auto last = reversed ? cue.anchor->sourceIn : cue.anchor->sourceOut;
            auto cut = std::ranges::upper_bound(cuts, first, precedes, &CueSplitBoundary::sourceTime);
            if (cut != cuts.begin()) {
                cue.anchor->clipId = std::prev(cut)->rightClipId;
            }
            for (; cut != cuts.end() && precedes(cut->sourceTime, last); ++cut) {
                const auto bytes = sizeof(Cue) + cue.text.size() + cue.style.fontFamily.size();
                if (bytes > extraTextBytes) {
                    throw std::invalid_argument("Podział przypiętych napisów przekracza limit rozmiaru projektu.");
                }
                extraTextBytes -= bytes;
                Cue left = cue;
                if (reversed) {
                    left.anchor->sourceIn = cue.anchor->sourceOut = cut->sourceTime;
                } else {
                    left.anchor->sourceOut = cue.anchor->sourceIn = cut->sourceTime;
                }
                cues.push_back(std::move(left));
                cue.id = newId();
                cue.anchor->clipId = cut->rightClipId;
            }
        }
        cues.push_back(std::move(cue));
    }
    project.cues = std::move(cues);
}

} // namespace detail

std::optional<CueRange> visibleCueRange(const Project& project, const Cue& cue)
{
    if (!cue.anchor) {
        return CueRange{{cue.startUs, cue.startFraction}, {cue.endUs, cue.endFraction}};
    }
    const auto* clip = videoClip(project, cue.anchor->clipId);
    return clip ? detail::projectCueAnchor(project, *clip, *cue.anchor) : std::nullopt;
}

CueEditResult pinCue(const Project& project, std::string_view cueId, std::string_view clipId)
{
    const auto* cue = findCue(project, cueId);
    if (!cue) {
        return failure("Nie znaleziono napisu. Zaznacz napis na osi czasu.");
    }
    const auto* clip = videoClip(project, clipId);
    if (!clip) {
        return failure("Nie można przypiąć napisu. Wybierz ujęcie obrazu.");
    }
    if (clip->freezeFrame) {
        return failure("Napis nad zamrożeniem ustaw bezpośrednio na osi czasu.");
    }
    if (cue->anchor) {
        return failure("Napis jest już przypięty. Odepnij go przed zmianą ujęcia.");
    }
    try {
        const auto range = *visibleCueRange(project, *cue);
        if (!(range.start < clipEndTime(*clip) && detail::startOf(*clip) < range.end)) {
            return failure("Nie można przypiąć napisu. Wybierz ujęcie, które pokrywa się z napisem na osi.");
        }
        const auto source = detail::cueClipSourceRange(project, *clip);
        auto next = project;
        auto& changed = next.cues[static_cast<std::size_t>(cue - project.cues.data())];
        const auto first = sourceAt(*clip, source, range.start);
        const auto last = sourceAt(*clip, source, range.end);
        changed.anchor = CueAnchor{clip->id, std::min(first, last), std::max(first, last)};
        if (const auto valid = validateProject(next); !valid) {
            return failure("Nie można przypiąć napisu. " + valid.error);
        }
        return {std::move(next), cue->id, {}};
    } catch (const std::exception& error) {
        return failure("Nie można przypiąć napisu. " + std::string(error.what()));
    }
}

CueEditResult unpinCue(const Project& project, std::string_view cueId)
{
    const auto* cue = findCue(project, cueId);
    if (!cue || !cue->anchor) {
        return failure("Nie można odpiąć napisu. Zaznacz przypięty napis.");
    }
    try {
        const auto range = visibleCueRange(project, *cue);
        if (!range) {
            return failure("Napis jest ukryty. Rozszerz ujęcie, aby go odpiąć.");
        }
        auto next = project;
        auto& changed = next.cues[static_cast<std::size_t>(cue - project.cues.data())];
        changed.anchor.reset();
        changed.startUs = range->start.wholeUs;
        changed.startFraction = range->start.fraction;
        changed.endUs = range->end.wholeUs;
        changed.endFraction = range->end.fraction;
        if (const auto valid = validateProject(next); !valid) {
            return failure("Nie można odpiąć napisu. " + valid.error);
        }
        static_cast<void>(frameIndexAtOrAfter(projectEndTime(next), Rate(next.profile.fpsNum, next.profile.fpsDen)));
        return {std::move(next), cue->id, {}};
    } catch (const std::exception& error) {
        return failure("Nie można odpiąć napisu. " + std::string(error.what()));
    }
}

} // namespace montaz::core
