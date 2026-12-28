#include "core/AudioEdits.h"

#include "core/ClipEdit.h"
#include "core/Validate.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

bool audioTrack(TrackKind track)
{
    return track == TrackKind::Music || track == TrackKind::Voice;
}

std::pair<TimeUs, TimeUs> audioBounds(const Source& source, const Stream& stream)
{
    const auto start = std::max(TimeUs{0}, stream.startUs.value_or(0));
    auto end = source.durationUs;
    if (stream.decodedAudioEndUs) {
        end = std::min(end, *stream.decodedAudioEndUs);
    } else if (stream.durationTicks && *stream.durationTicks > 0 && stream.timeBaseNum > 0
               && stream.timeBaseDen > 0) {
        const auto streamEnd = addTimestampSpan({stream.startUs.value_or(0), {}},
                                               0, *stream.durationTicks, stream.timeBaseNum, stream.timeBaseDen);
        end = std::min(end, streamEnd.wholeUs);
    } else if (stream.durationUs && *stream.durationUs > 0) {
        const auto streamEnd = addSignedPreciseTime({stream.startUs.value_or(0), {}},
                                                   {*stream.durationUs, {}});
        end = std::min(end, streamEnd.wholeUs);
    }
    return {start, end};
}

void shortenOriginal(Clip& clip, TrimEdge edge, TimeUs filmTimeUs,
                     const std::optional<ClipTrimTiming>& reverseTiming)
{
    const auto start = detail::startOf(clip);
    const auto end = clipEndTime(clip);
    const auto oldEdge = edge == TrimEdge::Start ? start : end;
    if (filmTimeUs == oldEdge.wholeUs) {
        return;
    }
    // Starszy zapis przechowuje ułamek zewnętrznego końca osobno.
    // Wewnętrzny koniec takiego zakresu należy do fazy jego początku.
    const PreciseTimeUs target{filmTimeUs, (clip.trimTiming || reverseTiming) ? oldEdge.fraction : start.fraction};
    if (!(start < target && target < end)) {
        throw std::invalid_argument("Ustaw brzeg wewnątrz klipu dźwięku filmu.");
    }

    const Rate rate(clip.rateNum, clip.rateDen);
    const auto offset = scalePreciseTime(subtractPreciseTime(target, start), rate);
    if (reverseTiming) {
        clip.trimTiming = reverseTiming;
        auto& timing = *clip.trimTiming;
        const auto boundary = subtractPreciseTime(timing.sourceOut, offset);
        if (edge == TrimEdge::Start) {
            timing.sourceOut = boundary;
            clip.outUs = boundary.wholeUs;
        } else {
            timing.sourceIn = boundary;
            clip.inUs = boundary.wholeUs;
        }
    } else if (auto& timing = clip.trimTiming) {
        const auto boundary = addPreciseTime(timing->sourceIn, offset);
        if (edge == TrimEdge::Start) {
            timing->sourceIn = boundary;
            clip.inUs = boundary.wholeUs;
        } else {
            timing->sourceOut = boundary;
            clip.outUs = boundary.wholeUs;
        }
    } else {
        if (offset.fraction.numerator() || offset.wholeUs >= clip.outUs - clip.inUs) {
            throw std::invalid_argument("Wybierz pozycję zgodną z granicą źródła przy tym tempie.");
        }
        auto anchor = clip.sourceAnchor.value_or(ClipSourceAnchor{clip.inUs, 0});
        if (!clip.frameRange && !anchor.audioEndUs) {
            anchor.audioEndUs = clip.outUs;
        }
        if (edge == TrimEdge::Start) {
            clip.inUs += offset.wholeUs;
            anchor.elapsedUs = addPreciseTime({anchor.elapsedUs, {}},
                                              subtractPreciseTime(target, start)).wholeUs;
        } else {
            clip.outUs = clip.inUs + offset.wholeUs;
        }
        clip.sourceAnchor = anchor;
    }
    if (edge == TrimEdge::Start) {
        clip.startUs = target.wholeUs;
        clip.startFraction = target.fraction;
    }
    if (clipEndTime(clip) != (edge == TrimEdge::End ? target : end)) {
        throw std::invalid_argument("Przy tym tempie wybierz inną pozycję brzegu.");
    }
    if (reverseTiming) {
        preserveReversedAudioPhase(clip, *reverseTiming, start, end);
    }
}

