#include "core/Project.h"

#include <unordered_map>
#include <unordered_set>

#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace montaz::core {

bool BackgroundRemoval::isValid() const noexcept
{
    const auto hexDigit = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
    };
    return mode >= BackgroundMode::Off && mode <= BackgroundMode::Color
        && threshold >= 0.0 && threshold <= 1.0 && softness >= 0.0 && softness <= 1.0
        && color.size() == 7 && color.front() == '#' && std::all_of(color.begin() + 1, color.end(), hexDigit);
}

Id newId()
{
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        throw std::runtime_error("Nie udało się utworzyć identyfikatora UUID.");
    }

    wchar_t buffer[39]{}; // Nawiasy klamrowe, 36 znaków UUID i znak końca.
    if (StringFromGUID2(guid, buffer, 39) != 39) {
        throw std::runtime_error("Nie udało się zapisać identyfikatora UUID.");
    }

    Id id;
    id.reserve(36);
    for (int i = 1; i <= 36; ++i) {
        const wchar_t digit = buffer[i];
        id.push_back(static_cast<char>(digit >= L'A' && digit <= L'F'
                                           ? digit - L'A' + L'a'
                                           : digit));
    }
    return id;
}

std::vector<Track> defaultTracks()
{
    return {
        Track{TrackKind::Video},
        Track{TrackKind::Original},
        Track{TrackKind::Music},
        Track{TrackKind::Voice},
        Track{TrackKind::Captions},
    };
}

