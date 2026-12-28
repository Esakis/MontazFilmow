#include "core/Remove.h"

#include "core/ClipEdit.h"
#include "core/FreezeFrame.h"
#include "core/Validate.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

RemoveResult failure(std::string reason)
{
    return {std::nullopt, "Nie udało się usunąć klipu. " + std::move(reason)};
}

} // namespace

RemoveResult removeClip(const Project& project, std::string_view clipId, bool closeGap)
{
    const auto selected = std::ranges::find_if(project.clips, [clipId](const Clip& clip) {
        return detail::sameId(clip.id, clipId);
    });
    if (selected == project.clips.end()) {
        return failure("Wybierz klip na osi czasu.");
    }
    return removeClips(project, {selected->id}, closeGap);
}

RemoveResult removeClips(const Project& project, const std::vector<Id>& clipIds, bool closeGap)
{
    if (auto validation = validateProject(project); !validation) {
        return failure(std::move(validation.error));
    }

    try {
        const auto selected = detail::selectionMembers(project, clipIds);
        Project candidate = project;
        std::erase_if(candidate.clips, [&](const Clip& clip) {
            return selected.contains(clip.id);
        });
        std::vector<const Clip*> removedVideo;
        for (const Clip& clip : project.clips) {
            if (clip.track == TrackKind::Video && selected.contains(clip.id)) {
                removedVideo.push_back(&clip);
            }
        }
        std::erase_if(candidate.cues, [&](const Cue& cue) {
            return cue.anchor && std::ranges::any_of(removedVideo, [&](const Clip* video) {
                return detail::sameId(video->id, cue.anchor->clipId);
            });
        });

        if (closeGap && !removedVideo.empty()) {
            std::ranges::sort(removedVideo, std::less<PreciseTimeUs>{},
                              [](const Clip* clip) { return detail::startOf(*clip); });
            bool closingFreeze = false;
            for (auto item = removedVideo.rbegin(); item != removedVideo.rend(); ++item) {
                if ((*item)->freezeFrame) {
                    const auto start = detail::startOf(**item);
                    const auto end = clipEndTime(**item);
                    detail::shiftFreezeFrameOverlays(candidate, start, end, subtractPreciseTime(start, end));
                    closingFreeze = true;
                }
            }
            using Range = std::pair<PreciseTimeUs, PreciseTimeUs>;
            std::vector<Range> ranges;
            for (const Clip* clip : removedVideo) {
                const auto start = detail::startOf(*clip);
                const auto end = clipEndTime(*clip);
                if (!ranges.empty() && start < ranges.back().second) {
                    ranges.back().second = std::max(ranges.back().second, end);
                } else {
                    ranges.emplace_back(start, end);
                }
            }
            // Sumujemy wyłącznie wycięte przedziały obrazu przed danym ujęciem.
            std::vector<Range> shifts;
            PreciseTimeUs delta{};
            for (const auto& [start, end] : ranges) {
                delta = addSignedPreciseTime(delta, subtractPreciseTime(start, end));
                shifts.emplace_back(end, delta);
            }
            bool shifted = false;
            for (Clip& clip : candidate.clips) {
                if (detail::isShotMember(clip)) {
                    const auto boundary = std::ranges::upper_bound(
                        shifts, detail::startOf(clip), std::less<PreciseTimeUs>{}, &Range::first);
                    if (boundary != shifts.begin()) {
                        const auto shift = std::prev(boundary)->second;
                        if (closingFreeze) {
                            detail::shiftFreezeFrameShot(clip, shift);
                        } else {
                            detail::shiftClip(clip, shift);
                        }
                        shifted = true;
                    }
                }
            }
            if (shifted && (detail::hasClipCollision(candidate, TrackKind::Original)
                            || detail::hasClipCollision(candidate, TrackKind::Video))) {
                return failure("Domknięcie powoduje nakładanie się klipów. Usuń z pozostawieniem luki.");
            }
        }

        if (auto validation = validateProject(candidate); !validation) {
            return failure(std::move(validation.error));
        }
        return {std::move(candidate), {}};
    } catch (const std::invalid_argument& error) {
        return failure(error.what());
    } catch (const std::overflow_error&) {
        return failure("Domknięcie przekracza zakres dokładnego czasu. Usuń z pozostawieniem luki.");
    }
}

} // namespace montaz::core
