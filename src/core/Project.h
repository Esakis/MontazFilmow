#pragma once

#include "core/FrameRange.h"
#include "core/Lut3D.h"
#include "core/Time.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace montaz::core {

using Id = std::string;
using TimeUs = std::int64_t;

// UUID zapisany w postaci 8-4-4-4-12, z małymi literami.
[[nodiscard]] Id newId();

inline constexpr TimeUs defaultStillDurationUs = 5'000'000;

enum class Fit { Contain, Cover };
enum class ColorSpace { SdrRec709 };
enum class TrackKind { Video, Original, Music, Voice, Captions };
enum class StreamKind { Video, Audio, Other };
enum class SourceAvailability { Unknown, Available, Missing, Unreadable };
enum class HdrTransfer { None, Pq, Hlg };
enum class BackgroundMode { Off, Person, Color };

struct BackgroundRemoval {
    BackgroundMode mode = BackgroundMode::Off;
    std::string color = "#00FF00";
    double threshold = 0.2;
    double softness = 0.1;

    [[nodiscard]] bool active() const noexcept { return mode != BackgroundMode::Off; }
    [[nodiscard]] bool isValid() const noexcept;
    bool operator==(const BackgroundRemoval&) const = default;
};

struct VideoColor {
    // Kody kolorów FFmpeg odczytane z kontenera lub kodeka.
    // Brak wartości oznacza nieokreślone pole.
    std::optional<int> primaries;
    std::optional<int> transfer;
    std::optional<int> matrix;
    std::optional<int> range;
    HdrTransfer hdr = HdrTransfer::None;
    bool operator==(const VideoColor&) const = default;
};

struct Profile {
    int width = 1920;
    int height = 1080;
    std::int64_t fpsNum = 30;
    std::int64_t fpsDen = 1;
    Fit fit = Fit::Contain;
    ColorSpace colorSpace = ColorSpace::SdrRec709;
    bool automaticFormat = true;
    bool operator==(const Profile&) const = default;
};

struct Stream {
    // Indeks w metadanych źródła, niezależny od pozycji w kolekcji streams.
    int index = -1;
    StreamKind kind = StreamKind::Other;
    bool isDefault = false;
    // Czasy w mikrosekundach. startUs jest względny wobec Source::ptsOriginUs.
    std::optional<TimeUs> startUs;
    std::optional<TimeUs> durationUs;
    int timeBaseNum = 0;
    int timeBaseDen = 1;
    // Okładka ma typ Other, aby nie była wybierana do ścieżki Video.
    bool isAttachedPicture = false;
    int width = 0;
    int height = 0;
    // Obrót obrazu zgodnie z ruchem wskazówek zegara w zakresie [0, 360).
    int rotationDegrees = 0;
    int sarNum = 0;
    int sarDen = 1;
    // Nominalny klatkaż. Rzeczywiste chwile prezentacji wyznacza PTS.
    std::int64_t fpsNum = 0;
    std::int64_t fpsDen = 1;
    VideoColor color;
    int sampleRate = 0;
    int channels = 0;
    // Oryginalny początek w jednostkach timeBase. Starsze rekordy mogą
    // zawierać tylko startUs po przeliczeniu na wspólną oś źródła.
    std::optional<std::int64_t> startPts = std::nullopt;
    // Surowy czas trwania w jednostkach timeBase. durationUs nadal służy starszym odbiorcom.
    std::optional<std::int64_t> durationTicks = std::nullopt;
    // Koniec użytecznych próbek na osi źródła, po pominięciu dopełnienia kodeka.
    std::optional<TimeUs> decodedAudioEndUs = std::nullopt;
    bool operator==(const Stream&) const = default;
};

struct SourceFileStamp {
    std::uint64_t volume = 0;
    std::uint64_t fileIdLow = 0;
    std::uint64_t fileIdHigh = 0;
    std::uint64_t size = 0;
    std::uint64_t created = 0;
    std::uint64_t modified = 0;
    bool extendedId = false;
    bool operator==(const SourceFileStamp&) const = default;
};

