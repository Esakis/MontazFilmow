#pragma once

#include <cstdint>
#include <memory>

struct AVCodecContext;
struct AVPacket;
struct AVStream;

namespace montaz::exporting {

class OutputTransaction;
class PacketCopier;

// Synchroniczny zapis MP4. Pusta transakcja musi żyć dłużej niż muxer.
// Po dowolnym błędzie należy porzucić przebieg.
class Mp4Muxer {
public:
    explicit Mp4Muxer(OutputTransaction& output);
    // Wariant A/V. Czasy filmu i list edycji są w jednostkach 1/movieTimescale.
    // Pakiety muszą przychodzić we wspólnej kolejności DTS. Do ich porównywania
    // po nagłówku służy compareDts.
    Mp4Muxer(OutputTransaction& output, int movieTimescale, std::int64_t endTick);
    ~Mp4Muxer();

    // Dodaje strumień przed nagłówkiem. Zachowuje wejściową podstawę czasu kodera.
    [[nodiscard]] int addStream(const AVCodecContext& encoder);
    void writeHeader();
    [[nodiscard]] int compareDts(int leftStream, const AVPacket& left,
                                 int rightStream, const AVPacket& right) const;
    // Przelicza PTS, DTS i duration do podstawy strumienia ustalonej po nagłówku.
    // Udany zapis przejmuje zawartość pakietu.
    void writePacket(int streamIndex, AVPacket& packet);
    // Zapisuje trailer i opróżnia AVIO. Potem wywołujący zamyka transakcję do weryfikacji.
    void finish();

private:
    friend class PacketCopier;
    // Dodaje zweryfikowany strumień do kopiowania wraz z konfiguracją kodeka.
    [[nodiscard]] int addCopiedStream(const AVStream& source);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace montaz::exporting
