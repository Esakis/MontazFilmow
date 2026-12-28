#pragma once

#include "core/Project.h"
#include "export/VideoCodec.h"

#include <stop_token>

namespace montaz::exporting {

enum class ExportMode { Encode, Copy, Omit };
enum class CaptionMode { BurnIn, SeparateSrt, Omit };

[[nodiscard]] bool hasStillClips(const core::Project& project);

struct StreamDecision {
    ExportMode mode = ExportMode::Encode;
    std::string reason;
    [[nodiscard]] bool canCopy() const noexcept { return mode == ExportMode::Copy; }
};

struct ExportPlan {
    StreamDecision video;
    StreamDecision audio;
    bool cancelled = false;
};

class ExportPlanner {
public:
    // Synchroniczna analiza migawki dla MP4, wyłącznie na
    // wątku pracownika. Nie zapisuje plików. Anulowanie unieważnia obie decyzje.
    // Wszystkie napisy wpływają na czas wynikowego MP4, również bez wtopienia.
    // Kopiujący zachowuje wspólny początek A/V, różnicę PTS–DTS i obie
    // granice AAC, w tym pakiet rozruchowy i dopełnienie ostatniej ramki.
    [[nodiscard]] static ExportPlan plan(const core::Project& project,
        CaptionMode captions = CaptionMode::BurnIn, std::stop_token stop = {},
        VideoCodec codec = VideoCodec::H264);
};

} // namespace montaz::exporting
