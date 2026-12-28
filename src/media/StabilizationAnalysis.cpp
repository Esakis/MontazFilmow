#include "media/StabilizationAnalysis.h"

#include "core/Trim.h"
#include "media/SourceFile.h"
#include "media/VideoReader.h"

extern "C" {
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <new>

namespace montaz::media {
namespace {

constexpr int analysisEdge = 320;
constexpr int maxBlockSearch = 9;

struct Motion {
    double x = 0;
    double y = 0;
};

struct GrayImage {
    int width;
    int height;
    std::vector<std::uint8_t> pixels;

    GrayImage(int w, int h) : width(w), height(h), pixels(std::size_t(w) * h) {}

    int pixel(int x, int y) const { return pixels[std::size_t(y) * width + x]; }
};

GrayImage shrink(const GrayImage& image)
{
    GrayImage half(image.width / 2, image.height / 2);
    for (int y = 0; y < half.height; ++y) {
        for (int x = 0; x < half.width; ++x) {
            half.pixels[std::size_t(y) * half.width + x] = static_cast<std::uint8_t>(
                (image.pixel(2 * x, 2 * y) + image.pixel(2 * x + 1, 2 * y)
                 + image.pixel(2 * x, 2 * y + 1) + image.pixel(2 * x + 1, 2 * y + 1) + 2) / 4);
        }
    }
    return half;
}

int blockError(const GrayImage& before, const GrayImage& after,
    int x, int y, int dx, int dy, int radius)
{
    int cost = 0;
    for (int row = -radius; row <= radius; ++row) {
        for (int col = -radius; col <= radius; ++col) {
            cost += std::abs(before.pixel(x + col, y + row) - after.pixel(x + col + dx, y + row + dy));
        }
    }
    return cost;
}

// Dopasowanie zgrubne na piramidzie, potem doprecyzowanie i interpolacja podpikselowa.
std::optional<Motion> matchBlock(const GrayImage& before, const GrayImage& after,
    const GrayImage& smallBefore, const GrayImage& smallAfter, int x, int y, int search)
{
    int variation = 0;
    for (int row = -4; row <= 4; ++row) {
        for (int col = -4; col <= 4; ++col) {
            const int value = before.pixel(x + col, y + row);
            variation += std::abs(value - before.pixel(x + col + 1, y + row))
                + std::abs(value - before.pixel(x + col, y + row + 1));
        }
    }
    if (variation < 650) {
        return {};
    }

    constexpr int side = 2 * maxBlockSearch + 1;
    std::array<int, side * side> costs;
    const auto offset = [search](int dx, int dy) { return (dy + search) * side + dx + search; };
    int coarseX = 0;
    int coarseY = 0;
    int best = std::numeric_limits<int>::max();
    for (int dy = -search; dy <= search; ++dy) {
        for (int dx = -search; dx <= search; ++dx) {
            const int cost = blockError(smallBefore, smallAfter, x / 2, y / 2, dx, dy, 3);
            costs[offset(dx, dy)] = cost;
            if (cost < best) {
                best = cost;
                coarseX = dx;
                coarseY = dy;
            }
        }
    }
    for (int dy = -search; dy <= search; ++dy) {
        for (int dx = -search; dx <= search; ++dx) {
            if (std::max(std::abs(dx - coarseX), std::abs(dy - coarseY)) > 2
                && costs[offset(dx, dy)] <= best + std::max(49, best / 5)) {
                return {};
            }
        }
    }

    const auto fineCost = [&](int dx, int dy) {
        return blockError(before, after, x, y, dx, dy, 5);
    };
    int fineX = 0;
    int fineY = 0;
    best = std::numeric_limits<int>::max();
    for (int dy = 2 * coarseY - 2; dy <= 2 * coarseY + 2; ++dy) {
        for (int dx = 2 * coarseX - 2; dx <= 2 * coarseX + 2; ++dx) {
            if (const int cost = fineCost(dx, dy); cost < best) {
                best = cost;
                fineX = dx;
                fineY = dy;
            }
        }
    }
    if (best > 121 * 24) {
        return {};
    }
    const auto fraction = [best](int left, int right) {
        const int curvature = left + right - 2 * best;
        return curvature > 0 ? std::clamp(0.5 * (left - right) / curvature, -0.5, 0.5) : 0.0;
    };
    return Motion{fineX + fraction(fineCost(fineX - 1, fineY), fineCost(fineX + 1, fineY)),
                  fineY + fraction(fineCost(fineX, fineY - 1), fineCost(fineX, fineY + 1))};
}

std::optional<Motion> estimateMotion(const GrayImage& before, const GrayImage& after,
    std::stop_token stop)
{
    const int search = std::min(maxBlockSearch, (std::min(after.width, after.height) - 22) / 4);
    const int margin = 2 * search + 8;
    if (before.width != after.width || before.height != after.height
        || search < 2) {
        return {};
    }
    const auto smallBefore = shrink(before);
    const auto smallAfter = shrink(after);
    std::array<Motion, 24> candidates;
    std::size_t count = 0;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 6; ++col) {
            if (stop.stop_requested()) {
                return {};
            }
            const auto vector = matchBlock(before, after, smallBefore, smallAfter,
                margin + col * (after.width - 1 - 2 * margin) / 5,
                margin + row * (after.height - 1 - 2 * margin) / 3, search);
            if (vector) {
                candidates[count++] = *vector;
            }
        }
    }

    // Po cięciu i w ujęciach bez wiarygodnego ruchu siatka traci zgodność.
    // W obu sytuacjach przerywamy trajektorię i nie przenosimy korekcji przez granicę.
    const auto vectors = std::span(candidates).first(count);
    const auto inlier = [](Motion a, Motion b) {
        return std::abs(a.x - b.x) <= 1.5 && std::abs(a.y - b.y) <= 1.5;
    };
    Motion center;
    std::ptrdiff_t best = 0;
    for (const auto vector : vectors) {
        const auto agrees = std::ranges::count_if(vectors, [&](Motion v) { return inlier(vector, v); });
        if (agrees > best) {
            best = agrees;
            center = vector;
        }
    }
    if (best < 5 || 3 * static_cast<std::size_t>(best) < 2 * count) {
        return {};
    }
    Motion mean;
    for (const auto vector : vectors) {
        if (inlier(center, vector)) {
            mean.x += vector.x;
            mean.y += vector.y;
        }
    }
    mean.x /= best;
    mean.y /= best;
    const int dx = static_cast<int>(std::lround(mean.x));
    const int dy = static_cast<int>(std::lround(mean.y));
    int totalError = 0;
    int comparisons = 0;
    for (int y = margin; y < after.height - margin; y += 4) {
        for (int x = margin; x < after.width - margin; x += 4) {
            totalError += std::abs(before.pixel(x, y) - after.pixel(x + dx, y + dy));
            ++comparisons;
        }
    }
    // Odrzuć cięcie także wtedy, gdy przypadkowe dopasowania w części siatki są zgodne.
    if (totalError > 30 * comparisons) {
        return {};
    }
    return Motion{mean.x / after.width, mean.y / after.height};
}

struct TrajectoryPoint {
    Motion position;
    bool startsRun = false;
};

bool smoothRun(std::span<const TrajectoryPoint> path, std::span<core::StabilizationSample> samples,
    double strength, std::stop_token stop)
{
    if (path.size() < 3) {
        return false;
    }
    constexpr double radiusUs = 450'000.0;
    constexpr double maxOffset = (1 - 1 / core::maxStabilizationZoom) * 0.5;
    double largest = 0;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (stop.stop_requested()) {
            return false;
        }
        // Lokalna regresja liniowa zachowuje stałą prędkość panoramy także przy brzegach.
        // Drugie ograniczenie chroni pracę przy bardzo gęstych lub powtarzanych PTS.
        double weight = 0, t1 = 0, t2 = 0;
        Motion p0, p1;
        for (std::size_t j = i > 64 ? i - 64 : 0; j < std::min(path.size(), i + 65); ++j) {
            const double t = (double(samples[j].timeUs) - double(samples[i].timeUs)) / radiusUs;
            const double w = std::max(0.0, 1 - std::abs(t));
            const auto position = path[j].position;
            weight += w;
            t1 += w * t;
            t2 += w * t * t;
            p0.x += w * position.x;
            p0.y += w * position.y;
            p1.x += w * t * position.x;
            p1.y += w * t * position.y;
        }
        const double determinant = weight * t2 - t1 * t1;
        const auto offset = [&](double sum, double moment, double position) {
            const double fitted = determinant > 1e-10
                ? (t2 * sum - t1 * moment) / determinant : sum / weight;
            return (fitted - position) * strength;
        };
        auto& sample = samples[i];
        sample.x = offset(p0.x, p1.x, path[i].position.x);
        sample.y = offset(p0.y, p1.y, path[i].position.y);
        largest = std::max({largest, std::abs(sample.x), std::abs(sample.y)});
    }
    // Wspólne powiększenie przebiegu eliminuje pulsowanie kadru.
    // Przy dużym ruchu skalujemy całą korekcję, by zachować jej ciągłość.
    const double factor = largest > maxOffset ? maxOffset / largest : 1;
    const double zoom = std::min(core::maxStabilizationZoom, 1 / (1 - 2 * largest * factor));
    for (auto& sample : samples) {
        sample.x *= factor;
        sample.y *= factor;
        sample.zoom = zoom;
    }
    return largest > 1e-6;
}

