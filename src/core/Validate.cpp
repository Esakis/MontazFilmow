#include "core/Validate.h"
#include "core/TransformAnimation.h"
#include "core/Stabilization.h"
#include "core/CueAnchor.h"
#include "core/AudioEdits.h"
#include "core/ClipEdit.h"
#include "core/Time.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace montaz::core {

namespace detail {
std::pair<PreciseTimeUs, PreciseTimeUs> trimFrameBounds(
    const Source& source, const Stream& stream, const FrameRange& range);
}

namespace {

Id canonicalId(std::string_view value)
{
    if (value.size() != 36) {
        return {};
    }

    Id key(value);
    bool nonzero = false;
    for (std::size_t i = 0; i < key.size(); ++i) {
        char& digit = key[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (digit != '-') {
                return {};
            }
            continue;
        }
        if (digit >= 'A' && digit <= 'F') {
            digit = static_cast<char>(digit - 'A' + 'a');
        }
        if (!(digit >= '0' && digit <= '9') && !(digit >= 'a' && digit <= 'f')) {
            return {};
        }
        nonzero = nonzero || digit != '0';
    }
    if (!nonzero) {
        return {};
    }
    return key;
}

ValidationResult registerId(std::unordered_set<Id>& ids, const Id& id, std::string_view entity)
{
    Id key = canonicalId(id);
    if (key.empty()) {
        return {std::string(entity) + " ma nieprawidłowy identyfikator UUID."};
    }
    if (!ids.insert(std::move(key)).second) {
        return {"Powtórzony identyfikator UUID " + id + "."};
    }
    return {};
}

ValidationResult validateProfile(const Profile& profile)
{
    if (profile.width <= 0 || profile.height <= 0) {
        return {"Szerokość i wysokość profilu muszą być dodatnie."};
    }
    constexpr int bytesPerPixel = 4;
    if (profile.width > std::numeric_limits<int>::max() / bytesPerPixel) {
        return {"Wiersz obrazu BGRA dla tej szerokości profilu przekracza zakres int."};
    }
    if (profile.fit != Fit::Contain && profile.fit != Fit::Cover) {
        return {"Nieznany tryb dopasowania obrazu w profilu."};
    }
    if (profile.colorSpace != ColorSpace::SdrRec709) {
        return {"Profil projektu musi używać przestrzeni barw SDR Rec.709."};
    }
    if (profile.fpsNum <= 0 || profile.fpsDen <= 0) {
        return {"Licznik i mianownik klatkażu profilu muszą być dodatnie."};
    }
    try {
        if (frameStartUs(1, Rate(profile.fpsNum, profile.fpsDen)) == 0) {
            return {"Klatkaż profilu jest za wysoki dla osi w mikrosekundach."};
        }
    } catch (const std::overflow_error&) {
        return {"Klatkaż profilu jest za niski dla osi w mikrosekundach."};
    }
    return {};
}

struct SourceEntry {
    const Source* source;
    std::unordered_map<int, StreamKind> streams;
};

struct ClipRange {
    std::size_t lane;
    const Clip* clip;
    PreciseTimeUs end;
};

struct LinkPair {
    const Clip* first;
    bool complete = false;
};

bool hasAudioLead(const Project& project, const Clip& clip, const Source& source,
                  const Stream& video, PreciseTimeUs frameIn)
{
    // Rzeczywista luka w obrazie jest możliwa tylko przed klatką nr 0.
    // Odczyt dodatkowo potwierdza indeks i PTS pierwszej klatki w pliku.
    if (clip.frameRange->in.presentationIndex != 0 || !video.startUs || *video.startUs <= 0
        || frameIn != PreciseTimeUs{*video.startUs, {}}) {
        return false;
    }
    const auto leadsVideo = [&video](const Stream& audio) {
        return audio.kind == StreamKind::Audio
            && audio.startUs.value_or(0) < *video.startUs && audio.durationUs.value_or(1) > 0;
    };
    int audioStream = clip.streamIndex;
    if (clip.track == TrackKind::Video) {
        // Po rozłączeniu granica źródła obrazu nadal może zawierać tę lukę,
        // także gdy dźwięk został już przesunięty lub usunięty.
        if (!clip.linkId) {
            return std::ranges::any_of(source.streams, leadsVideo);
        }
        const auto link = canonicalId(*clip.linkId);
        const auto sound = std::ranges::find_if(project.clips, [&](const Clip& item) {
            return item.track == TrackKind::Original && item.linkId && canonicalId(*item.linkId) == link;
        });
        if (sound == project.clips.end() || canonicalId(sound->sourceId) != canonicalId(clip.sourceId)) {
            return false;
        }
        audioStream = sound->streamIndex;
    }
    const auto audio = std::ranges::find(source.streams, audioStream, &Stream::index);
    return audio != source.streams.end() && leadsVideo(*audio);
}

void validateRatePhase(const Clip& clip, const ClipTrimTiming& timing, const Profile& profile)
{
    const auto commonDenominator = [](std::uint64_t left, std::uint64_t right) {
        const auto denominator = std::lcm(left, right);
        if (denominator > std::numeric_limits<std::uint32_t>::max()) {
            throw std::overflow_error("Ułamek mikrosekundy na osi ma zbyt duży mianownik.");
        }
        return denominator;
    };
    const auto frame = preciseFrameStart(1, Rate(profile.fpsNum, profile.fpsDen));
    const auto elapsedDen = commonDenominator(frame.fraction.denominator(), clip.startFraction.denominator());
    // Wszystkie pozycje z seek i klatki projektu są wielokrotnościami tej jednostki
    // względem początku klipu. Sprawdzenie końca nie wykrywa mianowników wewnątrz zakresu.
    const auto unit = elapsedDen == 1 ? PreciseTimeUs{1, {}}
                                      : PreciseTimeUs{0, Submicrosecond(1, elapsedDen)};
    const auto scaled = scalePreciseTime(unit, Rate(clip.rateNum, clip.rateDen));
    const auto sourceBoundary = clip.reversed ? timing.sourceOut : timing.sourceIn;
    const auto sourceDen = commonDenominator(scaled.fraction.denominator(), sourceBoundary.fraction.denominator());
    static_cast<void>(commonDenominator(sourceDen, timing.frameIn.fraction.denominator()));
}

ValidationResult validate(const Project& project, bool forExport)
{
    if (project.schemaVersion != Project::currentSchemaVersion) {
        return {"Nieobsługiwana wersja dokumentu projektu."};
    }
    if (auto result = validateProfile(project.profile); !result) {
        return result;
    }

    std::unordered_set<Id> ids;
    if (auto result = registerId(ids, project.id, "Projekt"); !result) {
        return result;
    }

    std::array<bool, 5> tracks{};
    for (const Track& track : project.tracks) {
        if (auto result = registerId(ids, track.id, "Ścieżka"); !result) {
            return result;
        }
        const auto index = static_cast<std::size_t>(track.kind);
        if (index >= tracks.size()) {
            return {"Projekt zawiera nieznaną ścieżkę."};
        }
        if (tracks[index]) {
            return {"Projekt zawiera więcej niż jedną ścieżkę tego samego rodzaju."};
        }
        tracks[index] = true;
    }
    if (std::find(tracks.begin(), tracks.end(), false) != tracks.end()) {
        return {"Brak co najmniej jednej obowiązkowej ścieżki projektu."};
    }

    std::unordered_map<Id, SourceEntry> sources;
    sources.reserve(project.sources.size());
    for (const Source& source : project.sources) {
        if (auto result = registerId(ids, source.id, "Źródło"); !result) {
            return result;
        }
        if (source.durationUs < 0) {
            return {"Czas trwania źródła " + source.id + " jest ujemny."};
        }
        if (source.stillFileStamp && !source.isStill) {
            return {"Identyfikacja zdjęcia wymaga źródła nieruchomego obrazu."};
        }
        if (source.isStill && (source.streams.size() != 1
            || source.streams.front().kind != StreamKind::Video || source.streams.front().index != 0
            || source.streams.front().isAttachedPicture)) {
            return {"Źródło zdjęcia musi zawierać jeden strumień obrazu."};
        }
        SourceEntry entry{&source, {}};
        for (const Stream& stream : source.streams) {
            if (stream.index < 0 || !entry.streams.emplace(stream.index, stream.kind).second) {
                return {"Źródło " + source.id + " ma nieprawidłowy lub powtórzony indeks strumienia."};
            }
            if (stream.kind != StreamKind::Video && stream.kind != StreamKind::Audio
                && stream.kind != StreamKind::Other) {
                return {"Źródło " + source.id + " ma strumień o nieznanym rodzaju."};
            }
            if (stream.decodedAudioEndUs && (stream.kind != StreamKind::Audio
                || *stream.decodedAudioEndUs <= std::max(TimeUs{0}, stream.startUs.value_or(0))
                || *stream.decodedAudioEndUs > source.durationUs)) {
                return {"Źródło " + source.id + " ma nieprawidłowy koniec próbek dźwięku."};
            }
        }
        sources.emplace(canonicalId(source.id), std::move(entry));
    }

    std::vector<ClipRange> ranges;
    ranges.reserve(project.clips.size());
    std::unordered_map<Id, LinkPair> links;
    std::unordered_map<Id, const Clip*> videos;
    std::unordered_set<const StabilizationCurve*> checkedStabilizations;
    const Source* unavailableSource = nullptr;

    const auto validateClip = [&](const Clip& clip, std::size_t lane) -> ValidationResult {
        if (lane != 0 && (clip.track != TrackKind::Video || clip.linkId)) {
            return {"Ścieżki V2 i V3 przyjmują wyłącznie samodzielne klipy obrazu."};
        }
        if (auto result = registerId(ids, clip.id, "Klip"); !result) {
            return result;
        }
        if (lane == 0 && clip.track == TrackKind::Video) {
            videos.emplace(canonicalId(clip.id), &clip);
        }
        const auto error = [&clip](std::string_view reason) -> ValidationResult {
            return {"Klip " + clip.id + " — " + std::string(reason)};
        };
        if (!clip.videoTransform.isValid()
            || (clip.track != TrackKind::Video && (clip.videoTransform != VideoTransform{}
                                                  || !clip.transformKeyframes.empty()))) {
            return error("nieprawidłowa transformacja klipu obrazu.");
        }
        if (clip.fitOverride && (clip.track != TrackKind::Video
            || (*clip.fitOverride != Fit::Contain && *clip.fitOverride != Fit::Cover))) {
            return error("nieprawidłowe dopasowanie obrazu klipu.");
        }
        if (!clip.backgroundRemoval.isValid()
            || (clip.track != TrackKind::Video && clip.backgroundRemoval != BackgroundRemoval{})) {
            return error("nieprawidłowe ustawienia usuwania tła klipu obrazu.");
        }
        const auto& lut = clip.effects.lut;
        if (!lut.isValid() || (clip.track != TrackKind::Video && lut.data)) {
            const auto* reason = lut.data ? ClipLut::nameError(lut.name) : nullptr;
            return error(reason ? reason : "nieprawidłowe ustawienia LUT 3D klipu obrazu.");
        }
        if (!clip.effects.isValid()) {
            if (!clip.effects.isColorCorrectionValid()) {
                return error("nieprawidłowa korekcja barw. Ustaw ekspozycję od −4 do 4 EV, "
                             "nasycenie od 0 do 2 i temperaturę od −1 do 1.");
            }
            return error("nieprawidłowe ustawienia filtrów obrazu. Ustaw szarość 0–1, kontrast 0–2 i jasność od −1 do 1.");
        }

        const Id sourceId = canonicalId(clip.sourceId);
        if (sourceId.empty()) {
            return error("nieprawidłowy identyfikator źródła.");
        }
        const auto sourceIt = sources.find(sourceId);
        if (sourceIt == sources.end()) {
            return error("brak wskazanego źródła w dokumencie projektu.");
        }
        const SourceEntry& entry = sourceIt->second;
        const Source& source = *entry.source;
        const auto kind = streamKindForTrack(clip.track);
        if (!kind) {
            return error("ta ścieżka nie obsługuje klipów multimedialnych.");
        }
        const auto stream = entry.streams.find(clip.streamIndex);
        if (stream == entry.streams.end()) {
            return error("brak wskazanego strumienia w metadanych źródła.");
        }
        if (stream->second != *kind) {
            return error("rodzaj strumienia nie pasuje do ścieżki.");
        }
        if (const auto& stabilization = clip.stabilization.curve) {
            if (clip.track != TrackKind::Video || source.isStill || clip.streamIndex != stabilization->streamIndex
                || (checkedStabilizations.insert(stabilization.get()).second && !stabilization->isValid())
                || (clip.freezeFrame && !stabilization->at(clip.freezeFrame->source.frame.presentationIndex,
                                                          clip.freezeFrame->source.frame.timeUs))) {
                return error("nieprawidłowe dane stabilizacji obrazu.");
            }
        }

        // Audio może kończyć się wcześniej niż obraz. Zakres klipu jest
        // wspólny dla strumieni, a odczyt może dopełnić brakujące próbki ciszą.
        if (clip.startUs < 0) {
            return error("początek na osi jest ujemny.");
        }
        if (source.isStill && (clip.track != TrackKind::Video || clip.linkId || clip.frameRange
            || clip.metadataSourceEnd || clip.rateNum != 1 || clip.rateDen != 1 || clip.trimTiming)) {
            return error("zdjęcie wymaga samodzielnego klipu obrazu o tempie 1×.");
        }
        if (clip.freezeFrame) {
            const auto& freeze = *clip.freezeFrame;
            const auto& frame = freeze.source;
            const auto info = std::ranges::find(source.streams, clip.streamIndex, &Stream::index);
            if (lane != 0 || clip.track != TrackKind::Video || source.isStill || info->isAttachedPicture
                || clip.linkId || clip.frameRange || clip.trimTiming || clip.sourceAnchor
                || clip.metadataSourceEnd || clip.reversed || clip.rateNum != 1 || clip.rateDen != 1
                || clip.inUs != 0 || clip.outUs != 0 || !clip.transformKeyframes.empty()) {
                return error("zamrożenie wymaga samodzielnego klipu na V1 ze statyczną transformacją.");
            }
            if (!frame.frame.presentationPts
                || frame.frame.presentationIndex > std::uint64_t{std::numeric_limits<TimeUs>::max()}
                || frame.timeBaseNum <= 0 || frame.timeBaseDen <= 0
                || (info->timeBaseNum > 0 && std::int64_t{info->timeBaseNum} * frame.timeBaseDen
                    != std::int64_t{info->timeBaseDen} * frame.timeBaseNum)) {
                return error("nieprawidłowy indeks, PTS lub podstawa czasu zamrożonej klatki.");
            }
            if (!(PreciseTimeUs{} < freeze.duration)
                || PreciseTimeUs{maxFreezeFrameDurationUs, {}} < freeze.duration) {
                return error("nieprawidłowa długość zamrożenia klatki.");
            }
        } else if (clip.inUs < 0 || clip.outUs < clip.inUs || (!source.isStill && clip.outUs > source.durationUs)
            || (clip.outUs == clip.inUs && !clip.trimTiming)) {
            return error("zakres źródła musi być niepusty i mieścić się w granicach materiału.");
        }
        if (clip.trimTiming && ((!clip.frameRange && clip.trimTiming->frameIn != PreciseTimeUs{})
            || clip.trimTiming->sourceIn.wholeUs != clip.inUs
            || clip.trimTiming->sourceOut.wholeUs != clip.outUs
            || clip.trimTiming->audioSourceOrigin.wholeUs < 0
            || clip.trimTiming->audioSourceEnd < clip.trimTiming->sourceOut)) {
            return error("nieprawidłowe dokładne odwzorowanie przyciętego klipu.");
        }
        if (clip.metadataSourceEnd && !clip.trimTiming
            && (clip.frameRange
                || (clip.track != TrackKind::Video && clip.track != TrackKind::Original)
                || clip.metadataSourceEnd->wholeUs
                    != (clip.sourceAnchor ? clip.sourceAnchor->audioEndUs.value_or(clip.outUs) : clip.outUs))) {
            return error("dokładny koniec pełnego obrazu nie pasuje do zakresu klipu.");
        }
        if (clip.rateNum <= 0 || clip.rateDen <= 0 || std::gcd(clip.rateNum, clip.rateDen) != 1) {
            return error("tempo musi być dodatnim, skróconym ułamkiem.");
        }
        if (clip.reversed && (source.isStill
            || (clip.track != TrackKind::Video && clip.track != TrackKind::Original))) {
            return error("odtwarzanie wstecz wymaga filmu lub jego oryginalnego dźwięku.");
        }
        if (clip.reversed && clip.rateNum != clip.rateDen
            && (clip.track == TrackKind::Original || !clip.trimTiming)) {
            return error("odwrócony dźwięk filmu wymaga tempa 1×, a obraz w innym tempie wymaga dokładnych granic.");
        }
        try {
            if (clip.frameRange) {
                const auto& range = *clip.frameRange;
                if (const auto reason = validateFrameRange(range); !reason.empty()) {
                    return error(reason);
                }
                const auto video = std::ranges::find(source.streams, range.streamIndex, &Stream::index);
                if ((!clip.trimTiming && (range.in.timeUs > clip.inUs || range.end.timeUs < clip.outUs
                        || (!clip.sourceAnchor && (range.in.timeUs != clip.inUs || range.end.timeUs != clip.outUs))))
                    || video == source.streams.end() || video->kind != StreamKind::Video
                    || (video->timeBaseNum > 0 && video->timeBaseDen > 0
                        && std::int64_t{video->timeBaseNum} * range.timeBaseDen
                            != std::int64_t{video->timeBaseDen} * range.timeBaseNum)
                    || (clip.track == TrackKind::Video && clip.streamIndex != range.streamIndex)
                    || (clip.track != TrackKind::Video && clip.track != TrackKind::Original)) {
                    return error("dokładne granice nie pasują do klipu i jego strumienia obrazu.");
                }
                if (const auto& timing = clip.trimTiming) {
                    const auto [frameIn, frameEnd] = detail::trimFrameBounds(source, *video, range);
                    if (timing->frameIn != frameIn) {
                        return error("dokładny początek zakresu I/O nie zgadza się z PTS obrazu.");
                    }
                    if (timing->sourceIn < frameIn && !hasAudioLead(project, clip, source, *video, frameIn)) {
                        return error("zakres I/O pomija początek klipu. Wybierz wcześniejszą klatkę I.");
                    }
                    if (frameEnd < timing->sourceOut) {
                        return error("zakres I/O pomija koniec klipu. Wybierz późniejszą klatkę O.");
                    }
                    if (frameEnd.wholeUs > source.durationUs) {
                        return error("koniec zakresu I/O wykracza poza granice źródła.");
                    }
                }
            }
            const auto end = clipEndTime(clip);
            if (!clip.transformKeyframes.empty()) {
                const auto points = clip.transformKeyframes.points();
                const auto duration = transformDurationUs(clip, end);
                TimeUs previous = -1;
                if (points.size() > maxTransformKeyframes) {
                    return error("zbyt wiele klatek kluczowych transformacji.");
                }
                for (const auto& point : points) {
                    if (point.offsetUs <= previous || point.offsetUs > duration || !point.transform.isValid()) {
                        return error("nieprawidłowa klatka kluczowa transformacji lub powtórzony czas.");
                    }
                    previous = point.offsetUs;
                }
            }
            if (clip.reversed) {
                const auto timingStream = std::ranges::find(source.streams,
                    clip.frameRange ? clip.frameRange->streamIndex : clip.streamIndex, &Stream::index);
                if (timingStream->isAttachedPicture) {
                    return error("odtwarzanie wstecz wymaga ruchomego obrazu.");
                }
                const auto timing = trimTimingForRate(clip, source, *timingStream);
                if (!(timing.sourceIn < timing.sourceOut)) {
                    return error("odtwarzanie wstecz wymaga niepustego zakresu źródła.");
                }
                validateRatePhase(clip, timing, project.profile);
            } else if (clip.trimTiming && clip.rateNum != clip.rateDen) {
                validateRatePhase(clip, *clip.trimTiming, project.profile);
            }
            const auto endUs = end.wholeUs;
            if (!std::isfinite(clip.audio.noiseReduction) || clip.audio.noiseReduction < 0.0
                || clip.audio.noiseReduction > 1.0) {
                return error("ustaw siłę redukcji szumów od 0 do 100%.");
            }
            if (clip.audio.noiseReduction != 0.0 && kind != StreamKind::Audio) {
                return error("redukcję szumów można zastosować tylko do klipu dźwięku.");
            }
            const auto& audio = clip.audio;
            if (!std::isfinite(audio.duckingDb) || audio.duckingDb < 0.0 || audio.duckingDb > 30.0) {
                return error("ustaw ściszanie muzyki od 0 do 30 dB.");
            }
            if (audio.duckingAttackMs < AudioParameters::minDuckingAttackMs
                || audio.duckingAttackMs > AudioParameters::maxDuckingAttackMs
                || audio.duckingReleaseMs < AudioParameters::minDuckingReleaseMs
                || audio.duckingReleaseMs > AudioParameters::maxDuckingReleaseMs) {
                return error("ustaw czas narastania ściszania od 5 do 500 ms i powrotu od 50 do 2000 ms.");
            }
            if (clip.track != TrackKind::Music && (audio.duckingDb != 0.0
                || audio.duckingAttackMs != AudioParameters::defaultDuckingAttackMs
                || audio.duckingReleaseMs != AudioParameters::defaultDuckingReleaseMs)) {
                return error("ściszanie można ustawić tylko na ścieżce Muzyka.");
            }
            if (kind == StreamKind::Audio) {
                const auto limit = audioFadeLimitUs(clip, end);
                if (!std::isfinite(audio.gainDb) || audio.gainDb < -60.0 || audio.gainDb > 12.0) {
                    return error("ustaw głośność od −60 do +12 dB.");
                }
                if (audio.fadeInUs < 0 || audio.fadeOutUs < 0 || audio.fadeInUs > limit
                    || audio.fadeOutUs > limit - audio.fadeInUs) {
                    return error("ustaw nieujemne czasy narastania i zanikania, których suma mieści się w klipie.");
                }
            }
            if (clip.sourceAnchor && !clip.trimTiming) {
                const auto& anchor = *clip.sourceAnchor;
                // Przeniesienie ułamka może przesunąć całkowity koniec na osi
                // o 1 µs względem całkowitej granicy źródła.
                const auto lastOffset = clip.metadataSourceEnd && clip.rateNum == clip.rateDen
                    ? clip.outUs - clip.inUs - 1 : endUs - clip.startUs - 1;
                if (anchor.inUs < 0 || anchor.inUs > clip.inUs || anchor.elapsedUs < 0
                    || anchor.elapsedUs > std::numeric_limits<TimeUs>::max() - lastOffset
                    || (anchor.audioEndUs && (*anchor.audioEndUs < clip.outUs
                                              || (!source.isStill && *anchor.audioEndUs > source.durationUs)))
                    || (clip.frameRange && anchor.inUs != clip.frameRange->in.timeUs)) {
                    return error("nieprawidłowy początek odwzorowania źródła.");
                }
                const Rate rate(clip.rateNum, clip.rateDen);
                if (clip.frameRange && rate.numerator() == rate.denominator()) {
                    if (anchor.elapsedUs != clip.inUs - anchor.inUs) {
                        return error("nieprawidłowe przesunięcie zakresu źródła.");
                    }
                } else if (sourceOffsetUs(anchor.elapsedUs, rate) < clip.inUs - anchor.inUs
                    || sourceOffsetUs(anchor.elapsedUs + lastOffset, rate) >= clipRateEndUs(clip) - anchor.inUs) {
                    return error("odwzorowanie wykracza poza granice źródła klipu.");
                }
            }
            ranges.push_back({lane, &clip, end});
        } catch (const std::logic_error& reason) {
            return error(reason.what());
        } catch (const std::overflow_error& reason) {
            return error(reason.what());
        }

        if (clip.linkId) {
            Id linkId = canonicalId(*clip.linkId);
            if (linkId.empty()) {
                return error("nieprawidłowy identyfikator powiązania.");
            }
            if (clip.track != TrackKind::Video && clip.track != TrackKind::Original) {
                return error("powiązanie wymaga ścieżki obrazu lub oryginalnego dźwięku.");
            }
            auto [link, inserted] = links.try_emplace(std::move(linkId), LinkPair{&clip});
            if (!inserted) {
                LinkPair& pair = link->second;
                const Clip& first = *pair.first;
                if (pair.complete || first.track == clip.track
                    || !detail::linkTimingError(first, clip).empty()) {
                    return error("powiązanie wymaga jednej zgodnej pary obrazu i oryginalnego dźwięku.");
                }
                pair.complete = true;
            }
        }
        if (forExport && !unavailableSource
            && (source.availability == SourceAvailability::Missing
                || source.availability == SourceAvailability::Unreadable)) {
            unavailableSource = &source;
        }
        return {};
    };
    const auto lanes = project.clipLanes();
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        for (const auto& clip : lanes[lane]) {
            if (auto result = validateClip(clip, lane); !result) {
                return result;
            }
        }
    }