template<typename Edit>
AudioEditResult editAudio(const Project& project, std::string operation, Edit edit)
{
    if (const auto validation = validateProject(project); !validation) {
        return {{}, {}, operation + validation.error};
    }
    try {
        Project next = project;
        const auto& clip = edit(next);
        if (detail::hasClipCollision(next, clip.track)) {
            return {{}, {}, operation + "Klipy w tej ścieżce nachodzą na siebie. Wybierz inne miejsce."};
        }
        if (const auto validation = validateProject(next); !validation) {
            return {{}, {}, operation + validation.error};
        }
        auto id = clip.id;
        return {std::move(next), std::move(id), {}};
    } catch (const std::invalid_argument& error) {
        return {{}, {}, operation + error.what()};
    } catch (const std::overflow_error&) {
        return {{}, {}, operation + "Wynik wykracza poza zakres czasu. Wybierz inną pozycję."};
    } catch (const std::runtime_error& error) {
        return {{}, {}, operation + error.what()};
    }
}

Clip& requireAudioClip(Project& project, std::string_view clipId)
{
    const auto clip = std::ranges::find_if(project.clips, [clipId](const Clip& entry) {
        return detail::sameId(entry.id, clipId) && streamKindForTrack(entry.track) == StreamKind::Audio;
    });
    if (clip == project.clips.end()) {
        throw std::invalid_argument("Zaznacz klip dźwięku.");
    }
    return *clip;
}

} // namespace

TimeUs audioFadeLimitUs(const Clip& clip, PreciseTimeUs end)
{
    const bool borrow = PreciseTimeUs{0, end.fraction} < PreciseTimeUs{0, clip.startFraction};
    return end.wholeUs - clip.startUs - borrow;
}

void fitAudioFades(Clip& clip, TrimEdge editedEdge)
{
    if (streamKindForTrack(clip.track) != StreamKind::Audio
        || (clip.audio.fadeInUs == 0 && clip.audio.fadeOutUs == 0)) {
        return;
    }
    const auto limit = audioFadeLimitUs(clip, clipEndTime(clip));
    auto& edited = editedEdge == TrimEdge::Start ? clip.audio.fadeInUs : clip.audio.fadeOutUs;
    auto& opposite = editedEdge == TrimEdge::Start ? clip.audio.fadeOutUs : clip.audio.fadeInUs;
    opposite = std::min(opposite, limit);
    edited = std::min(edited, limit - opposite);
}

AudioEditResult setClipAudioParameters(const Project& project, std::string_view clipId,
                                        AudioParameters parameters)
{
    return editAudio(project, "Nie można ustawić głośności klipu. ", [&](Project& next) -> const Clip& {
        auto& clip = requireAudioClip(next, clipId);
        clip.audio.gainDb = parameters.gainDb;
        clip.audio.fadeInUs = parameters.fadeInUs;
        clip.audio.fadeOutUs = parameters.fadeOutUs;
        return clip;
    });
}

AudioEditResult setNoiseReduction(const Project& project, std::string_view clipId, double strength)
{
    return editAudio(project, "Nie można ustawić redukcji szumów. ", [&](Project& next) -> const Clip& {
        auto& clip = requireAudioClip(next, clipId);
        clip.audio.noiseReduction = strength;
        return clip;
    });
}

AudioEditResult setMusicDucking(const Project& project, std::string_view clipId,
                                double amountDb, int attackMs, int releaseMs)
{
    return editAudio(project, "Nie można ustawić ściszania muzyki. ", [&](Project& next) -> const Clip& {
        auto& clip = requireAudioClip(next, clipId);
        if (clip.track != TrackKind::Music) {
            throw std::invalid_argument("Zaznacz klip na ścieżce Muzyka.");
        }
        clip.audio.duckingDb = amountDb;
        clip.audio.duckingAttackMs = attackMs;
        clip.audio.duckingReleaseMs = releaseMs;
        return clip;
    });
}

