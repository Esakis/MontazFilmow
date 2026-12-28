#pragma once

#include "core/FrameRange.h"
#include "core/Time.h"
#include "media/AvSupport.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace montaz::core {
struct FrameRange;
struct PlannedClip;
struct ProjectFrameSample;
}

namespace montaz::media {

struct FrameIndexResult;

namespace detail {
class SeekIndex;
inline constexpr std::size_t previewFrameBudgetBytes = 256ULL * 1024 * 1024;
[[nodiscard]] std::size_t frameStorageBytes(const AVFrame& image) noexcept;
[[nodiscard]] bool frameFitsBudget(const AVFrame& image, std::size_t remainingBytes) noexcept;
}

struct VideoFrame {
    // Bufory w formacie dekodera. Domyślny czytnik zwraca bufory CPU. Obraz można zachować po next() i close().
    // Bufory obrazu należy traktować jako dane tylko do odczytu.
    std::shared_ptr<const AVFrame> image;
    int streamIndex = -1;
    std::uint64_t presentationIndex = 0; // Od zera, w kolejności prezentacji całego strumienia.
    AVRational timeBase{0, 1};
    std::optional<std::int64_t> pts;             // Oryginalny AVFrame::pts.
    std::optional<std::int64_t> presentationPts; // best_effort_timestamp, zapasowo pole pts.
    std::optional<std::int64_t> duration;        // W jednostkach timeBase.
    bool keyFrame = false;
    int rotationDegrees = 0; // Zgodnie z ruchem wskazówek zegara, do zastosowania przez odbiorcę.

    std::int64_t ptsOriginUs = 0; // Wspólny początek źródła z Probe, w µs.
    // Czas w µs względem wspólnego początku źródła. Gdy początek strumienia
    // jest znany, do Stream::startUs dodaje floor((presentationPts - start_time)
    // * timeBase * 1 000 000), gdzie start_time jest w jednostkach timeBase.
    // Bez start_time używa floor(presentationPts * timeBase * 1 000 000) - ptsOriginUs.
    // Czas może być ujemny. Brak obu znaczników PTS pozostawia pole bez wartości.
    std::optional<std::int64_t> presentationUs;
};

struct VideoOpenResult {
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return error.empty(); }
};

enum class VideoReadStatus {
    Frame,
    EndOfStream,
    NoData, // Przejściowy brak danych wejściowych. Można ponowić next().
    Error,
    BeforeFirstFrame, // Tylko seekForPreview(): czas przed pierwszym obrazem.
    Cancelled,        // Przerwanie odczytu w wariancie przerywalnym.
};

struct VideoReadResult {
    VideoReadStatus status;
    std::optional<VideoFrame> frame; // Obecna dla statusu Frame.
    std::string error;              // Komunikat UTF-8 dla statusu Error.
};

struct PreviousFrames {
    std::size_t maxFrames;
    std::size_t maxBytes;
    std::vector<VideoFrame> frames;
};

// Skrócony rozbieg jest dostępny dla skoków podglądu D3D11VA od zweryfikowanego IDR.
enum class SeekPreroll { Full, SkipNonReference };

// Synchroniczny czytnik. open(), next(), seek(), close() i zniszczenie należą do jednego
// wątku pracownika. Zwrócony obraz ma własne odwołanie do buforów FFmpeg.
class VideoReader {
public:
    VideoReader();
    // Tryb dla renderu sekwencyjnego. Zachowuje ostatni wybrany obraz
    // dla powtórzonych celów i kontynuuje dekodowanie przy większych krokach.
    explicit VideoReader(bool sequentialTimeline);
    ~VideoReader();

    VideoReader(const VideoReader&) = delete;
    VideoReader& operator=(const VideoReader&) = delete;

