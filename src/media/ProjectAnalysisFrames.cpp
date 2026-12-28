#include "media/ProjectAnalysisFrames.h"

#include "render/CpuFrame.h"

#include <QBuffer>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace montaz::media {
namespace {

constexpr core::TimeUs maxDurationUs = 120'000'000;
constexpr std::int64_t maxSamples = 7200;
constexpr std::int64_t maxPixels = 4096LL * 2304;
constexpr auto pixelError = "Analiza obsługuje klatki do 9 437 184 pikseli.";

core::Project isolatedClip(core::Clip clip, const core::Source& source, const core::Profile& profile)
{
    clip.linkId.reset();
    core::Project project;
    project.profile = profile;
    project.sources = {source};
    project.clips.push_back(std::move(clip));
    return project;
}

} // namespace

QSize AnalysisImageGeometry::size(int edge) const
{
    double aspect = (double(width) * sarNum / sarDen) / height;
    if (rotation % 180 != 0) {
        aspect = 1 / aspect;
    }
    if (aspect < 1.0 / 32 || aspect > 32) {
        throw std::runtime_error("Proporcje obrazu wykraczają poza zakres obsługiwany przez analizę.");
    }
    const double widthRatio = std::min(1.0, aspect);
    const double heightRatio = std::min(1.0, 1 / aspect);
    const bool swapAxes = rotation % 180 != 0;
    const double boundedEdge = std::min({double(edge), (swapAxes ? height : width) / widthRatio,
        (swapAxes ? width : height) / heightRatio});
    return {std::max(1, int(std::lround(boundedEdge * widthRatio))),
            std::max(1, int(std::lround(boundedEdge * heightRatio)))};
}

ProjectAnalysisFrames::ProjectAnalysisFrames(const core::Clip& clip, const core::Source& source,
                                             const core::Profile& profile, std::stop_token stop)
    : stop_(stop),
      fps_(profile.fpsNum, profile.fpsDen),
      evaluator_(isolatedClip(clip, source, profile))
{
    const core::PreciseTimeUs start{clip.startUs, clip.startFraction};
    const auto end = core::clipEndTime(clip);
    first = core::frameIndexAtOrAfter(start, fps_);
    pastLast = core::frameIndexAtOrAfter(end, fps_);
    if (source.isStill || clip.freezeFrame || clip.track != core::TrackKind::Video) {
        throw std::invalid_argument("Wybierz ruchome ujęcie wideo na ścieżce V1.");
    }
    if (pastLast <= first) {
        throw std::invalid_argument("Ujęcie nie zawiera żadnej klatki w klatkażu projektu.");
    }
    if (core::PreciseTimeUs{maxDurationUs, {}} < core::subtractPreciseTime(end, start)
        || pastLast - first > maxSamples) {
        throw std::length_error("Analiza obsługuje ujęcia do 2 minut i 7200 klatek projektu.");
    }
    file = checkSourceFile(source.path, source.fileStamp, true);
    if (!file.lease || !file.stamp) {
        throw SourceFileError(file.error.toStdString());
    }
    const auto plan = evaluator_.evaluateFrame(first);
    if (!plan || !plan->video || plan->video->clip.stream.isAttachedPicture) {
        throw std::runtime_error("Brak strumienia ruchomego obrazu do analizy.");
    }
    const auto opened = reader_.openWithDecoder(source.path, plan->video->clip.stream.index, stop, {},
        [](const AVCodecParameters& parameters, AVRational timeBase) {
            if (std::int64_t{parameters.width} * parameters.height > maxPixels) {
                throw std::length_error(pixelError);
            }
            auto decoder = detail::openSoftwareDecoderWithFlags(
                parameters, timeBase, AV_CODEC_FLAG_COPY_OPAQUE, 1);
            decoder->max_pixels = maxPixels;
            return decoder;
        });
    if (!opened) {
        throw std::runtime_error(opened.error);
    }
    if (!clip.reversed) {
        reader_.usePrimaryPreviewIndex();
    }
}

core::TimeUs ProjectAnalysisFrames::timeAt(std::int64_t index) const
{
    return core::frameStartUs(index, fps_);
}