AudioEditResult setTrackMuted(const Project& project, TrackKind track, bool muted)
{
    if (streamKindForTrack(track) != StreamKind::Audio) {
        return {{}, {}, "Nie można zmienić wyciszenia. Wybierz ścieżkę dźwięku."};
    }
    auto next = project;
    const auto found = std::ranges::find(next.tracks, track, &Track::kind);
    if (found == next.tracks.end()) {
        return {{}, {}, "Nie można znaleźć ścieżki dźwięku."};
    }
    found->muted = muted;
    if (const auto validation = validateProject(next); !validation) {
        return {{}, {}, "Nie można zmienić wyciszenia. " + validation.error};
    }
    return {std::move(next), {}, {}};
}

const Clip* independentAudioClip(const Project& project, std::string_view clipId)
{
    const auto clip = std::ranges::find_if(project.clips, [clipId](const Clip& entry) {
        return (entry.track == TrackKind::Original || audioTrack(entry.track))
            && !entry.linkId && detail::sameId(entry.id, clipId);
    });
    return clip == project.clips.end() ? nullptr : &*clip;
}

AudioEditResult addAudioClip(const Project& project, std::string_view sourceId,
                             TrackKind track, TimeUs startUs)
{
    return editAudio(project, "Nie można dodać dźwięku. ", [&](Project& next) -> const Clip& {
        if (!audioTrack(track) || startUs < 0) {
            throw std::invalid_argument("Wskaż pozycję na ścieżce Muzyka lub Lektor.");
        }
        const auto source = std::ranges::find_if(project.sources, [sourceId](const Source& entry) {
            return detail::sameId(entry.id, sourceId);
        });
        if (source == project.sources.end() || source->availability == SourceAvailability::Missing
            || source->availability == SourceAvailability::Unreadable) {
            throw std::invalid_argument("Przywróć lub wskaż plik źródła w bibliotece.");
        }
        const auto index = defaultStreamIndex(*source, track);
        if (!index) {
            throw std::invalid_argument("Wybierz nagranie zawierające dźwięk.");
        }
        const auto stream = std::ranges::find(source->streams, *index, &Stream::index);
        const auto [in, out] = audioBounds(*source, *stream);
        if (out <= in) {
            throw std::invalid_argument("Nie można ustalić zakresu strumienia dźwięku.");
        }
        return next.clips.emplace_back(Clip{.sourceId = source->id, .streamIndex = *index,
            .track = track, .startUs = startUs, .inUs = in, .outUs = out});
    });
}

