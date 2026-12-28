#pragma once

#include "media/VideoReader.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct AVFrame;

namespace montaz::core { struct FramePlan; struct PlannedClip; }

namespace montaz::render {

struct CpuFrame {
    int width = 0;
    int height = 0;
    int stride = 0; // Bajty na wiersz, dodatni; obecnie width * 4.
    // Własny bufor, od górnego wiersza. Piksel ma cztery 8-bitowe składowe B, G, R, A.
    // Wynik jest nieprzezroczysty; czarne tło to {0, 0, 0, 255}.
    std::vector<std::uint8_t> pixels;
    const char* backgroundWarning = nullptr; // Statyczny komunikat UTF-8 dla podglądu.
};

// Render do podanych wymiarów z dopasowaniem contain. Jawny obrót zastępuje
// macierz orientacji klatki. Bez jawnego obrotu źródłem jest macierz klatki lub 0°.
// Źródłowe wiersze są odczytywane według linesize klatki, także dla wartości ujemnych.
// Zakres i macierz pochodzą z metadanych. Domyślnie RGB i YUVJ mają pełny zakres.
// Dla pozostałego YUV domyślny zakres jest ograniczony, z macierzą BT.601 w SD i BT.709 w HD.
// Błędy argumentów i FFmpeg są zgłaszane wyjątkami z komunikatem UTF-8.
[[nodiscard]] CpuFrame renderCpuFrame(const AVFrame& frame, int width, int height,
                                      std::optional<int> rotationDegrees = std::nullopt);
[[nodiscard]] int videoFrameRotation(const media::VideoFrame& frame);
[[nodiscard]] CpuFrame renderCpuFrame(const media::VideoFrame& frame, int width, int height);

// Wywołujący dostarcza klatkę wybraną dla plan.video->clip.sourceUs. Przy luce
// można pominąć argument frame. Dla obrazu rozmiar i SAR bierze z dekodera,
// z zapasowym SAR ze strumienia planu. Metadane strumienia uzupełniają też brakującą
// macierz i zakres. Obrót stosuje raz, według geometrii planu.
// Filtry obrazu pochodzą z planu i działają przed kompozycją z tłem.
// Napisy są nakładane na końcu. Tryby eksportu bez wtopienia mogą je wyłączyć.
// Tryb dopasowania pochodzi z profilu w planie.
[[nodiscard]] CpuFrame renderCpuFrame(const core::FramePlan& plan, const AVFrame* frame = nullptr);
[[nodiscard]] CpuFrame renderCpuFrame(const core::FramePlan& plan, const media::VideoFrame& frame);
[[nodiscard]] CpuFrame renderCpuFrame(const core::FramePlan& plan, const AVFrame* frame, bool drawCaptions);
[[nodiscard]] CpuFrame renderCpuFrame(const core::FramePlan& plan, const media::VideoFrame& frame, bool drawCaptions);

// Odczyt warstw następuje kolejno, aby zwolnić klatkę przed następnym odczytem.
// Indeksy 0 i 1 odpowiadają V2 i V3, a następny indeks wejściu przejścia V1.
using VideoLayerReader = std::function<std::shared_ptr<const AVFrame>(const core::PlannedClip&, std::size_t)>;
[[nodiscard]] CpuFrame compositeCpuFrame(const core::FramePlan& plan, const AVFrame* base,
                                         bool drawCaptions, const VideoLayerReader& readLayer);

// Zachowuje tożsamość zdekodowanych klatek potrzebną do stabilizacji.
using DecodedVideoLayerReader = std::function<std::optional<media::VideoFrame>(const core::PlannedClip&, std::size_t)>;
[[nodiscard]] CpuFrame compositeDecodedCpuFrame(const core::FramePlan& plan, const media::VideoFrame* base,
                                               bool drawCaptions, const DecodedVideoLayerReader& readLayer);

} // namespace montaz::render