    for (const Cue& cue : project.cues) {
        if (auto result = registerId(ids, cue.id, "Napis"); !result) {
            return result;
        }
        if (const auto& anchor = cue.anchor) {
            const auto video = videos.find(canonicalId(anchor->clipId));
            if (video == videos.end() || video->second->freezeFrame) {
                return {"Napis " + cue.id + " wskazuje nieistniejące ujęcie obrazu."};
            }
            const auto& clip = *video->second;
            const auto& source = *sources.at(canonicalId(clip.sourceId)).source;
            if (anchor->sourceIn.wholeUs < 0 || !(anchor->sourceIn < anchor->sourceOut)
                || (!source.isStill && anchor->sourceOut.wholeUs > source.durationUs)) {
                return {"Zakres przypiętego napisu " + cue.id + " musi mieścić się w materiale źródłowym."};
            }
            try {
                if (const auto range = detail::projectCueAnchor(project, clip, *anchor)) {
                    static_cast<void>(detail::cueEndUs(range->end));
                }
            } catch (const std::exception& error) {
                return {"Nie można obliczyć czasu przypiętego napisu " + cue.id + ". " + error.what()};
            }
        } else {
            const auto range = *visibleCueRange(project, cue);
            if (cue.startUs < 0 || !(range.start < range.end)
                || (cue.endUs == std::numeric_limits<TimeUs>::max() && cue.endFraction.numerator() != 0)) {
                return {"Zakres napisu " + cue.id + " musi być nieujemny, niepusty i mieścić się na osi."};
            }
        }
        const auto relative = [](double value) { return value >= 0.0 && value <= 1.0; };
        const auto& style = cue.style;
        if (!(style.sizeRelative > 0.0 && relative(style.sizeRelative))
            || !relative(style.outlineRelative) || !relative(style.positionX) || !relative(style.positionY)) {
            return {"Sprawdź rozmiar, obrys i pozycję napisu " + cue.id + ". Podaj wartości względne od 0 do 1 i dodatni rozmiar."};
        }
    }
    for (const auto& [id, pair] : links) {
        if (ids.contains(id)) {
            return {"Identyfikator powiązania " + id + " jest już używany przez element projektu."};
        }
        if (!pair.complete) {
            return {"Brak drugiego klipu w powiązaniu " + id + "."};
        }
    }