struct Source {
    Id id = newId();
    std::filesystem::path path;
    // Długość osi źródła. Zero, gdy brak dostępnych danych o czasie trwania.
    TimeUs durationUs = 0;
    std::vector<Stream> streams;
    int width = 0;
    int height = 0;
    int rotationDegrees = 0;
    std::int64_t fpsNum = 0;
    std::int64_t fpsDen = 1;
    SourceAvailability availability = SourceAvailability::Unknown;
    // Wspólne zero osi źródła w skali PTS przeliczonej na mikrosekundy.
    // Najwcześniejszy znany początek kontenera lub obrazu/dźwięku, w razie braku 0.
    TimeUs ptsOriginUs = 0;
    std::optional<TimeUs> containerStartUs;
    std::optional<TimeUs> containerDurationUs;
    // Proporcje piksela i kolor domyślnego ruchomego obrazu.
    int sarNum = 0;
    int sarDen = 1;
    VideoColor color;
    // Znacznik sesji dla odczytu i historii ręcznej podmiany pliku w tej samej lokalizacji.
    // Ścieżki zapisane w dokumencie pozostają przenośne między dyskami.
    std::optional<SourceFileStamp> fileStamp;
    // Nieruchomy obraz. Zakres na osi ustala klip, niezależnie od długości źródła.
    bool isStill = false;
    // Identyfikacja zdjęcia zapisana w projekcie. Podmiana wymaga jawnego wskazania pliku.
    std::optional<SourceFileStamp> stillFileStamp;
    bool operator==(const Source&) const = default;
};

struct VideoEffects {
    bool grayscale = false;
    double grayscaleIntensity = 0.0;
    double contrast = 1.0;
    double brightness = 0.0;
    bool bypass = false;
    double exposureEv = 0.0;
    double saturation = 1.0;
    double temperature = 0.0;
    ClipLut lut;

    [[nodiscard]] double effectiveGrayscaleIntensity() const noexcept
    {
        // Dawne projekty i wywołania API włączały pełną szarość samą flagą.
        return grayscale && grayscaleIntensity == 0.0 ? 1.0 : grayscaleIntensity;
    }

    [[nodiscard]] bool hasLegacyAdjustments() const noexcept
    {
        return effectiveGrayscaleIntensity() != 0.0 || contrast != 1.0 || brightness != 0.0;
    }

    [[nodiscard]] bool hasColorCorrection() const noexcept
    {
        return exposureEv != 0.0 || saturation != 1.0 || temperature != 0.0;
    }

    [[nodiscard]] bool hasActiveEffects() const noexcept
    {
        return !bypass && (hasLegacyAdjustments() || hasColorCorrection() || hasActiveLut());
    }

    [[nodiscard]] bool hasActiveLut() const noexcept
    {
        return !bypass && lut.data && lut.intensity > 0.0;
    }

    [[nodiscard]] bool isColorCorrectionValid() const noexcept
    {
        // Domknięte przedziały odrzucają też NaN i nieskończoności.
        return exposureEv >= -4.0 && exposureEv <= 4.0
            && saturation >= 0.0 && saturation <= 2.0
            && temperature >= -1.0 && temperature <= 1.0;
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        return grayscaleIntensity >= 0.0 && grayscaleIntensity <= 1.0
            && contrast >= 0.0 && contrast <= 2.0
            && brightness >= -1.0 && brightness <= 1.0
            && isColorCorrectionValid() && lut.isValid();
    }
    bool operator==(const VideoEffects&) const = default;
};

struct VideoTransform {
    // Translation in canvas fractions, clockwise rotation in degrees.
    double x = 0.0;
    double y = 0.0;
    double scale = 1.0;
    double rotation = 0.0;

    [[nodiscard]] bool isIdentity() const noexcept
    {
        return x == 0.0 && y == 0.0 && scale == 1.0
            && (rotation == 0.0 || rotation == -360.0 || rotation == 360.0);
    }
    [[nodiscard]] bool isValid() const noexcept
    {
        return x >= -2.0 && x <= 2.0 && y >= -2.0 && y <= 2.0
            && scale >= 0.05 && scale <= 8.0 && rotation >= -360.0 && rotation <= 360.0;
    }
    bool operator==(const VideoTransform&) const = default;
};

struct TransformKeyframe {
    TimeUs offsetUs = 0;
    VideoTransform transform;
    bool operator==(const TransformKeyframe&) const = default;
};

class TransformKeyframes {
public:
    TransformKeyframes() = default;
    explicit TransformKeyframes(std::vector<TransformKeyframe> points);

    [[nodiscard]] std::span<const TransformKeyframe> points() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return !points_; }
    bool operator==(const TransformKeyframes& other) const noexcept;

