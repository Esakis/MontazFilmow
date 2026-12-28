#include "media/VerticalReframe.h"

#include "core/TransformAnimation.h"
#include "media/ProjectAnalysisFrames.h"
#include "render/BackgroundRemoval.h"
#include "render/Geometry.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <new>
#include <span>
#include <utility>

namespace montaz::media {
namespace {

constexpr int imageEdge = 224;
constexpr int gridEdge = 36;
constexpr std::int64_t previewLimit = 120;
constexpr int extraCutThumbnails = 60;
constexpr core::TimeUs maskInterval = 180'000;
constexpr core::TimeUs shortGap = 650'000;
const QPointF center(0.5, 0.5);

double distance(QPointF a, QPointF b)
{
    return std::hypot(a.x() - b.x(), a.y() - b.y());
}

QSize gridSize(QSize size)
{
    return size.scaled(gridEdge, gridEdge, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
}

int colorDifference(const uchar* a, const uchar* b)
{
    return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
}

int median(const std::array<int, 256>& histogram, int count)
{
    int total = 0;
    for (int i = 0; i < int(histogram.size()); ++i) {
        total += histogram[i];
        if (total > count / 2) {
            return i;
        }
    }
    return 0;
}

// Wybiera spójny region. Duże, płaskie zmiany obrazu i rozproszone krawędzie
// dostają mniejszą wiarygodność niż zwarty obiekt.
std::optional<QPointF> mainRegion(std::vector<float> field, QSize size, std::optional<QPointF> prior,
                                  double maxArea)
{
    const int width = size.width();
    const int height = size.height();
    const int count = width * height;
    double best = 0;
    double rival = 0;
    QPointF position;
    std::vector<int> queue;
    queue.reserve(count);
    for (int seed = 0; seed < count; ++seed) {
        if (field[seed] <= 0) {
            continue;
        }
        queue.assign(1, seed);
        double mass = std::exchange(field[seed], 0);
        int left = width, right = 0, top = height, bottom = 0;
        QPointF moment((seed % width + 0.5) * mass, (seed / width + 0.5) * mass);
        for (std::size_t next = 0; next < queue.size(); ++next) {
            const int x = queue[next] % width;
            const int y = queue[next] / width;
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
            for (const QPoint step : {QPoint(-1, 0), QPoint(1, 0), QPoint(0, -1), QPoint(0, 1)}) {
                const int nx = x + step.x();
                const int ny = y + step.y();
                if (nx < 0 || nx >= width || ny < 0 || ny >= height || field[ny * width + nx] <= 0) {
                    continue;
                }
                queue.push_back(ny * width + nx);
                const double weight = std::exchange(field[queue.back()], 0);
                mass += weight;
                moment += QPointF(nx + 0.5, ny + 0.5) * weight;
            }
        }
        const auto area = queue.size();
        const double density = double(area) / ((right - left + 1) * (bottom - top + 1));
        if (area < std::size_t(std::max(2, count / 210)) || area > count * maxArea || density < 0.23) {
            continue;
        }
        const QPointF point(moment.x() / (mass * width), moment.y() / (mass * height));
        const double continuity = prior ? 1 + 0.65 * std::max(0.0, 1 - distance(*prior, point) * 4) : 1;
        const double score = continuity * mass / std::sqrt(double(area)) * (0.4 + 0.6 * density);
        if (score > best) {
            rival = best;
            best = score;
            position = point;
        } else {
            rival = std::max(rival, score);
        }
    }
    return best > 0 && rival < best * 0.88 ? std::optional{position} : std::nullopt;
}

std::optional<QPointF> salientRegion(const QImage& grid, const QImage& earlier, std::optional<QPointF> prior)
{
    const int count = grid.width() * grid.height();
    std::array<std::array<int, 256>, 3> colors{};
    for (int y = 0; y < grid.height(); ++y) {
        const auto* row = grid.constScanLine(y);
        for (int x = 0; x < grid.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                ++colors[c][row[3 * x + c]];
            }
        }
    }
    const uchar background[]{uchar(median(colors[0], count)), uchar(median(colors[1], count)),
                             uchar(median(colors[2], count))};
    std::array<int, 256> contrastHistogram{}, motionHistogram{};
    std::vector<int> contrast, motion;
    contrast.reserve(count);
    motion.reserve(count);
    int moving = 0;
    for (int y = 0; y < grid.height(); ++y) {
        const auto* row = grid.constScanLine(y);
        const auto* old = earlier.isNull() ? row : earlier.constScanLine(y);
        for (int x = 0; x < grid.width(); ++x) {
            contrast.push_back(colorDifference(row + 3 * x, background));
            motion.push_back(colorDifference(row + 3 * x, old + 3 * x));
            ++contrastHistogram[contrast.back()];
            ++motionHistogram[motion.back()];
            moving += motion.back() > 25;
        }
    }
    const int contrastGate = std::max(28, median(contrastHistogram, count) * 2 + 12);
    const int motionGate = std::max(14, median(motionHistogram, count) * 3 + 9);
    const bool localMotion = moving * 3 < count;
    std::vector<float> salient(count), activity(count);
    for (int i = 0; i < count; ++i) {
        const int difference = localMotion ? std::max(0, motion[i] - motionGate) : 0;
        if (contrast[i] > contrastGate) {
            salient[i] = float(contrast[i] + 2 * difference);
        }
        if (difference > 4) {
            // Zmiana na obiekcie ma przewagę nad śladem na odsłoniętym tle.
            activity[i] = float(difference) * (0.3f + std::min(contrast[i] / 65.0f, 1.0f));
        }
    }
    if (auto point = mainRegion(std::move(salient), grid.size(), prior, 0.32)) {
        return point;
    }
    return mainRegion(std::move(activity), grid.size(), prior, 0.24);
}

std::optional<QPointF> personRegion(const QImage& image, std::optional<QPointF> prior, bool& available)
{
    auto pixels = image.convertToFormat(QImage::Format_RGB32);
    if (pixels.isNull()) {
        throw std::bad_alloc();
    }
    // Pomocnicza kopia BGRA dla R18. Maskujemy wyłącznie piksele analizy.
    AVFrame frame{};
    frame.data[0] = pixels.bits();
    frame.linesize[0] = int(pixels.bytesPerLine());
    frame.width = pixels.width();
    frame.height = pixels.height();
    frame.format = AV_PIX_FMT_BGRA;
    core::BackgroundRemoval settings;
    settings.mode = core::BackgroundMode::Person;
    settings.threshold = 0.55;
    settings.softness = 0.2;
    if (render::applyBackgroundMask(frame, settings, 1, 0)) {
        available = false;
        return {};
    }
    const auto size = gridSize(image.size());
    std::vector<float> weights(size.width() * size.height());
    for (int y = 0; y < pixels.height(); ++y) {
        const auto* line = pixels.constScanLine(y);
        for (int x = 0; x < pixels.width(); ++x) {
            weights[(y * size.height() / pixels.height()) * size.width() + x * size.width() / pixels.width()]
                += std::max(0, int(line[4 * x + 3]) - 140);
        }
    }
    const auto area = float(pixels.width() * pixels.height()) / weights.size();
    for (float& weight : weights) {
        weight = std::max(0.0f, weight / area - 25.0f);
    }
    return mainRegion(std::move(weights), size, prior, 0.78);
}

struct Crop {
    const core::Profile& profile;
    double scale;
    double width;
    double height;

