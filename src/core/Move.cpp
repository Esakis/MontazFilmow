#include "core/Move.h"

#include "core/Append.h"
#include "core/AudioEdits.h"
#include "core/ClipEdit.h"
#include "core/Trim.h"
#include "core/Validate.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

using detail::belongsTo;
using detail::isShotMember;
using detail::sameId;
using detail::shiftClip;
using detail::startOf;

const Clip* insertionTarget(const Project& project, std::string_view beforeVideoId)
{
    if (beforeVideoId.empty()) {
        return nullptr;
    }
    const auto target = std::ranges::find_if(project.clips, [beforeVideoId](const Clip& clip) {
        return clip.track == TrackKind::Video && sameId(clip.id, beforeVideoId);
    });
    if (target == project.clips.end()) {
        throw std::invalid_argument("Ujęcie docelowe nie istnieje. Wskaż ponownie miejsce wstawienia.");
    }
    return &*target;
}

MoveResult failure(std::string_view operation, std::string reason)
{
    return {std::nullopt, {}, std::string(operation) + " " + std::move(reason)};
}

std::string collision(const Project& project, TrackKind track)
{
    if (!detail::hasClipCollision(project, track)) {
        return {};
    }
    switch (track) {
    case TrackKind::Video:
        return "W tym miejscu ujęcia nachodzą na siebie. Wybierz wolne miejsce lub znacznik wstawienia.";
    case TrackKind::Original:
        return "W tym miejscu klipy dźwięku filmu nachodzą na siebie. Wybierz inne miejsce.";
    default:
        return "W tym miejscu klipy w tej samej ścieżce nachodzą na siebie. Wybierz inne miejsce.";
    }
}

template <typename Edit>
MoveResult editProject(const Project& project, std::string_view operation, Edit edit)
{
    if (auto validation = validateProject(project); !validation) {
        return failure(operation, std::move(validation.error));
    }
    try {
        Project candidate = project;
        Id videoId = edit(candidate);
        for (const auto track : {TrackKind::Video, TrackKind::Original, TrackKind::Music, TrackKind::Voice}) {
            if (auto error = collision(candidate, track); !error.empty()) {
                return failure(operation, std::move(error));
            }
        }
        if (auto validation = validateProject(candidate); !validation) {
            return failure(operation, std::move(validation.error));
        }
        return {std::move(candidate), std::move(videoId), {}};
    } catch (const std::invalid_argument& error) {
        return failure(operation, error.what());
    } catch (const std::overflow_error&) {
        return failure(operation, "Wynik wykracza poza zakres dokładnego czasu. Wybierz inne miejsce.");
    }
}

const Clip& requireShot(const Project& project, std::string_view clipId)
{
    if (const auto* video = moveVideoClip(project, clipId)) {
        return *video;
    }
    throw std::invalid_argument("Wybierz ujęcie lub jego powiązany dźwięk filmu.");
}

} // namespace

const Clip* moveVideoClip(const Project& project, std::string_view clipId)
{
    return trimVideoClip(project, clipId);
}

MoveResult moveClip(const Project& project, std::string_view clipId, PreciseTimeUs start)
{
    const auto* audio = independentAudioClip(project, clipId);
    return editProject(project, audio ? "Nie udało się przesunąć dźwięku."
                                     : "Nie udało się przesunąć ujęcia.", [&](Project& candidate) {
        const auto& selected = audio ? *audio : requireShot(project, clipId);
        if (start.wholeUs < 0) {
            throw std::invalid_argument("Wskaż miejsce od początku osi czasu.");
        }
        const auto delta = subtractPreciseTime(start, startOf(selected));
        for (Clip& clip : candidate.clips) {
            if (belongsTo(clip, selected)) {
                shiftClip(clip, delta);
            }
        }
        return selected.id;
    });
}