    std::sort(ranges.begin(), ranges.end(), [](const ClipRange& left, const ClipRange& right) {
        if (left.lane != right.lane) {
            return left.lane < right.lane;
        }
        if (left.clip->track != right.clip->track) {
            return left.clip->track < right.clip->track;
        }
        return detail::startOf(*left.clip) < detail::startOf(*right.clip);
    });
    for (std::size_t i = 1; i < ranges.size(); ++i) {
        const ClipRange& previous = ranges[i - 1];
        const Clip& current = *ranges[i].clip;
        const bool overlap = previous.lane != 0 || previous.clip->trimTiming || current.trimTiming
                || previous.clip->freezeFrame || current.freezeFrame
            ? detail::startOf(current) < previous.end
            : current.startUs < previous.end.wholeUs;
        if (previous.lane == ranges[i].lane && previous.clip->track == current.track && overlap) {
            return {"Klipy " + previous.clip->id + " i " + current.id
                    + " nakładają się na tej samej ścieżce."};
        }
    }

    if (forExport) {
        if (ranges.empty() && project.cues.empty()) {
            return {"Nie można eksportować projektu z pustą osią."};
        }
        if (unavailableSource && unavailableSource->availability == SourceAvailability::Missing) {
            return {"Nie można eksportować projektu, ponieważ brakuje pliku używanego źródła "
                    + unavailableSource->id + ". Wskaż bieżącą lokalizację pliku."};
        }
        if (unavailableSource) {
            return {"Nie można eksportować projektu, ponieważ nie można odczytać pliku używanego źródła "
                    + unavailableSource->id + ". Sprawdź uprawnienia do odczytu lub wskaż działającą kopię pliku."};
        }
    }
    return {};
}

} // namespace

ValidationResult validateProject(const Project& project)
{
    return validate(project, false);
}

ValidationResult validateForExport(const Project& project)
{
    return validate(project, true);
}

} // namespace montaz::core
