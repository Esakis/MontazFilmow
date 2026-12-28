#pragma once

#include "core/Project.h"
#include "core/Time.h"

#include <array>
#include <memory>

namespace montaz::core {

struct ProjectFrameSample {
    std::int64_t index;
    TimeUs timeUs;
    Rate fps;
};

struct PlannedClip {
    Id clipId;
    Id sourceId; // Pisownia identyfikatora z rekordu Source.
    Id trackId;
    TrackKind track;
    std::optional<Id> linkId;
    std::filesystem::path sourcePath;
    SourceAvailability availability;
    Stream stream;
    TimeUs sourceUs; // We wspólnej bazie czasowej źródła.
    TimeUs startUs;
    TimeUs endUs;
    TimeUs inUs;
    TimeUs outUs;
    Rate rate;
    std::optional<FrameRange> frameRange;
    Submicrosecond startFraction;
    // Pozycja od zapisanego I, również po podziale klipu z zakresem.
    // W części A/V obie ścieżki otrzymują to samo odwzorowanie.
    TimeUs frameRangeOffsetUs = 0;
    // Odczyt obrazu na siatce projektu przy tempie 1×.
    std::optional<ProjectFrameSample> videoSample = std::nullopt;
    std::optional<PreciseTimeUs> exactFrameRangeOffset = std::nullopt;
    std::optional<SourceFileStamp> fileStamp;
    // Pozycja we wspólnej bazie PTS przy dokładnym odwzorowaniu bez indeksowanego I/O.
    std::optional<PreciseTimeUs> exactSourceTime = std::nullopt;
    bool isStill = false;
    // Odtwarzanie wstecz i zatrzymanie na O wybierają PTS ściśle przed granicą.
    bool beforeSourceBoundary = false;
    // Przy zatrzymaniu na I pierwszy PTS może wypadać później od początku klipu.
    std::optional<PreciseTimeUs> heldFirstFrameLimit;
    std::optional<FrozenFrame> frozenFrame;
};

struct VideoGeometry {
    int sourceWidth;
    int sourceHeight;
    int rotationDegrees;
};

struct PlannedVideo {
    PlannedClip clip;
    VideoGeometry geometry;
    VideoEffects effects;
    VideoTransform transform;
    bool animatedTransform = false;
    ClipStabilization stabilization;
    BackgroundRemoval backgroundRemoval;
    std::optional<Fit> fitOverride = std::nullopt;

    [[nodiscard]] bool requiresTransformComposition() const noexcept
    {
        return animatedTransform || !transform.isIdentity() || stabilization.curve;
    }
};

struct PlannedAudio {
    PlannedClip clip;
    AudioParameters parameters;
};

// Plan posiada własne dane i może żyć dłużej niż projekt oraz jego indeks.
struct PlannedTransition {
    PlannedVideo incoming;
    int kind;
    double progress;
};

struct FramePlan {
    TimeUs timelineUs;
    Profile profile; // Docelowe wymiary, dopasowanie, klatkaż i przestrzeń barw.
    std::optional<PlannedVideo> video; // Brak obrazu oznacza czarne tło.
    std::vector<PlannedAudio> audio;   // Kolejność: Original, Music, Voice.
    std::vector<Cue> captions; // Według początku, przy remisie w kolejności projektu.
    std::array<std::optional<PlannedVideo>, 2> videoLayers;
    std::optional<PlannedTransition> transition;

    [[nodiscard]] bool hasBackgroundRemoval() const noexcept
    {
        const auto active = [](const auto& video) { return video && video->backgroundRemoval.active(); };
        return active(video) || active(videoLayers[0]) || active(videoLayers[1])
            || (transition && transition->incoming.backgroundRemoval.active());
    }
};

struct TransitionAudioFade {
    PreciseTimeUs cut;
    TimeUs durationUs;
};

struct AudioClipRange {
    Clip clip;
    std::filesystem::path sourcePath;
    PreciseTimeUs end;
    std::optional<std::int64_t> frameOriginPts;
    SourceAvailability availability = SourceAvailability::Unknown;
    std::optional<SourceFileStamp> fileStamp;
    std::optional<TransitionAudioFade> transitionIn;
    std::optional<TransitionAudioFade> transitionOut;
};

// Własna, niezmienna migawka z indeksem do wielokrotnych zapytań.
class ProjectEvaluator {
public:
    // Waliduje model. Dla błędu walidacji zgłasza std::invalid_argument.
    explicit ProjectEvaluator(const Project& project);

    [[nodiscard]] TimeUs endUs() const noexcept;
    [[nodiscard]] PreciseTimeUs endTime() const noexcept;
    // Niewyciszone zakresy, posortowane na każdej ścieżce.
    // Kolejność ścieżek: Original, Music, Voice.
    [[nodiscard]] std::array<std::vector<AudioClipRange>, 3> audioClips() const;
    // Zakres projektu to [0, endUs()). Pomija wyciszone ścieżki.
    [[nodiscard]] std::optional<FramePlan> evaluate(TimeUs tUs) const;
    // Ocenia dokładny początek klatki w klatkażu projektu.
    [[nodiscard]] std::optional<FramePlan> evaluateFrame(std::int64_t frameIndex) const;

private:
    [[nodiscard]] std::optional<FramePlan> evaluateAt(
        TimeUs tUs, std::optional<std::int64_t> frameIndex) const;
    struct Index;
    std::shared_ptr<const Index> index_;
};

// Zapytanie jednorazowe. Do serii odczytów służy ProjectEvaluator.
[[nodiscard]] std::optional<FramePlan> evaluate(const Project& project, TimeUs tUs);

} // namespace montaz::core