MoveResult moveClips(const Project& project, const std::vector<Id>& clipIds, PreciseTimeUs delta)
{
    return editProject(project, "Przesunięcie grupy nie powiodło się.", [&](Project& candidate) {
        const auto selected = detail::selectionMembers(project, clipIds);
        for (Clip& clip : candidate.clips) {
            if (selected.contains(clip.id)) {
                if (addSignedPreciseTime(startOf(clip), delta) < PreciseTimeUs{}) {
                    throw std::invalid_argument("Zaznaczenie wykracza przed początek osi czasu.");
                }
                shiftClip(clip, delta);
            }
        }
        return clipIds.front();
    });
}

MoveResult reorderClip(const Project& project, std::string_view clipId, std::string_view beforeVideoId)
{
    return editProject(project, "Nie udało się zmienić kolejności ujęć.", [&](Project& candidate) {
        const auto& video = requireShot(project, clipId);
        const auto* target = insertionTarget(project, beforeVideoId);
        if (target == &video) {
            return video.id;
        }

        const auto originalStart = startOf(video);
        const auto removedEnd = clipEndTime(video);
        const auto duration = subtractPreciseTime(removedEnd, originalStart);
        const auto close = subtractPreciseTime({}, duration);
        auto boundary = removedEnd;
        if (target) {
            boundary = startOf(*target);
        } else {
            for (const Clip& clip : project.clips) {
                if (clip.track == TrackKind::Video) {
                    boundary = std::max(boundary, clipEndTime(clip));
                }
            }
        }
        const bool earlier = boundary < originalStart;
        const auto destination = earlier ? boundary : addSignedPreciseTime(boundary, close);
        const auto move = subtractPreciseTime(destination, originalStart);
        // Po złożeniu domknięcia i rozsunięcia przesuwają się tylko ujęcia
        // pomiędzy obiema pozycjami. Ich kotwice dostają jedno przesunięcie.
        for (Clip& clip : candidate.clips) {
            if (belongsTo(clip, video)) {
                shiftClip(clip, move);
            } else if (isShotMember(clip)) {
                const auto start = startOf(clip);
                if (earlier && !(start < boundary) && start < originalStart) {
                    shiftClip(clip, duration);
                } else if (!earlier && !(start < removedEnd) && start < boundary) {
                    shiftClip(clip, close);
                }
            }
        }
        return video.id;
    });
}

MoveResult insertSource(const Project& project, std::string_view sourceId, std::string_view beforeVideoId)
{
    return editProject(project, "Nie udało się wstawić nagrania.", [&](Project& candidate) {
        const auto* target = insertionTarget(project, beforeVideoId);

        // Przygotuj parę przez zwykłe dodawanie. Niezależny Original sprawdzamy
        // z docelowym położeniem pary, bo tymczasowy koniec obrazu może być zajęty.
        Project staging = project;
        std::erase_if(staging.clips, [](const Clip& clip) {
            return clip.track == TrackKind::Original && !clip.linkId;
        });
        const auto firstNew = staging.clips.size();
        auto appended = appendSource(staging, sourceId);
        if (!appended) {
            throw std::invalid_argument(appended.error);
        }
        auto& prepared = *appended.project;
        const auto& video = prepared.clips[firstNew];
        if (target) {
            const auto duration = subtractPreciseTime(clipEndTime(video), startOf(video));
            const auto destination = startOf(*target);
            for (Clip& clip : candidate.clips) {
                if (isShotMember(clip) && !(startOf(clip) < destination)) {
                    shiftClip(clip, duration);
                }
            }
            const auto delta = subtractPreciseTime(destination, startOf(video));
            for (std::size_t i = firstNew; i < prepared.clips.size(); ++i) {
                shiftClip(prepared.clips[i], delta);
            }
        }
        candidate.profile = prepared.profile;
        for (std::size_t i = firstNew; i < prepared.clips.size(); ++i) {
            candidate.clips.push_back(std::move(prepared.clips[i]));
        }
        return std::move(appended.videoClipId);
    });
}

} // namespace montaz::core
