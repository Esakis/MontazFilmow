#include "core/Link.h"

#include "core/ClipEdit.h"
#include "core/Validate.h"

#include <exception>
#include <utility>

namespace montaz::core {
namespace {

auto findClip(const Project& project, std::string_view id)
{
    return std::ranges::find_if(project.clips, [id](const Clip& clip) {
        return detail::sameId(clip.id, id);
    });
}

constexpr auto linkPrefix = "Nie można połączyć klipów. ";
constexpr auto unlinkPrefix = "Nie można rozłączyć dźwięku. ";

} // namespace

LinkResult unlinkClips(const Project& project, std::string_view clipId)
{
    if (const auto valid = validateProject(project); !valid) {
        return {{}, unlinkPrefix + valid.error};
    }
    const auto selected = findClip(project, clipId);
    if (selected == project.clips.end() || !selected->linkId) {
        return {{}, std::string(unlinkPrefix) + "Wybierz połączony obraz lub dźwięk filmu."};
    }
    Project next = project;
    for (auto& clip : next.clips) {
        if (clip.linkId && detail::sameId(*clip.linkId, *selected->linkId)) {
            clip.linkId.reset();
        }
    }
    if (const auto valid = validateProject(next); !valid) {
        return {{}, unlinkPrefix + valid.error};
    }
    return {std::move(next), {}};
}

std::string linkClipsError(const Clip& first, const Clip& second)
{
    if (!((first.track == TrackKind::Video && second.track == TrackKind::Original)
          || (first.track == TrackKind::Original && second.track == TrackKind::Video))) {
        return "Para wymaga jednego klipu obrazu i jednego klipu ze ścieżki Dźwięk filmu.";
    }
    if (first.linkId || second.linkId) {
        return "Co najmniej jeden klip jest już połączony. Rozłącz go przed zmianą pary.";
    }
    if (first.freezeFrame || second.freezeFrame) {
        return "Zamrożenie klatki jest samodzielnym klipem obrazu.";
    }
    return std::string(detail::linkTimingError(first, second));
}

std::string linkClipsError(const Project& project, std::string_view firstClipId,
                           std::string_view secondClipId)
{
    const auto first = findClip(project, firstClipId);
    const auto second = findClip(project, secondClipId);
    if (first == project.clips.end() || second == project.clips.end()) {
        return "Wybierz klip obrazu i klip ze ścieżki Dźwięk filmu.";
    }
    return linkClipsError(*first, *second);
}

LinkResult linkClips(const Project& project, std::string_view firstClipId, std::string_view secondClipId)
{
    if (const auto reason = linkClipsError(project, firstClipId, secondClipId); !reason.empty()) {
        return {{}, linkPrefix + reason};
    }
    if (const auto valid = validateProject(project); !valid) {
        return {{}, linkPrefix + valid.error};
    }
    try {
        Project next = project;
        const auto id = newId();
        next.clips[findClip(project, firstClipId) - project.clips.begin()].linkId = id;
        next.clips[findClip(project, secondClipId) - project.clips.begin()].linkId = id;
        if (const auto valid = validateProject(next); !valid) {
            return {{}, linkPrefix + valid.error};
        }
        return {std::move(next), {}};
    } catch (const std::exception& error) {
        return {{}, std::string(linkPrefix) + error.what()};
    }
}

} // namespace montaz::core