private:
    // Migawki projektu, schowek i historia współdzielą niezmienioną krzywą.
    std::shared_ptr<const std::vector<TransformKeyframe>> points_;
};

struct AudioParameters {
    static constexpr int defaultDuckingAttackMs = 80;
    static constexpr int defaultDuckingReleaseMs = 400;
    static constexpr int minDuckingAttackMs = 5;
    static constexpr int maxDuckingAttackMs = 500;
    static constexpr int minDuckingReleaseMs = 50;
    static constexpr int maxDuckingReleaseMs = 2000;

    double gainDb = 0.0;
    TimeUs fadeInUs = 0;
    TimeUs fadeOutUs = 0;
    double noiseReduction = 0.0;
    double duckingDb = 0.0;
    int duckingAttackMs = defaultDuckingAttackMs;
    int duckingReleaseMs = defaultDuckingReleaseMs;
    bool operator==(const AudioParameters&) const = default;
};

// Początek odwzorowania sprzed podziału. Zachowuje fazę tempa przy
// obliczaniu czasu źródła w nowym fragmencie.
struct ClipSourceAnchor {
    TimeUs inUs = 0;
    TimeUs elapsedUs = 0;
    // Pierwotny koniec starszego zakresu. Wewnętrzne cięcia dzielą
    // próbki według granicy na osi i zachowują wspólną fazę oryginału.
    std::optional<TimeUs> audioEndUs = std::nullopt;
    bool operator==(const ClipSourceAnchor&) const = default;
};

struct ClipTrimTiming {
    // Dokładny zakres źródła także po zmianie tempa i podziale pomiędzy PTS.
    PreciseTimeUs sourceIn;
    PreciseTimeUs sourceOut;
    // Pierwszy zachowany PTS indeksu może poprzedzać granicę po podziale.
    // Bez indeksowanego I/O pole jest zerowe.
    PreciseTimeUs frameIn;
    // Wspólne kotwice dla fazy próbek i rozgrzania filtra po podziale i skoku.
    PreciseTimeUs audioSourceOrigin;
    PreciseTimeUs audioTimelineOrigin;
    PreciseTimeUs audioSourceEnd;
    bool operator==(const ClipTrimTiming&) const = default;
};

inline constexpr TimeUs minFreezeFrameDurationUs = 100'000;
inline constexpr TimeUs maxFreezeFrameDurationUs = 60'000'000;

struct FrozenFrame {
    SourceFramePoint frame;
    int timeBaseNum = 0;
    int timeBaseDen = 1;
    bool operator==(const FrozenFrame&) const = default;
};

struct FreezeFrame {
    FrozenFrame source;
    PreciseTimeUs duration;
    bool operator==(const FreezeFrame&) const = default;
};

struct StabilizationCurve;

struct ClipStabilization {
    // Migawki, fragmenty po podziale i schowek współdzielą dane źródłowe.
    std::shared_ptr<const StabilizationCurve> curve;
    bool operator==(const ClipStabilization& other) const noexcept;
};

struct Clip {
    Id id = newId();
    Id sourceId;
    int streamIndex = -1;
    TrackKind track = TrackKind::Video;
    TimeUs startUs = 0;
    TimeUs inUs = 0;
    TimeUs outUs = 0;
    std::int64_t rateNum = 1;
    std::int64_t rateDen = 1;
    std::optional<Id> linkId;
    VideoEffects effects;
    AudioParameters audio;
    // Dokładny zakres odczytu obrazu. Original zachowuje go też po rozłączeniu,
    // aby utrzymać fazę dźwięku. Po podziale inUs i outUs ograniczają fragment.
    std::optional<FrameRange> frameRange;
    // Reszta dokładnego początku na osi po zaokrągleniu startUs w dół.
    Submicrosecond startFraction;
    std::optional<ClipSourceAnchor> sourceAnchor;
    // Dokładny koniec pełnego obrazu we wspólnej bazie A/V. Po podziale
    // wewnętrzna granica jest całkowita, a dźwięk nadal zna koniec oryginału.
    std::optional<PreciseTimeUs> metadataSourceEnd = std::nullopt;
    std::optional<ClipTrimTiming> trimTiming = std::nullopt;
    VideoTransform videoTransform;
    TransformKeyframes transformKeyframes;
    bool reversed = false;
    std::optional<FreezeFrame> freezeFrame;
    ClipStabilization stabilization;
    BackgroundRemoval backgroundRemoval;
    // Kadrowanie może dopasować ujęcie niezależnie od trybu płótna.
    std::optional<Fit> fitOverride = std::nullopt;
    bool operator==(const Clip&) const = default;
};

