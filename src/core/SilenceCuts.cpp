#include "core/SilenceCuts.h"

#include "core/ClipEdit.h"
#include "core/Split.h"
#include "core/Trim.h"

#include <functional>
#include <utility>

namespace montaz::core {
namespace {

struct Fragment {
    CueRange before;
    std::vector<Clip> clips;
    PreciseTimeUs shift;
};

std::vector<Clip> separateRight(Project& prefix, const Id& id, PreciseTimeUs cut)
{
    auto split = splitClipAtTime(prefix, id, cut);
    if (!split.project) {
        throw std::invalid_argument(split.error.empty()
            ? "Nie można zapisać dokładnej granicy ciszy." : split.error);
    }

    const auto right = std::ranges::find(split.project->clips, split.rightVideoClipId, &Clip::id);
    std::vector<Clip> suffix;
    for (const auto& clip : split.project->clips) {
        if (detail::belongsTo(clip, *right)) {
            suffix.push_back(clip);
        }
    }
    auto left = removeClip(*split.project, right->id);
    if (!left) {
        throw std::invalid_argument(left.error);
    }
    prefix = std::move(*left.project);
    return suffix;
}

bool intersects(std::span<const CueRange> ranges, CueRange item)
{
    const auto next = std::ranges::upper_bound(ranges, item.start, std::less<PreciseTimeUs>{}, &CueRange::end);
    return next != ranges.end() && next->start < item.end;
}

std::vector<CueRange> rippleFootprint(const Project& project, PreciseTimeUs clipStart,
    CueRange editedTail, PreciseTimeUs shift)
{
    std::vector<CueRange> footprint{editedTail};
    for (const auto& clip : project.clips) {
        const auto start = detail::startOf(clip);
        if (clip.track == TrackKind::Video && clipStart < start) {
            const auto end = clipEndTime(clip);
            footprint.push_back({start, end});
            footprint.push_back({addSignedPreciseTime(start, shift), addSignedPreciseTime(end, shift)});
        }
    }

    std::ranges::sort(footprint, std::less<PreciseTimeUs>{}, &CueRange::start);
    std::size_t count = 0;
    for (const auto range : footprint) {
        if (count != 0 && !(footprint[count - 1].end < range.start)) {
            auto& end = footprint[count - 1].end;
            end = std::max(end, range.end);
        } else {
            footprint[count++] = range;
        }
    }
    footprint.resize(count);
    return footprint;
}

void useExactTimingIfCompatible(Project& prefix, const Source& source, PreciseTimeUs end)
{
    const auto& original = prefix.clips.front();
    if (original.trimTiming || original.rateNum == original.rateDen) {
        return;
    }
    const auto stream = std::ranges::find(source.streams,
        original.frameRange ? original.frameRange->streamIndex : original.streamIndex, &Stream::index);
    // Starszy zapis tempa można doprecyzować, jeśli zachowuje ten sam koniec na osi.
    const auto timing = trimTimingForRate(original, source, *stream);
    auto exact = original;
    exact.trimTiming = timing;
    exact.inUs = timing.sourceIn.wholeUs;
    exact.outUs = timing.sourceOut.wholeUs;
    if (clipEndTime(exact) != end) {
        return;
    }
    for (auto& clip : prefix.clips) {
        clip.trimTiming = timing;
        clip.inUs = exact.inUs;
        clip.outUs = exact.outUs;
    }
}

} // namespace

SilenceTarget silenceTarget(const Project& project, std::string_view clipId)
{
    const auto selected = std::ranges::find_if(project.clips, [clipId](const Clip& clip) {
        return detail::sameId(clip.id, clipId);
    });
    if (selected == project.clips.end()) {
        return {};
    }
    if (selected->track == TrackKind::Voice || selected->track == TrackKind::Music) {
        return {&*selected, nullptr};
    }
    if (!selected->linkId) {
        return {};
    }
    const auto partner = std::ranges::find_if(project.clips, [&](const Clip& clip) {
        return clip.track != selected->track && detail::belongsTo(clip, *selected);
    });
    if (partner == project.clips.end()) {
        return {};
    }
    return selected->track == TrackKind::Video ? SilenceTarget{&*partner, &*selected}
                                               : SilenceTarget{&*selected, &*partner};
}

RemoveResult cutSilence(const Project& project, SilenceTarget target, const Source& source,
                        std::span<const CueRange> ranges, bool closeGaps)
{
    if (!target.audio || ranges.empty() || ranges.size() > maxSilenceRanges) {
        return {{}, "Wybierz fragmenty ciszy do wycięcia."};
    }
    try {
        const auto& selected = target.video ? *target.video : *target.audio;
        const auto start = detail::startOf(selected);
        const auto end = clipEndTime(selected);
        for (std::size_t i = 0; i < ranges.size(); ++i) {
            const auto& range = ranges[i];
            if (range.start < start || end < range.end || !(range.start < range.end)
                || (i > 0 && !(ranges[i - 1].end < range.start))
                || (range.start == start && range.end == end)) {
                return {{}, "Wybrane cięcia muszą zostawić część klipu."};
            }
        }

        const auto rippleTrack = [&](const Clip& clip) {
            return target.video ? detail::isShotMember(clip) : clip.track == selected.track;
        };
        PreciseTimeUs totalShift{};
        if (closeGaps) {
            for (const auto& range : ranges) {
                totalShift = addSignedPreciseTime(totalShift, subtractPreciseTime(range.start, range.end));
            }
        }
        const auto footprint = closeGaps && target.video
            ? rippleFootprint(project, start, {ranges.front().start, end}, totalShift)
            : std::vector<CueRange>{};
        const auto affected = footprint.empty() ? ranges : std::span<const CueRange>(footprint);
        if (target.video) {
            for (const auto& layer : project.videoLayers) {
                if (std::ranges::any_of(layer, [&](const Clip& clip) {
                    return intersects(affected, {detail::startOf(clip), clipEndTime(clip)});
                })) {
                    return {{}, "Cięcie zmieniłoby synchronizację z warstwą V2 lub V3."};
                }
            }
        }

        // Podział i usuwanie walidują tylko roboczy prefiks z jednego źródła.
        // Krzywa stabilizacji jest wspólna dla fragmentów i wraca przed walidacją projektu.
        Project prefix;
        prefix.profile = project.profile;
        prefix.sources.push_back(source);
        prefix.clips.push_back(selected);
        prefix.clips.front().stabilization = {};
        if (target.video) {
            prefix.clips.push_back(*target.audio);
        }
        useExactTimingIfCompatible(prefix, source, end);
        std::vector<Fragment> kept;
        auto prefixEnd = end;
        for (auto range = ranges.rbegin(); range != ranges.rend(); ++range) {
            if (range->end < prefixEnd) {
                kept.push_back({{range->end, prefixEnd}, separateRight(prefix, selected.id, range->end), {}});
            }
            if (start < range->start) {
                static_cast<void>(separateRight(prefix, selected.id, range->start));
            } else {
                auto removed = removeClip(prefix, selected.id);
                if (!removed) {
                    return removed;
                }
                prefix = std::move(*removed.project);
            }
            prefixEnd = range->start;
        }
        if (!prefix.clips.empty()) {
            kept.push_back({{start, prefixEnd}, std::move(prefix.clips), {}});
        }
        std::ranges::reverse(kept);

        Project candidate = project;
        std::erase_if(candidate.clips, [&](const Clip& clip) { return detail::belongsTo(clip, selected); });
        if (closeGaps) {
            PreciseTimeUs shift{};
            auto cut = ranges.begin();
            for (auto& part : kept) {
                while (cut != ranges.end() && !(part.before.start < cut->end)) {
                    shift = addSignedPreciseTime(shift, subtractPreciseTime(cut->start, cut->end));
                    ++cut;
                }
                part.shift = shift;
                for (auto& clip : part.clips) {
                    detail::shiftClip(clip, shift);
                }
            }
            for (auto& clip : candidate.clips) {
                if (rippleTrack(clip) && start < detail::startOf(clip)) {
                    detail::shiftClip(clip, totalShift);
                }
            }
        }

        if (target.video) {
            for (auto& cue : candidate.cues) {
                if (!cue.anchor) {
                    if (intersects(affected, *visibleCueRange(project, cue))) {
                        return {{}, "Cięcie naruszyłoby synchronizację napisu ustawionego na osi."};
                    }
                    continue;
                }
                if (!detail::sameId(cue.anchor->clipId, selected.id)) {
                    continue;
                }
                const auto before = detail::projectCueAnchor(prefix, selected, *cue.anchor);
                const auto part = before ? std::ranges::upper_bound(kept, before->start,
                    std::less<PreciseTimeUs>{}, [](const Fragment& f) { return f.before.end; }) : kept.begin();
                if (part != kept.end() && (!before || (!(before->start < part->before.start)
                    && !(part->before.end < before->end)))) {
                    const auto video = std::ranges::find(part->clips, TrackKind::Video, &Clip::track);
                    cue.anchor->clipId = video->id;
                    auto expected = before;
                    if (expected) {
                        expected->start = addSignedPreciseTime(expected->start, part->shift);
                        expected->end = addSignedPreciseTime(expected->end, part->shift);
                    }
                    if (detail::projectCueAnchor(prefix, *video, *cue.anchor) == expected) {
                        continue;
                    }
                }
                return {{}, "Cięcie usunęłoby lub skróciło napis przypięty do ujęcia."};
            }
            for (auto& transition : candidate.videoTransitions) {
                if (detail::sameId(transition.fromId, selected.id)) {
                    if (kept.back().before.end != end) {
                        return {{}, "Cięcie objęłoby brzeg ujęcia używany przez przejście."};
                    }
                    transition.fromId = std::ranges::find(kept.back().clips, TrackKind::Video, &Clip::track)->id;
                }
                if (detail::sameId(transition.toId, selected.id)) {
                    if (kept.front().before.start != start) {
                        return {{}, "Cięcie objęłoby brzeg ujęcia używany przez przejście."};
                    }
                    transition.toId = std::ranges::find(kept.front().clips, TrackKind::Video, &Clip::track)->id;
                }
            }
        }

        for (auto& part : kept) {
            for (auto& clip : part.clips) {
                if (clip.track == TrackKind::Video) {
                    clip.stabilization = selected.stabilization;
                }
                candidate.clips.push_back(std::move(clip));
            }
        }
        if (closeGaps && (detail::hasClipCollision(candidate, selected.track)
            || (target.video && detail::hasClipCollision(candidate, TrackKind::Original)))) {
            return {{}, "Domknięcie powoduje nakładanie się klipów. Spróbuj pozostawić luki."};
        }
        const auto transitions = candidate.videoTransitions.size();
        pruneVideoTransitions(candidate);
        if (candidate.videoTransitions.size() != transitions) {
            return {{}, "Cięcie lub domknięcie naruszyłoby istniejące przejście między ujęciami."};
        }
        return {std::move(candidate), {}};
    } catch (const std::exception& error) {
        return {{}, error.what()};
    }
}

} // namespace montaz::core
