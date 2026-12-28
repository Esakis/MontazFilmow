#include "core/ClipClipboard.h"

#include "core/ClipEdit.h"
#include "core/Validate.h"

#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace montaz::core {
namespace {

Id linkKey(Id id)
{
    for (char& digit : id) {
        if (digit >= 'A' && digit <= 'F') {
            digit += 'a' - 'A';
        }
    }
    return id;
}

bool hasNewAudioCollision(const Project& before, const Project& after, TrackKind track)
{
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < after.clips.size(); ++i) {
        if (after.clips[i].track == track) {
            order.push_back(i);
        }
    }
    std::ranges::sort(order, [&](std::size_t left, std::size_t right) {
        return detail::startOf(after.clips[left]) < detail::startOf(after.clips[right]);
    });
    PreciseTimeUs latestEnd;
    PreciseTimeUs latestChangedEnd;
    for (const auto i : order) {
        const auto& clip = after.clips[i];
        const auto start = detail::startOf(clip);
        const bool changed = i >= before.clips.size() || start != detail::startOf(before.clips[i]);
        if (start < (changed ? latestEnd : latestChangedEnd)) {
            return true;
        }
        const auto end = clipEndTime(clip);
        latestEnd = std::max(latestEnd, end);
        if (changed) {
            latestChangedEnd = std::max(latestChangedEnd, end);
        }
    }
    return false;
}

} // namespace

ClipClipboard snapshotClip(const Project& project, std::string_view selectedId)
{
    const auto selected = std::ranges::find_if(project.clips, [selectedId](const Clip& clip) {
        return detail::sameId(clip.id, selectedId);
    });
    if (selected == project.clips.end()) {
        for (std::size_t i = 0; i < project.videoLayers.size(); ++i) {
            const auto& layer = project.videoLayers[i];
            const auto clip = std::ranges::find_if(layer, [selectedId](const Clip& item) {
                return detail::sameId(item.id, selectedId);
            });
            if (clip != layer.end()) {
                return {{*clip}, {}, i};
            }
        }
        return {};
    }

    ClipClipboard snapshot;
    snapshot.clips.push_back(*selected);
    if (selected->linkId) {
        const auto partner = std::ranges::find_if(project.clips, [&](const Clip& clip) {
            return clip.id != selected->id && detail::belongsTo(clip, *selected);
        });
        if (partner != project.clips.end()) {
            snapshot.clips.push_back(*partner);
        }
    }
    for (const Cue& cue : project.cues) {
        if (cue.anchor && std::ranges::any_of(snapshot.clips, [&](const Clip& clip) {
                return detail::sameId(cue.anchor->clipId, clip.id);
            })) {
            snapshot.cues.push_back(cue);
        }
    }
    return snapshot;
}