std::optional<StreamKind> streamKindForTrack(TrackKind track) noexcept
{
    switch (track) {
    case TrackKind::Video:
        return StreamKind::Video;
    case TrackKind::Original:
    case TrackKind::Music:
    case TrackKind::Voice:
        return StreamKind::Audio;
    case TrackKind::Captions:
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<int> defaultStreamIndex(const Source& source, TrackKind track) noexcept
{
    const auto kind = streamKindForTrack(track);
    if (!kind) {
        return std::nullopt;
    }

    std::optional<int> first;
    for (const Stream& stream : source.streams) {
        if (stream.kind != *kind || stream.index < 0) {
            continue;
        }
        if (stream.isDefault) {
            return stream.index;
        }
        if (!first) {
            first = stream.index;
        }
    }
    return first;
}

TimeUs clipEndUs(const Clip& clip)
{
    return clipEndTime(clip).wholeUs;
}

TimeUs clipRateEndUs(const Clip& clip)
{
    if (!clip.trimTiming && clip.frameRange && clip.outUs == clip.frameRange->end.timeUs) {
        const auto start = clip.frameRange->in.timeUs;
        const auto duration = clip.frameRange->durationUs();
        if (start > std::numeric_limits<TimeUs>::max() - duration) {
            throw std::overflow_error("Koniec zakresu źródła przekracza zakres int64.");
        }
        return start + duration;
    }
    return clip.outUs;
}

PreciseTimeUs clipEndTime(const Clip& clip)
{
    if (clip.startUs < 0) {
        throw std::invalid_argument("Początek klipu na osi musi być nieujemny.");
    }
    if (clip.freezeFrame) {
        const auto duration = clip.freezeFrame->duration;
        if (!(PreciseTimeUs{} < duration)) {
            throw std::invalid_argument("Zamrożenie musi mieć dodatnią długość.");
        }
        return addPreciseTime({clip.startUs, clip.startFraction}, duration);
    }
    if (clip.frameRange && !clip.trimTiming && (clip.inUs < 0 || clip.outUs <= clip.inUs)) {
        throw std::invalid_argument("Zakres źródła musi być nieujemny i niepusty.");
    }
    const Rate rate(clip.rateNum, clip.rateDen);
    if (clip.trimTiming) {
        const auto& timing = *clip.trimTiming;
        const auto duration = scalePreciseTime(subtractPreciseTime(timing.sourceOut, timing.sourceIn),
                                               Rate(clip.rateDen, clip.rateNum));
        if (duration.wholeUs < 0 || duration == PreciseTimeUs{}) {
            throw std::invalid_argument("Zakres źródła musi być niepusty.");
        }
        return addPreciseTime({clip.startUs, clip.startFraction}, duration);
    }
    if (clip.frameRange && rate.numerator() == rate.denominator()
        && clip.outUs == clip.frameRange->end.timeUs) {
        const auto& range = *clip.frameRange;
        if (!range.in.presentationPts || range.in.timeUs < 0 || clip.inUs < range.in.timeUs) {
            throw std::invalid_argument("Nieprawidłowy początek zakresu obrazu.");
        }
        const auto span = addTimestampSpan({0, clip.startFraction},
            *range.in.presentationPts, range.end.pts, range.timeBaseNum, range.timeBaseDen);
        const TimeUs duration = span.wholeUs - (clip.inUs - range.in.timeUs);
        if (duration <= 0) {
            throw std::invalid_argument("Zakres źródła musi być niepusty.");
        }
        if (clip.startUs > std::numeric_limits<TimeUs>::max() - duration) {
            throw std::overflow_error("Koniec klipu na osi przekracza zakres int64.");
        }
        return {clip.startUs + duration, span.fraction};
    }

    if (clip.metadataSourceEnd && rate.numerator() == rate.denominator()
        && clip.outUs == clip.metadataSourceEnd->wholeUs) {
        if (clip.inUs < 0 || clip.outUs <= clip.inUs) {
            throw std::invalid_argument("Zakres źródła musi być nieujemny i niepusty.");
        }
        return addPreciseTime({clip.startUs, clip.startFraction},
                              {clip.outUs - clip.inUs, clip.metadataSourceEnd->fraction});
    }

    const TimeUs duration = clipDurationUs(clip.inUs, clipRateEndUs(clip), rate);
    if (clip.startUs > std::numeric_limits<TimeUs>::max() - duration) {
        throw std::overflow_error("Koniec klipu na osi przekracza zakres int64.");
    }
    return {clip.startUs + duration, clip.startFraction};
}

TimeUs projectEndUs(const Project& project)
{
    return projectEndTime(project).wholeUs;
}

PreciseTimeUs projectEndTime(const Project& project)
{
    auto end = mainTimelineEndTime(project);
    for (const auto& layer : project.videoLayers) {
        for (const auto& clip : layer) {
            end = std::max(end, clipEndTime(clip));
        }
    }
    return end;
}

PreciseTimeUs mainTimelineEndTime(const Project& project)
{
    PreciseTimeUs end;
    for (const Clip& clip : project.clips) {
        end = std::max(end, clipEndTime(clip));
    }
    for (const Cue& cue : project.cues) {
        // Widoczna część przypiętego napisu mieści się w jego klipie.
        if (cue.anchor) {
            continue;
        }
        const PreciseTimeUs start{cue.startUs, cue.startFraction};
        const PreciseTimeUs cueEnd{cue.endUs, cue.endFraction};
        if (cue.startUs < 0 || !(start < cueEnd)) {
            throw std::invalid_argument("Zakres napisu musi być nieujemny i niepusty.");
        }
        end = std::max(end, cueEnd);
    }
    return end;
}

TimeUs videoTransitionLimit(const Clip& from, const Clip& to)
{
    const auto cut = clipEndTime(from);
    if (cut != PreciseTimeUs{to.startUs, to.startFraction}) {
        return 0;
    }
    const auto wholeDuration = [](PreciseTimeUs start, PreciseTimeUs end) {
        const bool borrow = PreciseTimeUs{0, end.fraction} < PreciseTimeUs{0, start.fraction};
        return end.wholeUs - start.wholeUs - borrow;
    };
    return std::min({maxVideoTransitionUs,
        wholeDuration({from.startUs, from.startFraction}, cut),
        wholeDuration(cut, clipEndTime(to))});
}

void pruneVideoTransitions(Project& project)
{
    if (project.videoTransitions.empty()) {
        return;
    }
    std::unordered_map<Id, const Clip*> video;
    for (const auto& clip : project.clips) {
        if (clip.track == TrackKind::Video) {
            video.emplace(clip.id, &clip);
        }
    }
    std::unordered_set<Id> used;
    std::erase_if(project.videoTransitions, [&](const VideoTransition& transition) {
        const auto from = video.find(transition.fromId);
        const auto to = video.find(transition.toId);
        if (from == video.end() || to == video.end() || transition.kind < 1 || transition.kind > 4
            || transition.durationUs < minVideoTransitionUs) {
            return true;
        }
        try {
            return transition.durationUs > videoTransitionLimit(*from->second, *to->second)
                || !used.insert(transition.fromId).second;
        } catch (const std::exception&) {
            return true;
        }
    });
}

} // namespace montaz::core