    [[nodiscard]] QPointF clamp(QPointF point) const
    {
        const double dx = std::max(0.0, std::min((width - profile.width) / 2, 2.0 * profile.width)) / width;
        const double dy = std::max(0.0, std::min((height - profile.height) / 2, 2.0 * profile.height)) / height;
        return {std::clamp(point.x(), 0.5 - dx, 0.5 + dx), std::clamp(point.y(), 0.5 - dy, 0.5 + dy)};
    }

    [[nodiscard]] core::VideoTransform transform(QPointF point) const
    {
        point = clamp(point);
        return {std::clamp((0.5 - point.x()) * width / profile.width, -2.0, 2.0),
                std::clamp((0.5 - point.y()) * height / profile.height, -2.0, 2.0), scale, 0};
    }
};

Crop makeCrop(const core::Profile& profile, const AnalysisImageGeometry& image)
{
    // Contain daje dostęp do całego obrazu również po przesunięciu R09.
    const auto base = render::frameGeometry(image.width, image.height, image.sarNum, image.sarDen, image.rotation,
        profile.width, profile.height, core::Fit::Contain, false);
    const double width = image.rotation % 180 ? base.scaledHeight : base.scaledWidth;
    const double height = image.rotation % 180 ? base.scaledWidth : base.scaledHeight;
    const double required = std::max({1.0, profile.width / width, profile.height / height});
    if (!core::VideoTransform{0, 0, required, 0}.isValid()) {
        throw std::invalid_argument("Wypełnienie pionowego kadru wymaga powiększenia ponad 8×.");
    }
    // Mały zapas na precyzję obliczeń i przeskalowanie podglądu.
    const double scale = std::min(8.0, required * 1.002);
    return {profile, scale, width * scale, height * scale};
}

struct Sample {
    core::TimeUs timeUs;
    std::optional<QPointF> subject;
    bool cut;
};

std::vector<core::TransformKeyframe> keysForShot(std::span<const Sample> shot, const Crop& crop, core::TimeUs startUs)
{
    std::vector<QPointF> points(shot.size(), center);
    // Utrata obiektu na krótko podtrzymuje ruch. Dłuższy brak wskazówek wygasza ruch do środka.
    std::optional<std::size_t> left;
    std::size_t right = 0;
    for (std::size_t i = 0; i < shot.size(); ++i) {
        if (shot[i].subject) {
            left = i;
            points[i] = crop.clamp(*shot[i].subject);
            if (std::abs(points[i].x() - shot[i].subject->x()) * crop.width > crop.profile.width / 2.0
                || std::abs(points[i].y() - shot[i].subject->y()) * crop.height > crop.profile.height / 2.0) {
                throw std::invalid_argument("Utrzymanie obiektu w pionowym kadrze przekracza zakres przesunięcia.");
            }
            continue;
        }
        right = std::max(i + 1, right);
        while (right < shot.size() && !shot[right].subject) {
            ++right;
        }
        const auto t = shot[i].timeUs;
        if (left && right < shot.size() && shot[right].timeUs - shot[*left].timeUs <= shortGap) {
            const auto dt = double(t - shot[*left].timeUs) / (shot[right].timeUs - shot[*left].timeUs);
            points[i] = points[*left] * (1 - dt) + crop.clamp(*shot[right].subject) * dt;
        } else if (left) {
            const auto fade = std::clamp((t - shot[*left].timeUs - 350'000) / 650'000.0, 0.0, 1.0);
            points[i] = points[*left] * (1 - fade) + center * fade;
        } else if (right < shot.size() && shot[right].timeUs - t <= shortGap) {
            points[i] = crop.clamp(*shot[right].subject);
        }
    }
    // Filtr w obu kierunkach ogranicza opóźnienie i używa wyłącznie próbek tej sceny.
    auto filtered = points;
    for (std::size_t i = 1; i < shot.size(); ++i) {
        const auto f = -std::expm1(-(shot[i].timeUs - shot[i - 1].timeUs) / 135'000.0);
        filtered[i] = filtered[i - 1] + (points[i] - filtered[i - 1]) * f;
    }
    auto backward = points.back();
    filtered.back() = (filtered.back() + backward) / 2;
    for (std::size_t i = shot.size() - 1; i > 0; --i) {
        const auto b = -std::expm1(-(shot[i].timeUs - shot[i - 1].timeUs) / 135'000.0);
        backward += (points[i - 1] - backward) * b;
        filtered[i - 1] = (filtered[i - 1] + backward) / 2;
    }

    // Mały rozrzut w całej scenie tłumimy stałą wagą dla każdej osi.
    // Waga rośnie od zera do jedności wraz z zakresem ruchu, od 2,8% do 5,6% wymiaru kadru.
    const auto [minX, maxX] = std::ranges::minmax_element(filtered, {}, &QPointF::x);
    const auto [minY, maxY] = std::ranges::minmax_element(filtered, {}, &QPointF::y);
    const QPointF midpoint((minX->x() + maxX->x()) / 2, (minY->y() + maxY->y()) / 2);
    const auto motionWeight = [](double travel, double frameSize) {
        return std::clamp(travel / (frameSize * 0.028) - 1.0, 0.0, 1.0);
    };
    const double weightX = motionWeight((maxX->x() - minX->x()) * crop.width, crop.profile.width);
    const double weightY = motionWeight((maxY->y() - minY->y()) * crop.height, crop.profile.height);

    std::vector<core::TransformKeyframe> keys;
    keys.reserve(shot.size());
    for (std::size_t i = 0; i < shot.size(); ++i) {
        const auto point = filtered[i];
        const auto transform = crop.transform({std::lerp(midpoint.x(), point.x(), weightX),
                                               std::lerp(midpoint.y(), point.y(), weightY)});
        if (!transform.isValid()) {
            throw std::invalid_argument("Ruch kadru przekracza zakres transformacji klipu.");
        }
        keys.push_back({shot[i].timeUs - startUs, transform});
    }
    auto reduced = core::reduceTranslationKeys(keys, crop.profile);
    // Skrajne próbki utrzymują kadr do ostatniej klatki sceny.
    if (reduced.back().offsetUs != keys.back().offsetUs) {
        reduced.push_back(keys.back());
    }
    return reduced;
}

VerticalPreviewFrame previewFrame(QImage image, const Sample& sample, const Crop& crop,
                                  const core::Clip& clip)
{
    const auto transform = core::evaluateTransform(clip, sample.timeUs - clip.startUs);
    const double x = 0.5 - transform.x * crop.profile.width / crop.width;
    const double y = 0.5 - transform.y * crop.profile.height / crop.height;
    const double w = image.width() * crop.profile.width / crop.width;
    const double h = image.height() * crop.profile.height / crop.height;
    const QRectF frame(x * image.width() - w / 2, y * image.height() - h / 2, w, h);
    image = std::move(image).convertToFormat(QImage::Format_RGB32);
    if (image.isNull()) {
        throw std::bad_alloc();
    }
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath shaded;
    shaded.addRect(QRectF(image.rect()));
    shaded.addRect(frame);
    painter.fillPath(shaded, QColor(0, 0, 0, 118));
    painter.setPen(QPen(QColor(246, 251, 255), 1.25));
    painter.drawRect(frame);
    painter.end();
    return {sample.timeUs, analysisPreviewUrl(image), x, y};
}

VerticalResult scan(const core::Clip& clip, const core::Source& source, const core::Profile& profile,
                    bool automatic, std::stop_token stop, const std::function<void(int)>& progress)
{
    ProjectAnalysisFrames frames(clip, source, profile, stop);
    std::optional<AnalysisImageGeometry> geometry;
    std::optional<Crop> crop;
    std::optional<std::uint64_t> lastSourceFrame;
    std::optional<QPointF> prior, person, cueAtMask, observation;
    core::TimeUs priorAt = 0;
    core::TimeUs personAt = 0;
    bool usePersonMask = automatic;
    SceneSignature signature{};
    QImage image;
    std::deque<std::pair<core::TimeUs, QImage>> history;
    std::vector<Sample> samples;
    std::map<std::size_t, QImage> thumbnails;
    const auto count = frames.pastLast - frames.first;
    const auto stride = std::max<std::int64_t>(1, (count + previewLimit - 1) / previewLimit);
    int cutThumbnails = extraCutThumbnails;
    int percent = 0;
    samples.reserve(static_cast<std::size_t>(count));
    for (auto index = frames.first; index < frames.pastLast && !stop.stop_requested(); ++index) {
        const auto frame = frames.read(index);
        if (stop.stop_requested()) {
            return {};
        }
        if (!frame) {
            throw std::runtime_error("Nie można odczytać klatki ujęcia na osi projektu.");
        }
        if (!geometry) {
            geometry = frame->geometry;
            crop.emplace(makeCrop(profile, *geometry));
        } else if (*geometry != frame->geometry) {
            throw std::runtime_error("Kadrowanie wymaga stałych wymiarów, proporcji i orientacji obrazu.");
        }
        const auto offset = index - frames.first;
        const auto time = frames.timeAt(index);
        const bool preview = offset % stride == 0 || index == frames.pastLast - 1;
        const auto sourceIndex = frame->decoded.presentationIndex;
        bool cut = false;
        if (automatic && sourceIndex != lastSourceFrame) {
            QImage next = analysisImage(*frame, imageEdge);
            const auto grid = next.scaled(gridSize(next.size()), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                .convertToFormat(QImage::Format_RGB888);
            if (grid.isNull()) {
                throw std::bad_alloc();
            }
            const auto nextSignature = sceneSignature(next);
            cut = lastSourceFrame && sceneChanged(signature, nextSignature);
            signature = nextSignature;
            while (history.size() > 1 && history[1].first <= time - 95'000) {
                history.pop_front();
            }
            if (prior && time - priorAt > shortGap) {
                prior.reset();
            }
            observation = salientRegion(grid, cut || history.empty() ? QImage{} : history.front().second,
                                        cut ? std::nullopt : prior);
            // Cięcie na podobnym tle może zmienić tylko położenie wyróżniającego się obiektu.
            if (!cut && !person && prior && observation && time - priorAt <= 150'000
                && distance(*prior, *observation) > 0.32) {
                const auto spatial = salientRegion(grid, {}, {});
                cut = spatial && distance(*spatial, *observation) < 0.08;
            }
            if (cut) {
                if (cutThumbnails >= 2) {
                    thumbnails.try_emplace(samples.size() - 1, image);
                    cutThumbnails -= 2;
                    thumbnails.try_emplace(samples.size(), next);
                }
                history.clear();
                prior.reset();
                person.reset();
                cueAtMask.reset();
            }
            image = std::move(next);
            history.emplace_back(time, grid);
            if (usePersonMask && (!lastSourceFrame || cut || time - personAt >= maskInterval)) {
                person = personRegion(image, prior, usePersonMask);
                personAt = time;
                cueAtMask = person && observation && distance(*person, *observation) <= 0.13
                    ? observation : std::nullopt;
            }
            if (person) {
                const auto delta = observation && cueAtMask && distance(*observation, *cueAtMask) < 0.12
                    ? *observation - *cueAtMask : QPointF{};
                observation = QPointF(std::clamp(person->x() + delta.x(), 0.0, 1.0),
                                      std::clamp(person->y() + delta.y(), 0.0, 1.0));
            }
        } else if (!automatic && preview) {
            image = analysisImage(*frame, imageEdge);
        }
        if (observation) {
            prior = observation;
            priorAt = time;
        }
        lastSourceFrame = sourceIndex;
        samples.push_back({time, observation, cut});
        if (preview) {
            thumbnails.try_emplace(samples.size() - 1, image);
        }
        const int nextPercent = int((offset + 1) * 90 / count);
        if (nextPercent != percent && progress) {
            progress(nextPercent);
            percent = nextPercent;
        }
    }
    if (stop.stop_requested()) {
        return {};
    }
    std::vector<core::TransformKeyframe> keys;
    for (std::size_t first = 0, end = 1; end <= samples.size(); ++end) {
        if (end == samples.size() || samples[end].cut) {
            if (stop.stop_requested()) {
                return {};
            }
            auto segment = keysForShot(std::span<const Sample>(samples).subspan(first, end - first), *crop, clip.startUs);
            keys.insert(keys.end(), segment.begin(), segment.end());
            first = end;
        }
    }
    if (keys.size() == 2 && keys.front().transform == keys.back().transform) {
        keys.pop_back();
    }
    if (keys.empty() || keys.size() > core::maxTransformKeyframes
        || keys.front().offsetUs < 0 || keys.back().offsetUs > core::transformDurationUs(clip, core::clipEndTime(clip))) {
        throw std::length_error("Klucze kadru przekraczają zakres animacji ujęcia.");
    }
    auto previewClip = clip;
    previewClip.transformKeyframes = core::TransformKeyframes(std::move(keys));
    VerticalResult result{previewClip.transformKeyframes, {}, frames.file.stamp};
    result.preview.reserve(thumbnails.size());
    for (auto& [index, thumbnail] : thumbnails) {
        if (stop.stop_requested()) {
            return {};
        }
        result.preview.push_back(previewFrame(std::move(thumbnail), samples[index], *crop, previewClip));
        const int nextPercent = 90 + int(result.preview.size() * 9 / thumbnails.size());
        if (nextPercent != percent && progress) {
            progress(nextPercent);
            percent = nextPercent;
        }
    }
    return result;
}

} // namespace

VerticalResult analyzeVerticalReframe(const core::Clip& clip, const core::Source& source, const core::Profile& profile,
                                      bool automatic, std::stop_token stop, const std::function<void(int)>& progress)
{
    if ((profile.width != 720 && profile.width != 1080 && profile.width != 2160)
        || profile.height != profile.width / 9 * 16) {
        throw std::invalid_argument("Wybierz obsługiwany rozmiar pionowego kadru 9:16.");
    }
    return withAnalysisDeadline(stop, [&](std::stop_token token) {
        return scan(clip, source, profile, automatic, token, progress);
    });
}

} // namespace montaz::media
