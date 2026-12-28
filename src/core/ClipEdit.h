#pragma once

#include "core/Project.h"

#include <algorithm>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace montaz::core::detail {

inline char foldIdDigit(char digit)
{
    return digit >= 'A' && digit <= 'F' ? static_cast<char>(digit + ('a' - 'A')) : digit;
}

inline bool sameId(std::string_view left, std::string_view right)
{
    return std::ranges::equal(left, right, {}, foldIdDigit, foldIdDigit);
}

inline PreciseTimeUs startOf(const Clip& clip)
{
    return {clip.startUs, clip.startFraction};
}

inline std::optional<std::size_t> videoLayerOf(const Project& project, std::string_view id)
{
    for (std::size_t i = 0; i < project.videoLayers.size(); ++i) {
        if (std::ranges::any_of(project.videoLayers[i], [id](const Clip& clip) { return sameId(clip.id, id); })) {
            return i;
        }
    }
    return std::nullopt;
}

inline std::string_view linkTimingError(const Clip& first, const Clip& second)
{
    if (!sameId(first.sourceId, second.sourceId)) {
        return "Klipy pochodzą z różnych źródeł. Wybierz obraz i dźwięk z tego samego nagrania.";
    }
    if (startOf(first) != startOf(second)) {
        return "Początki klipów różnią się na osi. Wyrównaj ich dokładne położenie.";
    }
    if (first.rateNum != second.rateNum || first.rateDen != second.rateDen) {
        return "Klipy mają różne tempo.";
    }
    if (first.reversed != second.reversed) {
        return "Klipy mają różne kierunki odtwarzania.";
    }
    if (first.inUs != second.inUs || first.outUs != second.outUs
        || first.frameRange != second.frameRange || first.metadataSourceEnd != second.metadataSourceEnd
        || first.trimTiming.has_value() != second.trimTiming.has_value()
        || (first.trimTiming && (first.trimTiming->sourceIn != second.trimTiming->sourceIn
            || first.trimTiming->sourceOut != second.trimTiming->sourceOut))) {
        return "Klipy mają różne granice źródła. Wybierz klipy z tym samym zakresem.";
    }
    if (first.sourceAnchor != second.sourceAnchor || first.trimTiming != second.trimTiming) {
        return "Klipy mają różne kotwice czasu źródła lub fazę próbek. Wybierz zgodną parę.";
    }
    return {};
}

inline bool isShotMember(const Clip& clip)
{
    return clip.track == TrackKind::Video || (clip.track == TrackKind::Original && clip.linkId);
}

inline bool belongsTo(const Clip& clip, const Clip& selected)
{
    return clip.id == selected.id
        || (clip.linkId && selected.linkId && sameId(*clip.linkId, *selected.linkId));
}

inline std::unordered_set<Id> selectionMembers(const Project& project, const std::vector<Id>& ids)
{
    if (ids.empty()) {
        throw std::invalid_argument("Wybierz klip na osi czasu.");
    }
    std::unordered_set<Id> pending(ids.begin(), ids.end());
    std::unordered_set<Id> members;
    std::unordered_set<Id> links;
    const auto normalizedLink = [](Id link) {
        std::ranges::transform(link, link.begin(), foldIdDigit);
        return link;
    };
    for (const auto& clip : project.clips) {
        if (pending.erase(clip.id) == 0) {
            continue;
        }
        members.insert(clip.id);
        if (clip.linkId) {
            links.insert(normalizedLink(*clip.linkId));
        }
    }
    if (!pending.empty()) {
        throw std::invalid_argument("Zaznaczony klip nie istnieje.");
    }
    if (!links.empty()) {
        for (const auto& clip : project.clips) {
            if (clip.linkId && links.contains(normalizedLink(*clip.linkId))) {
                members.insert(clip.id);
            }
        }
    }
    return members;
}

inline void shiftClip(Clip& clip, PreciseTimeUs delta)
{
    const auto start = addSignedPreciseTime(startOf(clip), delta);
    if (clip.trimTiming) {
        // Tylko ta kotwica należy do osi projektu. Może wypaść przed zerem.
        auto& origin = clip.trimTiming->audioTimelineOrigin;
        origin = addSignedPreciseTime(origin, delta);
    }
    clip.startUs = start.wholeUs;
    clip.startFraction = start.fraction;
}

inline bool hasClipCollision(const Project& project, TrackKind track)
{
    std::vector<const Clip*> clips;
    for (const Clip& clip : project.clips) {
        if (clip.track == track) {
            clips.push_back(&clip);
        }
    }
    std::ranges::sort(clips, [](const Clip* left, const Clip* right) {
        return startOf(*left) < startOf(*right);
    });
    for (std::size_t i = 1; i < clips.size(); ++i) {
        if (startOf(*clips[i]) < clipEndTime(*clips[i - 1])) {
            return true;
        }
    }
    return false;
}

} // namespace montaz::core::detail
