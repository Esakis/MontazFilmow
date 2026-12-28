#pragma once

#include "core/Project.h"

namespace montaz::render {

struct FrameGeometry {
    // Położenie obwiedni obrazu na płótnie. Początek w lewym górnym rogu.
    // Przy nieparzystej różnicy rozmiarów dodatkowy piksel pasa wypada z prawej lub u dołu.
    int x;
    int y;
    int width;
    int height;
    // Wymiary obrazu przed obrotem, po przeliczeniu SAR i skali.
    double scaledWidth;
    double scaledHeight;
    int rotationDegrees;
    // Współczynniki obrotu, dokładne dla wielokrotności 90°.
    double cosine;
    double sine;
};

// SAR to stosunek szerokości piksela do jego wysokości. Brak SAR (0/1) oznacza 1/1.
// Obrót jest zgodny z ruchem wskazówek zegara. Dla 90° rogi wyniku TL, TR, BR, BL
// odpowiadają rogom źródła BL, TL, TR, BR (TL to lewy górny róg).
// Zgłasza std::invalid_argument dla nieprawidłowych wymiarów lub SAR.
[[nodiscard]] FrameGeometry containGeometry(int sourceWidth, int sourceHeight,
                                            int sarNum, int sarDen, int rotationDegrees,
                                            int canvasWidth, int canvasHeight);

// Wypełnienie płótna może dać ujemne współrzędne obwiedni.
[[nodiscard]] FrameGeometry coverGeometry(int sourceWidth, int sourceHeight,
                                          int sarNum, int sarDen, int rotationDegrees,
                                          int canvasWidth, int canvasHeight);

// Przy snapToPixels = false skala obrazu zachowuje ułamkowe wymiary, także dla ćwierćobrotów.
[[nodiscard]] FrameGeometry frameGeometry(int sourceWidth, int sourceHeight,
                                          int sarNum, int sarDen, int rotationDegrees,
                                          int canvasWidth, int canvasHeight, core::Fit fit,
                                          bool snapToPixels = true);

} // namespace montaz::render
