#include "media/ObjectTracking.h"

#include "media/ProjectAnalysisFrames.h"

#include <QImage>
#include <QTransform>

extern "C" {
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <new>
#include <stdexcept>
#include <utility>

namespace montaz::media {
namespace {

constexpr int analysisEdge = 384;
constexpr int previewEdge = 192;
constexpr std::int64_t previewLimit = 180;
constexpr double refineThreshold = 0.60;

struct Position {
    double x;
    double y;
    double scale = 1;
    double score = 0;
};

QImage smoothTexture(const QImage& image, int distance, int centerWeight)
{
    const int width = image.width();
    const int height = image.height();
    QImage horizontal(image.size(), QImage::Format_RGB888);
    QImage result(image.size(), QImage::Format_RGB888);
    if (horizontal.isNull() || result.isNull()) {
        throw std::bad_alloc();
    }
    const int divisor = centerWeight + 2;
    for (int y = 0; y < height; ++y) {
        const auto* source = image.constScanLine(y);
        auto* target = horizontal.scanLine(y);
        for (int x = 0; x < width; ++x) {
            const auto* left = source + 3 * std::max(0, x - distance);
            const auto* middle = source + 3 * x;
            const auto* right = source + 3 * std::min(width - 1, x + distance);
            for (int channel = 0; channel < 3; ++channel) {
                *target++ = (left[channel] + centerWeight * middle[channel] + right[channel] + divisor / 2)
                    / divisor;
            }
        }
    }
    for (int y = 0; y < height; ++y) {
        const auto* top = horizontal.constScanLine(std::max(0, y - distance));
        const auto* middle = horizontal.constScanLine(y);
        const auto* bottom = horizontal.constScanLine(std::min(height - 1, y + distance));
        auto* target = result.scanLine(y);
        for (int i = 0; i < 3 * width; ++i) {
            target[i] = (top[i] + centerWeight * middle[i] + bottom[i] + divisor / 2) / divisor;
        }
    }
    return result;
}

QImage luminanceOf(SwsContext& scaler, const AnalysisFrame& frame, const render::FrameGeometry& fit)
{
    const auto& source = *frame.decoded.image;
    const auto* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(source.format));
    if (!format || (format->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_PAL))) {
        return {}; // W tych formatach użyj luminancji widocznego obrazu po złożeniu alfa.
    }
    auto scaled = makeFrame();
    scaled->format = AV_PIX_FMT_GRAY8;
    scaled->width = int(fit.scaledWidth);
    scaled->height = int(fit.scaledHeight);
    scaled->colorspace = source.colorspace;
    scaled->color_range = AVCOL_RANGE_JPEG;
    scaled->color_primaries = source.color_primaries;
    scaled->color_trc = source.color_trc;
    if (sws_scale_frame(&scaler, scaled.get(), &source) < 0) {
        return {};
    }
    QImage luma(scaled->width, scaled->height, QImage::Format_Grayscale8);
    if (luma.isNull()) {
        throw std::bad_alloc();
    }
    for (int y = 0; y < luma.height(); ++y) {
        const auto* row = scaled->data[0] + std::ptrdiff_t(y) * scaled->linesize[0];
        std::copy_n(row, luma.width(), luma.scanLine(y));
    }
    return fit.rotationDegrees == 0 ? luma : luma.transformed(QTransform().rotate(fit.rotationDegrees));
}

struct Texture {
    QImage fine;
    QImage coarse;
};

Texture textureOf(SwsContext& scaler, const AnalysisFrame& frame, const QImage& rgb)
{
    const auto& geometry = frame.geometry;
    const auto fit = render::containGeometry(geometry.width, geometry.height, geometry.sarNum, geometry.sarDen,
        geometry.rotation, rgb.width(), rgb.height());
    const auto luma = luminanceOf(scaler, frame, fit);
    QImage channels(rgb.size(), QImage::Format_RGB888);
    if (channels.isNull()) {
        throw std::bad_alloc();
    }
    // Luminancja z dekodera zachowuje szczegóły niezależnie od fazy chromy.
    // Różnice barw wspierają dopasowanie krawędzi o podobnej jasności.
    for (int y = 0; y < rgb.height(); ++y) {
        const auto* color = rgb.constScanLine(y);
        const auto* gray = !luma.isNull() && y >= fit.y && y < fit.y + luma.height()
            ? luma.constScanLine(y - fit.y) : nullptr;
        auto* target = channels.scanLine(y);
        for (int x = 0; x < rgb.width(); ++x) {
            const int r = *color++;
            const int g = *color++;
            const int b = *color++;
            *target++ = gray && x >= fit.x && x < fit.x + luma.width() ? gray[x - fit.x]
                : (77 * r + 150 * g + 29 * b + 128) / 256;
            *target++ = (256 + r - g) / 2;
            *target++ = (256 + b - g) / 2;
        }
    }
    auto fine = smoothTexture(channels, 1, 6);
    // Szerszy filtr zmiękcza maksimum na potrzeby rzadszej siatki.
    auto coarse = smoothTexture(smoothTexture(fine, 1, 2), 2, 2);
    return {std::move(fine), std::move(coarse)};
}

// Stały wzorzec z pierwszej klatki zapobiega uczeniu się zasłony i dryfowi.
// Osobna siatka służy do szybkiego wyszukiwania, a gęstsza do weryfikacji.
template<int Side>
class Patch {
    static constexpr int count = Side * Side;
    using Pixel = std::array<double, 3>;

    struct Tap {
        int first;
        int last;
        double fraction;
    };

public:
    Patch(const QImage& image, Position center, double width, double height, const QImage* color = nullptr)
        : width_(width), height_(height)
    {
        for (int i = 0; i < Side; ++i) {
            const double offset = (i + 0.5) / Side - 0.5;
            // Zachowaj fazę centrów pikseli wzorca także dla prostokąta z UI.
            x_[i] = std::floor(center.x + offset * width) + 0.5 - center.x;
            y_[i] = std::floor(center.y + offset * height) + 0.5 - center.y;
        }
        Pixel mean{};
        visit(image, center, [&](int i, const Pixel& pixel) {
            values_[i] = weighted(pixel);
            for (int channel = 0; channel < 3; ++channel) {
                mean[channel] += values_[i][channel] / count;
            }
        });
        for (auto& pixel : values_) {
            for (int channel = 0; channel < 3; ++channel) {
                pixel[channel] -= mean[channel];
                energy_ += pixel[channel] * pixel[channel];
            }
        }
        if (color) {
            visit(*color, center, [&](int i, const Pixel& pixel) {
                colors_[i] = pixel;
                for (int channel = 0; channel < 3; ++channel) {
                    colorMean_[channel] += pixel[channel] / count;
                }
            });
        }
    }

    [[nodiscard]] bool hasFeatures() const { return energy_ >= count * 7 * 7; }

    [[nodiscard]] bool fits(const QImage& image, Position p) const
    {
        const double halfWidth = width_ * p.scale / 2;
        const double halfHeight = height_ * p.scale / 2;
        return p.x >= halfWidth && p.y >= halfHeight
            && p.x <= image.width() - halfWidth && p.y <= image.height() - halfHeight;
    }

    [[nodiscard]] double score(const QImage& image, Position p, const QImage* color = nullptr) const
    {
        Pixel sums{};
        double squares = 0;
        double covariance = 0;
        visit(image, p, [&](int i, const Pixel& pixel) {
            const auto features = weighted(pixel);
            for (int channel = 0; channel < 3; ++channel) {
                const double value = features[channel];
                sums[channel] += value;
                squares += value * value;
                covariance += values_[i][channel] * value;
            }
        });
        const double energy = squares - std::inner_product(sums.begin(), sums.end(), sums.begin(), 0.0) / count;
        if (energy < std::max(1.0, energy_ * 0.18) || energy > energy_ * 4) {
            return -1;
        }
        const double correlation = covariance / std::sqrt(energy_ * energy);
        if (!color || correlation < refineThreshold) {
            return correlation;
        }
        // Sprawdź również bezwzględną zgodność barw, w tym każdą ćwiartkę.
        // Sama korelacja tekstury mogłaby zaakceptować zasłoniętą część obiektu.
        Pixel colorSums{};
        std::array<double, 4> localError{};
        visit(*color, p, [&](int i, const Pixel& pixel) {
            const int quadrant = (i / Side >= Side / 2 ? 2 : 0) + (i % Side >= Side / 2 ? 1 : 0);
            for (int channel = 0; channel < 3; ++channel) {
                colorSums[channel] += pixel[channel];
                localError[quadrant] += std::abs(pixel[channel] - colors_[i][channel]);
            }
        });
        double colorShift = 0;
        for (int channel = 0; channel < 3; ++channel) {
            colorShift += std::abs(colorSums[channel] / count - colorMean_[channel]) / 3;
        }
        if (colorShift > 45 || *std::ranges::max_element(localError) > count * 0.75 * 47) {
            return -1;
        }
        return correlation - colorShift / 300;
    }

private:
    [[nodiscard]] static Pixel weighted(Pixel pixel)
    {
        return {pixel[0], pixel[1] * 0.5, pixel[2] * 0.5};
    }

    [[nodiscard]] static Tap tap(double pixel, int size)
    {
        pixel = std::clamp(pixel - 0.5, 0.0, double(size - 1));
        const int first = int(pixel);
        return {first, std::min(first + 1, size - 1), pixel - first};
    }

    template<typename Visitor>
    void visit(const QImage& image, Position p, Visitor receive) const
    {
        std::array<Tap, Side> columns;
        for (int x = 0; x < Side; ++x) {
            columns[x] = tap(p.x + x_[x] * p.scale, image.width());
        }
        for (int y = 0; y < Side; ++y) {
            const auto row = tap(p.y + y_[y] * p.scale, image.height());
            const auto* top = image.constScanLine(row.first);
            const auto* bottom = image.constScanLine(row.last);
            for (int x = 0; x < Side; ++x) {
                const auto column = columns[x];
                const int left = 3 * column.first;
                const int right = 3 * column.last;
                Pixel pixel;
                for (int channel = 0; channel < 3; ++channel) {
                    const double a = top[left + channel]
                        + column.fraction * (top[right + channel] - top[left + channel]);
                    const double b = bottom[left + channel]
                        + column.fraction * (bottom[right + channel] - bottom[left + channel]);
                    pixel[channel] = a + row.fraction * (b - a);
                }
                receive(y * Side + x, pixel);
            }
        }
    }

    double width_;
    double height_;
    std::array<double, Side> x_{};
    std::array<double, Side> y_{};
    std::array<Pixel, count> values_{};
    std::array<Pixel, count> colors_{};
    Pixel colorMean_{};
    double energy_ = 0;
};

class ObjectMatcher {
public:
    ObjectMatcher(const QImage& first, const Texture& texture, TrackingRegion region)
        : width_(region.width * first.width()), height_(region.height * first.height()),
          position_{(region.x + region.width / 2) * first.width(),
                    (region.y + region.height / 2) * first.height(), 1, 1},
          fine_(texture.fine, position_, width_, height_, &first),
          coarse_(texture.coarse, position_, width_, height_),
          scene_(sceneSignature(first))
    {
        if (width_ < 8 || height_ < 8) {
            throw std::invalid_argument("Obszar jest za mały. Zaznacz większy fragment obiektu.");
        }
        if (!fine_.hasFeatures()) {
            throw std::invalid_argument("Obszar jest pozbawiony cech. Zaznacz fragment z wyraźnym wzorem lub krawędzią.");
        }
    }

    [[nodiscard]] TrackingPoint point(core::TimeUs time, const QImage& image) const
    {
        return {time, (position_.x + subpixelX_) / image.width(),
            (position_.y + subpixelY_) / image.height(), position_.score};
    }

    [[nodiscard]] bool advance(const QImage& image, const Texture& texture, std::stop_token stop)
    {
        auto scene = sceneSignature(image);
        if (sceneChanged(scene_, scene)) {
            return false;
        }
        const int step = std::clamp(int(std::min(width_, height_) / 10), 2, 4);
        const int radius = std::clamp(int(std::max(width_, height_) * position_.scale * 0.65), 14, 40);
        const int extent = radius / step * step;
        std::vector<Position> candidates;
        candidates.reserve(5 * (2 * extent / step + 1) * (2 * extent / step + 1));
        for (double factor : {0.82, 0.91, 1.0, 1.10, 1.22}) {
            const double scale = std::clamp(position_.scale * factor, 0.55, 1.85);
            for (int y = -extent; y <= extent; y += step) {
                if (stop.stop_requested()) {
                    return false;
                }
                for (int x = -extent; x <= extent; x += step) {
                    Position trial{position_.x + x, position_.y + y, scale};
                    if (coarse_.fits(texture.coarse, trial)) {
                        trial.score = coarse_.score(texture.coarse, trial);
                        if (trial.score >= 0.48) {
                            candidates.push_back(trial);
                        }
                    }
                }
            }
        }
        std::ranges::sort(candidates, std::greater{}, &Position::score);
        const auto near = [&](Position a, Position b, double fraction) {
            const double scale = std::min(a.scale, b.scale);
            return std::abs(a.x - b.x) < std::max(3.0, fraction * width_ * scale)
                && std::abs(a.y - b.y) < std::max(3.0, fraction * height_ * scale);
        };
        std::vector<Position> seeds;
        for (const auto& candidate : candidates) {
            if (std::ranges::none_of(seeds, [&](Position seed) {
                return std::abs(seed.x - candidate.x) < step && std::abs(seed.y - candidate.y) < step
                    && std::abs(seed.scale - candidate.scale) < 0.08;
            })) {
                seeds.push_back(candidate);
                if (seeds.size() >= 9) {
                    break;
                }
            }
        }
        const auto preference = [&](Position trial) {
            return std::hypot(trial.x - position_.x - dx_, trial.y - position_.y - dy_) / radius
                + std::abs(std::log(trial.scale / position_.scale));
        };
        const auto merit = [&](Position trial) {
            return trial.score - 0.02 * preference(trial);
        };
        const auto refine = [&](Position seed, int reach, const Position* exclude = nullptr) {
            Position best{seed.x, seed.y, seed.scale, -2};
            const auto consider = [&](Position trial) {
                if ((!exclude || !near(trial, *exclude, 0.43)) && fine_.fits(texture.fine, trial)) {
                    trial.score = fine_.score(texture.fine, trial, &image);
                    if (trial.score >= refineThreshold && merit(trial) > merit(best)) {
                        best = trial;
                    }
                }
            };
            for (double factor : {1.0, 0.96, 1.04}) {
                if (stop.stop_requested()) {
                    return best;
                }
                const double scale = std::clamp(seed.scale * factor, 0.55, 1.85);
                for (int y = -reach; y <= reach; ++y) {
                    for (int x = -reach; x <= reach; ++x) {
                        consider({seed.x + x, seed.y + y, scale});
                    }
                }
            }
            if (best.score >= refineThreshold) {
                const auto center = best;
                for (double y : {-0.5, 0.0, 0.5}) {
                    for (double x : {-0.5, 0.0, 0.5}) {
                        if (x != 0 || y != 0) {
                            consider({center.x + x, center.y + y, center.scale});
                        }
                    }
                }
            }
            return best;
        };
        // Mały ruch sprawdzamy piksel po pikselu również wtedy, gdy rzadka
        // siatka nie znalazła kandydata w pobliżu poprzedniej pozycji.
        std::vector<Position> matches{refine(position_, step)};
        for (const auto& seed : seeds) {
            if (seed.x != position_.x || seed.y != position_.y || seed.scale != position_.scale) {
                matches.push_back(refine(seed, step - 1));
            }
        }
        if (stop.stop_requested()) {
            return false;
        }
        const auto best = *std::ranges::max_element(matches, {}, merit);
        if (best.score < 0.80) {
            return false;
        }
        double other = -1;
        for (const auto& match : matches) {
            if (!near(match, best, 0.43)) {
                other = std::max(other, match.score);
            }
        }
        // Najwyższe wyniki w siatce mogą skupiać się wokół jednego obiektu.
        // Sprawdź również maksima w innych miejscach, także dla innej skali.
        std::vector<Position> alternatives;
        for (const auto& candidate : candidates) {
            if (!near(candidate, best, 0.43) && std::ranges::none_of(alternatives, [&](Position seed) {
                return near(candidate, seed, 0.22) && std::abs(seed.scale - candidate.scale) < 0.08;
            })) {
                alternatives.push_back(candidate);
                other = std::max(other, refine(candidate, step - 1, &best).score);
                if (alternatives.size() >= 5 || best.score - other < 0.065) {
                    break;
                }
            }
        }
        const double gap = best.score - other;
        if (gap < 0.065) {
            return false;
        }
        // Półpikselowa poprawka trafia do wyniku, a kolejna siatka zachowuje
        // fazę pikseli pierwszego wzorca.
        dx_ = std::round(best.x - position_.x);
        dy_ = std::round(best.y - position_.y);
        position_.x += dx_;
        position_.y += dy_;
        subpixelX_ = best.x - position_.x;
        subpixelY_ = best.y - position_.y;
        position_.scale = best.scale;
        position_.score = std::clamp(best.score * (0.75 + 0.25 * std::min(1.0, gap / 0.18)), 0.0, 1.0);
        scene_ = std::move(scene);
        return true;
    }

private:
    double width_;
    double height_;
    Position position_;
    Patch<12> fine_;
    Patch<6> coarse_;
    SceneSignature scene_;
    double dx_ = 0;
    double dy_ = 0;
    double subpixelX_ = 0;
    double subpixelY_ = 0;
};

TrackingResult scan(const TrackingInput& input, const TrackingReference& reference, TrackingRegion region,
                    std::stop_token stop, const std::function<void(int)>& progress)
{
    if (!region.isValid()) {
        throw std::invalid_argument("Zaznacz prostokąt wewnątrz klatki.");
    }
    ProjectAnalysisFrames frames(input.clip, input.source, input.profile, stop);
    if (frames.file.stamp != reference.stamp || reference.projectFrame < frames.first
        || reference.projectFrame >= frames.pastLast) {
        throw std::runtime_error("Źródło lub zakres ujęcia zmieniły się. Otwórz śledzenie ponownie.");
    }
    auto first = frames.read(reference.projectFrame);
    if (stop.stop_requested()) {
        return {};
    }
    if (!first || first->decoded.presentationIndex != reference.sourceFrame) {
        throw std::runtime_error("Pierwsza klatka ujęcia zmieniła się. Otwórz śledzenie ponownie.");
    }
    const auto geometry = first->geometry;
    const auto image = analysisImage(*first, analysisEdge);
    const std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scaler(sws_alloc_context(), sws_freeContext);
    if (!scaler) {
        throw std::bad_alloc();
    }
    scaler->scaler = SWS_SCALE_AREA;
    ObjectMatcher matcher(image, textureOf(*scaler, *first, image), region);
    TrackingResult result;
    result.geometry = render::frameGeometry(geometry.width, geometry.height, geometry.sarNum, geometry.sarDen,
        geometry.rotation, input.profile.width, input.profile.height, input.profile.fit);
    const auto count = frames.pastLast - reference.projectFrame;
    const auto previewStep = std::max((count + previewLimit - 1) / previewLimit,
        core::frameIndexAtOrAfter(83'333, core::Rate(input.profile.fpsNum, input.profile.fpsDen)));
    result.points.reserve(static_cast<std::size_t>(count));
    const auto small = geometry.size(previewEdge);
    const auto addPreview = [&](core::TimeUs time, const QImage& rgb, std::optional<TrackingPoint> point) {
        result.preview.push_back({time, analysisPreviewUrl(rgb.scaled(small, Qt::IgnoreAspectRatio,
            Qt::SmoothTransformation)), point});
    };
    auto point = matcher.point(first->plan.timelineUs, image);
    first.reset();
    auto lastImage = image;
    result.points.push_back(point);
    addPreview(point.timeUs, image, point);
    auto previousFrame = reference.sourceFrame;
    int percent = 0;
    for (auto index = reference.projectFrame + 1; index < frames.pastLast; ++index) {
        if (stop.stop_requested()) {
            return {};
        }
        const auto frame = frames.read(index);
        const auto time = frames.timeAt(index);
        QImage current;
        if (frame) {
            if (frame->geometry != geometry) {
                throw std::runtime_error("Śledzenie wymaga stałych wymiarów, proporcji i orientacji obrazu.");
            }
            if (frame->decoded.presentationIndex == previousFrame) {
                current = lastImage;
            } else {
                current = analysisImage(*frame, analysisEdge);
                if (!matcher.advance(current, textureOf(*scaler, *frame, current), stop)) {
                    result.lostAtUs = time;
                }
                previousFrame = frame->decoded.presentationIndex;
            }
        } else {
            result.lostAtUs = time;
        }
        if (stop.stop_requested()) {
            return {};
        }
        if (result.lostAtUs) {
            if (result.preview.back().timeUs != point.timeUs) {
                addPreview(point.timeUs, lastImage, point);
            }
            result.preview.push_back({time, current.isNull() ? QString{} : analysisPreviewUrl(current.scaled(
                small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)), {}});
            break;
        }
        point = matcher.point(time, current);
        result.points.push_back(point);
        lastImage = std::move(current);
        const auto offset = index - reference.projectFrame;
        if (offset % previewStep == 0 || index == frames.pastLast - 1) {
            addPreview(time, lastImage, point);
        }
        const int nextPercent = int((offset + 1) * 100 / count);
        if (nextPercent != percent && progress) {
            percent = nextPercent;
            progress(percent);
        }
    }
    result.sourceLease = std::move(frames.file.lease);
    return result;
}

} // namespace

bool TrackingRegion::isValid() const noexcept
{
    return x >= 0 && y >= 0 && width > 0 && height > 0
        && x + width <= 1 && y + height <= 1;
}

TrackingReference prepareTrackingReference(const TrackingInput& input, std::stop_token stop)
{
    return withAnalysisDeadline(stop, [&](std::stop_token token) -> TrackingReference {
        ProjectAnalysisFrames frames(input.clip, input.source, input.profile, token);
        for (auto index = frames.first; index < frames.pastLast && !token.stop_requested(); ++index) {
            if (const auto frame = frames.read(index)) {
                return {analysisPreviewUrl(analysisImage(*frame, 800)), *frames.file.stamp, index,
                    frame->decoded.presentationIndex, std::move(frames.file.lease)};
            }
        }
        if (token.stop_requested()) {
            return {};
        }
        throw std::runtime_error("Nie znaleziono widocznej klatki w wybranym zakresie ujęcia.");
    });
}

TrackingResult analyzeObjectTracking(const TrackingInput& input, const TrackingReference& reference,
    TrackingRegion region, std::stop_token stop, const std::function<void(int)>& progress)
{
    return withAnalysisDeadline(stop, [&](std::stop_token token) { return scan(input, reference, region, token, progress); });
}

} // namespace montaz::media