struct CaptionStyle {
    std::string fontFamily;
    double sizeRelative = 0.045;
    std::uint32_t color = 0xffffffffu; // ARGB
    std::uint32_t outlineColor = 0xff000000u; // ARGB
    double outlineRelative = 0.002;
    double positionX = 0.5;
    double positionY = 0.9;
    bool operator==(const CaptionStyle&) const = default;
};

struct CueAnchor {
    Id clipId;
    PreciseTimeUs sourceIn;
    PreciseTimeUs sourceOut;
    bool operator==(const CueAnchor&) const = default;
};

struct Cue {
    Id id = newId();
    TimeUs startUs = 0;
    TimeUs endUs = 0;
    std::string text;
    CaptionStyle style;
    // Po przypięciu aktywny zakres wyznacza kotwica i bieżący stan klipu.
    std::optional<CueAnchor> anchor = std::nullopt;
    // Odpinanie zachowuje ułamkowe granice na osi projektu.
    Submicrosecond startFraction;
    Submicrosecond endFraction;
    bool operator==(const Cue&) const = default;
};

struct Track {
    TrackKind kind = TrackKind::Video;
    Id id = newId();
    bool muted = false;
    bool operator==(const Track&) const = default;
};

[[nodiscard]] std::vector<Track> defaultTracks();

struct VideoTransition {
    Id fromId;
    Id toId;
    int kind = 0;
    TimeUs durationUs = 0;
    bool fadeAudio = false;
    bool operator==(const VideoTransition&) const = default;
};

struct Project {
    static constexpr int currentSchemaVersion = 1;

    int schemaVersion = currentSchemaVersion;
    Id id = newId();
    Profile profile;
    std::vector<Source> sources;
    std::vector<Clip> clips;
    std::vector<Cue> cues;
    std::vector<Track> tracks = defaultTracks();
    std::array<std::vector<Clip>, 2> videoLayers;
    std::vector<VideoTransition> videoTransitions;

    [[nodiscard]] bool hasVideoLayers() const noexcept
    {
        return !videoLayers[0].empty() || !videoLayers[1].empty();
    }

    // V1 i ścieżki audio pozostają w clips. Indeksy 1 i 2 odpowiadają V2 i V3.
    [[nodiscard]] std::array<std::span<const Clip>, 3> clipLanes() const noexcept
    {
        return {clips, videoLayers[0], videoLayers[1]};
    }

    bool operator==(const Project&) const = default;
};

inline constexpr TimeUs minVideoTransitionUs = 100'000;
inline constexpr TimeUs maxVideoTransitionUs = 5'000'000;
[[nodiscard]] TimeUs videoTransitionLimit(const Clip& from, const Clip& to);
void pruneVideoTransitions(Project& project);

// Dla Captions i obcych wartości brak typu strumienia multimedialnego.
[[nodiscard]] std::optional<StreamKind> streamKindForTrack(TrackKind track) noexcept;
// Indeks strumienia oznaczonego jako domyślny lub pierwszego pasującego.
[[nodiscard]] std::optional<int> defaultStreamIndex(const Source& source, TrackKind track) noexcept;

// Koniec wyłączny klipu. std::invalid_argument dla złego czasu lub niedodatniego tempa,
// std::overflow_error dla niereprezentowalnego czasu lub ułamka.
[[nodiscard]] TimeUs clipEndUs(const Clip& clip);
// Ten sam koniec z zachowaną częścią ułamkową mikrosekundy.
[[nodiscard]] PreciseTimeUs clipEndTime(const Clip& clip);

// Koniec źródła w obliczeniach tempa dla zakresu indeksowanego. Na zewnętrznej
// granicy uwzględnia długość uzyskaną z różnicy PTS zamiast różnicy czasów I/O.
[[nodiscard]] TimeUs clipRateEndUs(const Clip& clip);

// Maksimum końców klipów i napisów, zwraca 0 dla pustej osi. Zgłasza te same
// wyjątki co clipEndUs oraz std::invalid_argument dla złego zakresu napisu.
[[nodiscard]] TimeUs projectEndUs(const Project& project);
[[nodiscard]] PreciseTimeUs mainTimelineEndTime(const Project& project);
[[nodiscard]] PreciseTimeUs projectEndTime(const Project& project);

} // namespace montaz::core