GrayImage grayscale(SwsContext& scaler, const AVFrame& frame)
{
    const int edge = std::max(frame.width, frame.height);
    if (frame.width <= 0 || frame.height <= 0) {
        throw std::runtime_error("Nieprawidłowy rozmiar klatki do analizy ruchu.");
    }
    const auto dimension = [edge](int pixels) {
        return static_cast<int>(std::max<std::int64_t>(1, std::int64_t{pixels} * std::min(edge, analysisEdge) / edge));
    };
    auto scaled = makeFrame();
    scaled->format = AV_PIX_FMT_GRAY8;
    scaled->width = dimension(frame.width);
    scaled->height = dimension(frame.height);
    scaled->colorspace = frame.colorspace;
    scaled->color_range = AVCOL_RANGE_JPEG;
    scaled->color_primaries = frame.color_primaries;
    scaled->color_trc = frame.color_trc;
    const int result = sws_scale_frame(&scaler, scaled.get(), &frame);
    if (result < 0) {
        throw std::runtime_error(avError("Zmniejszanie obrazu do analizy ruchu", result));
    }
    GrayImage image(scaled->width, scaled->height);
    for (int row = 0; row < image.height; ++row) {
        std::copy_n(scaled->data[0] + std::ptrdiff_t(row) * scaled->linesize[0], image.width,
                    image.pixels.data() + std::size_t(row) * image.width);
    }
    return image;
}

} // namespace