PasteClipResult insertClipSnapshot(const Project& project, const ClipClipboard& snapshot,
                                   std::optional<PreciseTimeUs> cursor)
{
    if (snapshot.clips.empty()) {
        return {{}, {}, "Schowek klipów jest pusty. Skopiuj klip z osi czasu."};
    }
    try {
        Project candidate = project;
        const auto& selected = snapshot.clips.front();
        auto destination = cursor ? *cursor : clipEndTime(selected);
        if (snapshot.videoLayer && (*snapshot.videoLayer >= candidate.videoLayers.size()
            || snapshot.clips.size() != 1 || selected.track != TrackKind::Video
            || selected.linkId || !snapshot.cues.empty())) {
            return {{}, {}, "Nieprawidłowy klip warstwy obrazu w schowku."};
        }
        if (!snapshot.videoLayer && detail::isShotMember(selected)) {
            std::vector<Clip*> shots;
            for (Clip& clip : candidate.clips) {
                if (clip.track == TrackKind::Video) {
                    shots.push_back(&clip);
                }
            }
            std::ranges::sort(shots, [](const Clip* left, const Clip* right) {
                return detail::startOf(*left) < detail::startOf(*right);
            });
            if (cursor) {
                const auto hit = std::ranges::find_if(shots, [&](const Clip* shot) {
                    return !(*cursor < detail::startOf(*shot)) && *cursor < clipEndTime(*shot);
                });
                if (hit != shots.end()) {
                    destination = detail::startOf(**hit);
                }
            }
            auto end = addSignedPreciseTime(destination,
                subtractPreciseTime(clipEndTime(selected), detail::startOf(selected)));
            // Każda napotkana luka może wchłonąć część lub całość przesunięcia.
            std::unordered_map<Id, PreciseTimeUs> linkedShifts;
            for (Clip* shot : shots) {
                const auto start = detail::startOf(*shot);
                if (cursor ? start < destination : !(detail::startOf(selected) < start)) {
                    continue;
                }
                if (!(start < end)) {
                    break;
                }
                const auto shift = subtractPreciseTime(end, start);
                detail::shiftClip(*shot, shift);
                end = clipEndTime(*shot);
                if (shot->linkId) {
                    linkedShifts.emplace(linkKey(*shot->linkId), shift);
                }
            }
            for (Clip& clip : candidate.clips) {
                if (clip.track == TrackKind::Original && clip.linkId) {
                    const auto shift = linkedShifts.find(linkKey(*clip.linkId));
                    if (shift != linkedShifts.end()) {
                        detail::shiftClip(clip, shift->second);
                    }
                }
            }
        }

        const auto delta = subtractPreciseTime(destination, detail::startOf(selected));
        const auto linkId = selected.linkId ? std::optional{newId()} : std::nullopt;
        auto& destinationClips = snapshot.videoLayer ? candidate.videoLayers[*snapshot.videoLayer] : candidate.clips;
        const auto firstNew = destinationClips.size();
        for (const Clip& original : snapshot.clips) {
            Clip clip = original;
            clip.id = newId();
            clip.linkId = linkId;
            detail::shiftClip(clip, delta);
            destinationClips.push_back(std::move(clip));
        }
        for (Cue cue : snapshot.cues) {
            if (!cue.anchor) {
                return {{}, {}, "Napis w schowku musi mieć kotwicę do klipu obrazu."};
            }
            const auto original = std::ranges::find_if(snapshot.clips, [&](const Clip& clip) {
                return detail::sameId(clip.id, cue.anchor->clipId);
            });
            if (original == snapshot.clips.end() || original->track != TrackKind::Video) {
                return {{}, {}, "Kotwica napisu musi wskazywać klip obrazu w schowku."};
            }
            cue.id = newId();
            cue.anchor->clipId = candidate.clips[firstNew + (original - snapshot.clips.begin())].id;
            candidate.cues.push_back(std::move(cue));
        }

        const auto selectedId = destinationClips[firstNew].id;
        for (const auto track : {TrackKind::Original, TrackKind::Music, TrackKind::Voice}) {
            if ((track == selected.track
                    || (track == TrackKind::Original && detail::isShotMember(selected)))
                && hasNewAudioCollision(project, candidate, track)) {
                return {{}, {}, "W tym miejscu klipy dźwiękowe nachodzą na siebie. Wybierz wolne miejsce na ścieżce."};
            }
        }
        if (auto validation = validateProject(candidate); !validation) {
            return {{}, {}, std::move(validation.error)};
        }
        const Rate fps(candidate.profile.fpsNum, candidate.profile.fpsDen);
        (void)frameIndexAtOrAfter(projectEndTime(candidate), fps);
        return {std::move(candidate), selectedId, {}};
    } catch (const std::invalid_argument&) {
        return {{}, {}, "Nieprawidłowy zakres klipu lub miejsce wstawienia."};
    } catch (const std::overflow_error&) {
        return {{}, {}, "Wstawienie przekracza zakres dokładnego czasu. Wybierz inne miejsce."};
    }
}

} // namespace montaz::core