    // Zastępuje poprzednie wejście. Po nieudanym otwarciu czytnik jest zamknięty.
    // Brak indeksu wybiera domyślny ruchomy obraz według reguł Probe.
    [[nodiscard]] VideoOpenResult open(const std::filesystem::path& path,
                                       std::optional<int> streamIndex = std::nullopt);
    // shutdown przerywa również wejście FFmpeg. request przerywa samo otwieranie.
    [[nodiscard]] VideoOpenResult openInterruptibly(const std::filesystem::path& path,
        std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request = {},
        bool parallelPreview = false);
    [[nodiscard]] VideoOpenResult openInterruptibly(const std::filesystem::path& path,
        std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
        bool parallelPreview, bool shareDelete);
    // Fabryka dekodera głównego musi zachować flagę AV_CODEC_FLAG_COPY_OPAQUE. Skan indeksu nadal korzysta z dekodera CPU.
    using DecoderFactory = std::function<AvDecoder(const AVCodecParameters&, AVRational)>;
    [[nodiscard]] VideoOpenResult openWithDecoder(const std::filesystem::path& path,
        std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
        DecoderFactory factory, bool shareDelete = false);
    // Odtwarzanie GPU uzupełnia indeks na tym samym dekoderze i zachowuje
    // dwie końcowe klatki prefiksu, w tym wyprzedzający PTS.
    void usePrimaryPreviewIndex() noexcept;
    // EOF i błąd dekodowania są trwałe do udanego seek(), close() lub open().
    [[nodiscard]] VideoReadResult next();
    // Granica końcowa po potwierdzonym EOF odczytu sekwencyjnego.
    [[nodiscard]] std::optional<core::SourceFrameEnd> sequentialEnd(const VideoFrame& last) const;
    // Wybiera ostatnią klatkę o presentationUs <= timeUs, także przy powtórzonym PTS.
    // Czas jest w µs względem wspólnego początku A/V, jak w VideoFrame.
    // Po wyniku Frame, next() zwraca następną klatkę w kolejności prezentacji.
    // Przed pierwszym PTS zwraca Error i zachowuje pozycję odczytu.
    // Od znanego końca ostatniej klatki zwraca EndOfStream i ustawia czytnik na EOF.
    // Jeśli granicy końcowej nie da się ustalić, czas większy od ostatniego
    // presentationUs zwraca Error i zachowuje pozycję odczytu.
    // Indeks jest uzupełniany na żądanie podczas seek(). Po NoData można ponowić seek().
    [[nodiscard]] VideoReadResult seek(std::int64_t timeUs);
    // Anuluje między porcjami dekodowania, zachowując postęp indeksowania.
    [[nodiscard]] VideoReadResult seekForPreview(std::int64_t timeUs, std::stop_token request);
    [[nodiscard]] VideoReadResult seekAtBoundary(core::PreciseTimeUs time, bool before,
                                                  std::stop_token request);
    // Pozycja miniatury według PTS, bez budowania indeksu od początku pliku.
    // Zwrócony presentationIndex jest lokalny dla przebiegu od klatki kluczowej.
    [[nodiscard]] VideoReadResult seekThumbnail(core::PreciseTimeUs time,
        std::stop_token request = {}, bool before = false);
    // Ograniczony skok według PTS z zachowaniem pierwszej klatki po celu dla next().
    [[nodiscard]] VideoReadResult seekForSequentialRead(core::PreciseTimeUs time, std::stop_token request);
    [[nodiscard]] core::PreciseTimeUs indexedPresentationTime(std::int64_t pts, std::int64_t timeUs) const;
    // Odczyt dokładnego obrazu w kolejności prezentacji, również przy równych PTS.
    // Po sukcesie next() kontynuuje od następnego obrazu.
    // previous opcjonalnie dostaje zweryfikowanych poprzedników z tego samego przebiegu.
    [[nodiscard]] VideoReadResult seekByIndex(std::uint64_t index, std::stop_token request = {},
        PreviousFrames* previous = nullptr, SeekPreroll preroll = SeekPreroll::Full);
    // Mała porcja pracy dla wątku właściciela, z tym samym indeksem co seek.
    [[nodiscard]] VideoReadStatus extendIndex(std::size_t maxFrames, std::stop_token request = {});
    // Jednorazowy pełny skan od początku, przed innymi zapytaniami indeksu.
    [[nodiscard]] VideoOpenResult verifyPresentationIndex(std::stop_token request);
    [[nodiscard]] std::optional<std::int64_t> indexedFrameCount() const noexcept;
    [[nodiscard]] std::optional<std::int64_t> indexedEndUs() const noexcept;
    // Synchroniczna wersja zapytania T17. Uzupełnia indeks do następnej
    // klatki lub EOF, korzystając z tej samej granicy co FrameIndex.
    [[nodiscard]] FrameIndexResult boundaryAfter(std::uint64_t index, std::stop_token request = {});
    // Pozycja w µs od I. Ogranicza wybór do indeksów I…O, także przy powtórzonym PTS.
    [[nodiscard]] VideoReadResult seekInRange(const core::FrameRange& range,
                                              std::int64_t offsetUs, std::stop_token request = {});
    // Przesunięcie projektu od floor(początek klipu), przy jednostkowym tempie.
    [[nodiscard]] VideoReadResult seekInRangeOnTimeline(const core::FrameRange& range,
        std::int64_t offsetUs, core::Submicrosecond startFraction, std::stop_token request = {});
    void close() noexcept;

private:
    [[nodiscard]] VideoReadResult seekLocal(core::PreciseTimeUs time, std::stop_token request,
                                             bool before, bool preserveNext);
    friend class FrameIndex;
    friend VideoReadResult readPlannedVideoFrame(VideoReader&, const core::PlannedClip&, std::stop_token,
                                                 SeekPreroll);
    [[nodiscard]] VideoReadResult seekInRangeImpl(const core::FrameRange& range,
        std::int64_t offsetUs, core::Submicrosecond startFraction, const core::ProjectFrameSample* sample,
        std::stop_token request, const core::PreciseTimeUs* exactOffset = nullptr, bool before = false,
        SeekPreroll preroll = SeekPreroll::Full);
    [[nodiscard]] VideoReadStatus scanIndex(std::size_t maxFrames, std::stop_token request,
                                            bool usePrimary = false, VideoFrame* decoded = nullptr,
                                            bool verify = false);
    [[nodiscard]] const detail::SeekIndex& indexData() const noexcept;
    [[nodiscard]] VideoReadResult readIndexed(std::uint64_t index, std::stop_token request,
        bool preview, PreviousFrames* previous = nullptr, SeekPreroll preroll = SeekPreroll::Full);
    [[nodiscard]] VideoReadResult seekImpl(std::int64_t timeUs, std::stop_token request,
        bool preview, const core::PlannedClip* clip = nullptr,
        const core::PreciseTimeUs* exact = nullptr, bool before = false,
        SeekPreroll preroll = SeekPreroll::Full);
    [[nodiscard]] VideoOpenResult openImpl(const std::filesystem::path& path,
        std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
        bool parallelPreview, bool shareDelete, DecoderFactory factory);
    struct State;
    struct SeekState;
    std::unique_ptr<State> state_;
    std::unique_ptr<SeekState> seek_;
    bool sequentialTimeline_ = false;
};

// Wspólne reguły podglądu i eksportu. Dostępność sprawdza się przed otwarciem.
void checkPlannedVideoSource(const core::PlannedClip& clip);
// Zwraca obraz, anulowanie lub lukę (BeforeFirstFrame / EndOfStream).
// Pozostałe stany zgłasza wyjątkiem z komunikatem UTF-8.
[[nodiscard]] VideoReadResult readPlannedVideoFrame(VideoReader& reader,
    const core::PlannedClip& clip, std::stop_token request = {}, SeekPreroll preroll = SeekPreroll::Full);

} // namespace montaz::media