StabilizationResult analyzeStabilization(const core::Clip& clip, const core::Source& source,
    double strength, std::stop_token stop, const std::function<void(int)>& progress)
{
    if (stop.stop_requested()) {
        return {};
    }
    const auto stream = std::ranges::find(source.streams, clip.streamIndex, &core::Stream::index);
    if (source.isStill || clip.freezeFrame || clip.track != core::TrackKind::Video
        || stream == source.streams.end() || !(strength > 0 && strength <= 1)) {
        throw std::invalid_argument("Wybierz ujęcie filmowe i podaj siłę stabilizacji większą od zera.");
    }
    auto file = checkSourceFile(source.path, source.fileStamp, true);
    if (!file.lease || !file.stamp) {
        throw SourceFileError(file.error.toStdString());
    }
    const auto timing = core::trimTimingForRate(clip, source, *stream);
    auto curve = std::make_shared<core::StabilizationCurve>();
    curve->stamp = *file.stamp;
    curve->streamIndex = stream->index;
    curve->sourceIn = timing.sourceIn;
    curve->sourceOut = timing.sourceOut;
    curve->strength = strength;

    VideoReader reader;
    const auto opened = reader.openInterruptibly(source.path, stream->index, stop);
    if (stop.stop_requested()) {
        return {};
    }
    if (!opened) {
        throw std::runtime_error(opened.error);
    }
    auto read = clip.frameRange && timing.sourceIn == timing.frameIn
        ? reader.seekByIndex(clip.frameRange->in.presentationIndex, stop)
        : reader.seekAtBoundary(timing.sourceIn, false, stop);
    if (read.status == VideoReadStatus::BeforeFirstFrame) {
        read = reader.seekByIndex(clip.frameRange ? clip.frameRange->in.presentationIndex : 0, stop);
    } else if (read.frame && clip.frameRange) {
        const auto first = clip.frameRange->in.presentationIndex;
        const auto last = clip.frameRange->out.presentationIndex;
        const auto index = read.frame->presentationIndex;
        if (index < first || index > last) {
            read.frame.reset();
            read = reader.seekByIndex(std::clamp(index, first, last), stop);
        }
    }
    if (stop.stop_requested()) {
        return {};
    }
    const std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scaler(sws_alloc_context(), sws_freeContext);
    if (!scaler) {
        throw std::bad_alloc();
    }
    scaler->scaler = SWS_SCALE_BILINEAR;
    std::optional<GrayImage> previous;
    std::vector<TrajectoryPoint> trajectory;
    int reported = 0;
    while (!stop.stop_requested() && read.status == VideoReadStatus::Frame) {
        const auto& frame = *read.frame;
        if (!frame.presentationPts || !frame.presentationUs) {
            throw std::runtime_error("Brakuje czasu prezentacji klatki potrzebnego do stabilizacji.");
        }
        if (clip.frameRange && frame.presentationIndex > clip.frameRange->out.presentationIndex) {
            break;
        }
        const auto time = clip.frameRange
            ? core::addTimestampSpan(timing.frameIn, *clip.frameRange->in.presentationPts,
                *frame.presentationPts, clip.frameRange->timeBaseNum, clip.frameRange->timeBaseDen)
            : reader.indexedPresentationTime(*frame.presentationPts, *frame.presentationUs);
        if (!(time < timing.sourceOut)) {
            break;
        }
        if (curve->samples.size() >= core::maxStabilizationFrames) {
            throw std::length_error("Ujęcie przekracza limit 100 000 klatek analizy. Podziel je na krótsze fragmenty.");
        }
        if (curve->samples.empty()) {
            curve->firstIndex = frame.presentationIndex;
        } else if (frame.presentationIndex != curve->firstIndex + curve->samples.size()) {
            throw std::runtime_error("Czytnik pominął klatkę podczas analizy ruchu.");
        } else if (*frame.presentationUs < curve->samples.back().timeUs) {
            throw std::runtime_error("Znaczniki czasu klatek są nieuporządkowane. Wybierz inny zakres ujęcia.");
        }
        std::optional<GrayImage> current;
        if (frame.image && !(frame.image->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))
            && !frame.image->decode_error_flags) {
            current = grayscale(*scaler, *frame.image);
        }
        const auto motion = previous && current ? estimateMotion(*previous, *current, stop) : std::nullopt;
        Motion position;
        if (motion) {
            position = {trajectory.back().position.x + motion->x, trajectory.back().position.y + motion->y};
        }
        trajectory.push_back({position, !motion});
        previous = std::move(current);
        curve->samples.push_back({*frame.presentationUs});
        const auto fraction = (double(time.wholeUs) - double(timing.sourceIn.wholeUs))
            / std::max(1.0, double(timing.sourceOut.wholeUs) - double(timing.sourceIn.wholeUs));
        const int percent = static_cast<int>(std::clamp(92 * fraction, 0.0, 92.0));
        if (percent > reported) {
            progress(percent);
            reported = percent;
        }
        read.frame.reset();
        if (!stop.stop_requested()) {
            read = reader.next();
        }
    }
    if (stop.stop_requested()) {
        return {};
    }
    if (read.status == VideoReadStatus::Error || read.status == VideoReadStatus::NoData) {
        throw std::runtime_error(read.error.empty() ? "Nie udało się dokończyć odczytu klipu." : read.error);
    }
    progress(93);
    bool corrected = false;
    for (std::size_t first = 0; first < trajectory.size() && !stop.stop_requested();) {
        auto end = first + 1;
        while (end < trajectory.size() && !trajectory[end].startsRun) {
            ++end;
        }
        corrected |= smoothRun(std::span(trajectory).subspan(first, end - first),
                               std::span(curve->samples).subspan(first, end - first), strength, stop);
        first = end;
    }
    if (stop.stop_requested()) {
        return {};
    }
    if (!corrected || !curve->isValid()) {
        throw std::runtime_error("Brak wystarczająco pewnych drgań do skorygowania w tym ujęciu.");
    }
    const auto confirmed = checkSourceFile(source.path, file.stamp);
    if (!confirmed.stamp) {
        throw SourceFileError(confirmed.error.toStdString());
    }
    return {std::move(curve), std::move(file.lease)};
}

} // namespace montaz::media
