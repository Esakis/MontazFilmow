#pragma once

#include "core/Evaluate.h"
#include "media/SourceFile.h"
#include "media/VideoReader.h"

#include <QImage>

#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace montaz::media {

struct AnalysisImageGeometry {
    int width;
    int height;
    int sarNum;
    int sarDen;
    int rotation;
    bool operator==(const AnalysisImageGeometry&) const = default;
    [[nodiscard]] QSize size(int edge) const;
};

struct AnalysisFrame {
    core::FramePlan plan;
    VideoFrame decoded;
    AnalysisImageGeometry geometry;
};

// Dokładny odczyt oryginału według klatek projektu, używany przez R19 i R20.
class ProjectAnalysisFrames {
public:
    ProjectAnalysisFrames(const core::Clip& clip, const core::Source& source,
                          const core::Profile& profile, std::stop_token stop);

    [[nodiscard]] core::TimeUs timeAt(std::int64_t index) const;
    [[nodiscard]] std::optional<AnalysisFrame> read(std::int64_t index);

    std::int64_t first = 0;
    std::int64_t pastLast = 0;
    SourceFile file;

private:
    std::stop_token stop_;
    core::Rate fps_;
    core::ProjectEvaluator evaluator_;
    VideoReader reader_{true};
};

[[nodiscard]] QImage analysisImage(const AnalysisFrame& frame, int edge);
[[nodiscard]] QString analysisPreviewUrl(const QImage& image);
using SceneSignature = std::array<std::array<int, 3>, 12 * 8>;
[[nodiscard]] SceneSignature sceneSignature(const QImage& image);
[[nodiscard]] bool sceneChanged(const SceneSignature& before, const SceneSignature& after);

// Token przerywa również odczyt FFmpeg podczas przekroczenia limitu pracy.
template<typename Work>
auto withAnalysisDeadline(std::stop_token stop, Work work)
{
    using Result = decltype(work(stop));
    if (stop.stop_requested()) {
        return Result{};
    }
    std::stop_source interrupt;
    const std::stop_callback forward(stop, [&] { interrupt.request_stop(); });
    std::mutex mutex;
    std::condition_variable_any wake;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes{3};
    const std::jthread timer([&](std::stop_token finished) {
        std::unique_lock lock(mutex);
        wake.wait_until(lock, finished, deadline, [] { return false; });
        if (!finished.stop_requested()) {
            interrupt.request_stop();
        }
    });
    const auto timedOut = [&] {
        return !stop.stop_requested()
            && (interrupt.stop_requested() || std::chrono::steady_clock::now() >= deadline);
    };
    try {
        auto result = work(interrupt.get_token());
        if (!timedOut()) {
            return result;
        }
    } catch (const std::exception&) {
        if (!timedOut()) {
            throw;
        }
    }
    throw std::runtime_error("Analiza przekroczyła 3 minuty. Wybierz krótsze ujęcie.");
}

} // namespace montaz::media
