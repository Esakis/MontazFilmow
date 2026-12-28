#pragma once

#include "media/VideoReader.h"

namespace montaz::media {

struct FrameSeekPoint {
    std::uint64_t presentationIndex;
    std::int64_t timestamp; // DTS pakietu, zapasowo PTS, w podstawie czasu strumienia.
    std::int64_t bytePosition; // -1, jeżeli demukser nie podał pozycji.
    std::optional<std::int64_t> packetPts;
};

struct FrameIndexEntry {
    std::uint64_t presentationIndex;
    int streamIndex;
    AVRational timeBase;
    std::optional<std::int64_t> pts;
    std::optional<std::int64_t> bestEffortTimestamp;
    std::optional<std::int64_t> presentationUs; // Wspólna oś źródła A/V.
    std::optional<std::int64_t> duration; // W jednostkach timeBase.
    bool keyFrame;
    // Brak kotwicy oznacza dekodowanie od początku.
    std::optional<FrameSeekPoint> seekPoint;
};

struct FrameBoundary {
    std::int64_t pts; // Znacznik użyty do prezentacji. Patrz też oryginalny PTS w rekordzie.
    AVRational timeBase;
    std::int64_t timeUs;
    std::optional<FrameIndexEntry> nextFrame; // Puste dla końca ostatniej klatki.
};

enum class FrameIndexMode { Background, OnDemand };

struct FrameIndexProgress {
    VideoReadStatus status = VideoReadStatus::NoData;
    std::uint64_t indexedFrames = 0;
    std::optional<std::uint64_t> totalFrames; // Znane po rzeczywistym EOF.
    std::string error;
};

struct FrameIndexTag {
    std::uint64_t revision = 0;
    std::uint64_t generation = 0;
};

struct FrameIndexResult {
    std::uint64_t requestId;
    FrameIndexTag tag;
    VideoReadStatus status;
    std::optional<FrameIndexEntry> entry;
    std::optional<FrameBoundary> boundary;
    std::optional<VideoFrame> frame;
    std::string error;
};

// Indeks jednego źródła. Metody klienta nie otwierają pliku ani nie dekodują.
// Background skanuje do EOF, OnDemand czeka na żądania i uzupełnia ich sąsiedztwo.
// Indeks przechowuje metadane. Pracownik publikuje najwyżej jeden gotowy wynik.
// Wywołania klienta należą do jednego wątku. Odczyt gotowych danych przez takeResult().
class FrameIndex {
public:
    explicit FrameIndex(std::filesystem::path path, std::optional<int> streamIndex = std::nullopt,
                        FrameIndexMode mode = FrameIndexMode::Background);
    ~FrameIndex();

    FrameIndex(const FrameIndex&) = delete;
    FrameIndex& operator=(const FrameIndex&) = delete;

    // Najnowsze żądanie zastępuje poprzednie. Zwrócony identyfikator pozwala
    // przypisać wynik do żądania. Kroki należy zlecać po odebraniu poprzedniego wyniku.
    std::uint64_t at(std::uint64_t index, FrameIndexTag tag = {});
    std::uint64_t previous(std::uint64_t index, FrameIndexTag tag = {});
    std::uint64_t next(std::uint64_t index, FrameIndexTag tag = {});
    // Przy równych czasach wybiera ostatni obraz. Przed początkiem zwraca
    // BeforeFirstFrame, od ustalonego końca zwraca EndOfStream.
    std::uint64_t frameAt(std::int64_t timeUs, FrameIndexTag tag = {});
    // Granica końcowa bez wiarygodnego znacznika czasu zwraca Error.
    std::uint64_t boundaryAfter(std::uint64_t index, FrameIndexTag tag = {});
    std::uint64_t readFrame(std::uint64_t index, FrameIndexTag tag = {});
    [[nodiscard]] FrameIndexProgress progress() const;
    [[nodiscard]] std::optional<FrameIndexResult> takeResult();
    // Przerywa żądanie i skan. Po cancel() nowe zlecenia zwracają Cancelled.
    void cancel();
    // Przerywa i dołącza pracownika. Wywoływane również przez destruktor.
    void shutdown();

private:
    enum class Query { At, Previous, Next, Time, Boundary, Image };
    struct State;
    std::uint64_t submit(Query query, std::uint64_t index, std::int64_t timeUs, FrameIndexTag tag);
    static void run(State& state, std::stop_token stop);
    std::unique_ptr<State> state_;
};

} // namespace montaz::media