std::optional<AnalysisFrame> ProjectAnalysisFrames::read(std::int64_t index)
{
    auto plan = evaluator_.evaluateFrame(index);
    if (!plan || !plan->video) {
        return {};
    }
    const auto& video = *plan->video;
    auto read = readPlannedVideoFrame(reader_, video.clip, stop_);
    if (!read.frame) {
        return {};
    }
    const auto& frame = *read.frame->image;
    if (frame.width <= 0 || frame.height <= 0 || std::int64_t{frame.width} * frame.height > maxPixels) {
        throw std::length_error(pixelError);
    }
    if (!detail::frameFitsBudget(frame, detail::previewFrameBudgetBytes / 4)) {
        throw std::length_error("Bufor pojedynczej klatki przekracza limit analizy (64 MiB).");
    }
    const auto sar = frame.sample_aspect_ratio;
    const auto& stream = video.clip.stream;
    const auto [num, den] = sar.num > 0 && sar.den > 0 ? sar
        : stream.sarNum > 0 && stream.sarDen > 0 ? AVRational{stream.sarNum, stream.sarDen} : AVRational{1, 1};
    const auto divisor = std::gcd(num, den);
    const int angle = (video.geometry.rotationDegrees % 360 + 360) % 360;
    const int frameAngle = (render::videoFrameRotation(*read.frame) % 360 + 360) % 360;
    if (angle % 90 != 0 || frameAngle % 90 != 0) {
        throw std::runtime_error("Analiza obsługuje obrót z metadanych o wielokrotność 90°.");
    }
    if (angle != frameAngle) {
        throw std::runtime_error("Orientacja klatki różni się od orientacji strumienia używanej w projekcie.");
    }
    const AnalysisImageGeometry geometry{frame.width, frame.height, num / divisor, den / divisor, angle};
    return AnalysisFrame{std::move(*plan), std::move(*read.frame), geometry};
}

QImage analysisImage(const AnalysisFrame& frame, int edge)
{
    const auto size = frame.geometry.size(edge);
    // Ten sam SAR, obrót i konwersja barw co w filmie, w obwiedni samego źródła.
    core::FramePlan plan{frame.plan.timelineUs, frame.plan.profile, frame.plan.video};
    plan.profile.width = size.width();
    plan.profile.height = size.height();
    plan.profile.fit = core::Fit::Contain;
    auto& video = *plan.video;
    video.transform = {};
    video.animatedTransform = false;
    video.stabilization = {};
    video.effects = {};
    video.backgroundRemoval = {};
    video.fitOverride.reset();
    const auto image = render::renderCpuFrame(plan, frame.decoded, false);
    auto rgb = QImage(image.pixels.data(), image.width, image.height, image.stride, QImage::Format_RGB32)
        .convertToFormat(QImage::Format_RGB888);
    if (rgb.isNull()) {
        throw std::runtime_error("Nie można przygotować obrazu do analizy.");
    }
    return rgb;
}

QString analysisPreviewUrl(const QImage& image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
        throw std::runtime_error("Nie można przygotować podglądu analizy.");
    }
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
}

// Porównanie lokalnych średnich barw wykrywa duży skok sceny niezależnie od wzorca.
SceneSignature sceneSignature(const QImage& image)
{
    SceneSignature signature{};
    for (int row = 0; row < 24; ++row) {
        const auto* line = image.constScanLine((2 * row + 1) * image.height() / 48);
        for (int column = 0; column < 36; ++column) {
            const auto* pixel = line + 3 * ((2 * column + 1) * image.width() / 72);
            auto& cell = signature[row / 3 * 12 + column / 3];
            for (int channel = 0; channel < 3; ++channel) {
                cell[channel] += pixel[channel];
            }
        }
    }
    return signature;
}

bool sceneChanged(const SceneSignature& before, const SceneSignature& after)
{
    int difference = 0;
    int changed = 0;
    for (std::size_t i = 0; i < before.size(); ++i) {
        int cell = 0;
        for (int channel = 0; channel < 3; ++channel) {
            cell += std::abs(before[i][channel] - after[i][channel]);
        }
        difference += cell;
        changed += cell > 9 * 3 * 42;
    }
    return changed * 3 >= int(before.size()) * 2 && difference > int(before.size()) * 9 * 3 * 49;
}

} // namespace montaz::media