AudioEditResult trimAudioClip(const Project& project, std::string_view clipId,
                              TrimEdge edge, TimeUs filmTimeUs)
{
    return editAudio(project, "Nie można przyciąć dźwięku. ", [&](Project& next) -> const Clip& {
        const auto* original = independentAudioClip(project, clipId);
        if (!original || filmTimeUs < 0 || (edge != TrimEdge::Start && edge != TrimEdge::End)) {
            throw std::invalid_argument("Wybierz brzeg samodzielnego klipu dźwięku.");
        }
        auto& clip = next.clips[original - project.clips.data()];
        if (clip.track == TrackKind::Original) {
            std::optional<ClipTrimTiming> reverseTiming;
            if (clip.reversed) {
                const auto source = std::ranges::find_if(project.sources, [&clip](const Source& item) {
                    return detail::sameId(item.id, clip.sourceId);
                });
                const auto stream = std::ranges::find(source->streams,
                    clip.frameRange ? clip.frameRange->streamIndex : clip.streamIndex, &Stream::index);
                reverseTiming = trimTimingForRate(clip, *source, *stream);
            }
            shortenOriginal(clip, edge, filmTimeUs, reverseTiming);
            fitAudioFades(clip, edge);
            return clip;
        }
        const auto start = detail::startOf(clip);
        const auto end = clipEndTime(clip);
        const auto oldEdge = edge == TrimEdge::Start ? start : end;
        if (filmTimeUs == oldEdge.wholeUs) {
            return clip;
        }
        const PreciseTimeUs target{filmTimeUs, oldEdge.fraction};
        const auto newStart = edge == TrimEdge::Start ? target : start;
        const auto newEnd = edge == TrimEdge::End ? target : end;
        if (!(newStart < newEnd)) {
            throw std::invalid_argument("Pozostaw dodatnią długość klipu.");
        }
        const Rate rate(clip.rateNum, clip.rateDen);
        const auto source = std::ranges::find_if(project.sources, [&clip](const Source& entry) {
            return detail::sameId(entry.id, clip.sourceId);
        });
        const auto stream = std::ranges::find(source->streams, clip.streamIndex, &Stream::index);
        const auto [first, last] = audioBounds(*source, *stream);
        if (auto& timing = clip.trimTiming) {
            const auto displacement = scalePreciseTime(subtractPreciseTime(target, oldEdge), rate);
            auto& boundary = edge == TrimEdge::Start ? timing->sourceIn : timing->sourceOut;
            boundary = addSignedPreciseTime(boundary, displacement);
            if (timing->sourceIn < std::min(PreciseTimeUs{first, {}}, original->trimTiming->sourceIn)
                || std::max(PreciseTimeUs{last, {}}, original->trimTiming->sourceOut) < timing->sourceOut
                || !(timing->sourceIn < timing->sourceOut)) {
                throw std::invalid_argument("Wskaż pozycję w dostępnym zakresie źródła.");
            }
            clip.inUs = timing->sourceIn.wholeUs;
            clip.outUs = timing->sourceOut.wholeUs;
            clip.startUs = newStart.wholeUs;
            clip.startFraction = newStart.fraction;
            if (clip.rateNum != clip.rateDen && timing->sourceIn < timing->audioSourceOrigin) {
                timing->audioSourceOrigin = timing->sourceIn;
                timing->audioTimelineOrigin = newStart;
            }
            timing->audioSourceEnd = std::max(timing->audioSourceEnd, timing->sourceOut);
            fitAudioFades(clip, edge);
            return clip;
        }
        const auto delta = scalePreciseTime({std::max(filmTimeUs, oldEdge.wholeUs)
            - std::min(filmTimeUs, oldEdge.wholeUs), {}}, rate);
        if (delta.fraction.numerator() != 0) {
            throw std::invalid_argument("Przy tym tempie wybierz inną pozycję brzegu.");
        }
        auto& bound = edge == TrimEdge::Start ? clip.inUs : clip.outUs;
        bound = addSignedPreciseTime({bound, {}},
            {filmTimeUs < oldEdge.wholeUs ? -delta.wholeUs : delta.wholeUs, {}}).wholeUs;
        // Pozwól skrócić starszy zakres, który może wykraczać poza nowe metadane.
        if (clip.inUs < std::min(first, original->inUs) || clip.outUs > std::max(last, original->outUs)
            || clip.inUs >= clip.outUs) {
            throw std::invalid_argument("Wskaż pozycję w dostępnym zakresie źródła.");
        }
        if (edge == TrimEdge::Start) {
            clip.startUs = newStart.wholeUs;
        }
        // Wewnętrzne przycięcie zachowuje fazę po wcześniejszym podziale.
        if (clip.inUs >= original->inUs && clip.outUs <= original->outUs) {
            auto anchor = original->sourceAnchor.value_or(ClipSourceAnchor{original->inUs, 0,
                                                                           original->outUs});
            if (edge == TrimEdge::Start) {
                anchor.elapsedUs = addPreciseTime({anchor.elapsedUs, {}},
                    subtractPreciseTime(target, start)).wholeUs;
            }
            clip.sourceAnchor = anchor;
        } else {
            clip.sourceAnchor.reset();
        }
        if (clipEndTime(clip) != newEnd) {
            throw std::invalid_argument("Przy tym tempie wybierz inną pozycję brzegu.");
        }
        fitAudioFades(clip, edge);
        return clip;
    });
}

} // namespace montaz::core
