#include "media/SceneAnalysis.h"

#include "core/Trim.h"
#include "media/HdrColor.h"
#include "media/SourceFile.h"
#include "media/VideoReader.h"
#include "render/HdrFrame.h"

#include <QBuffer>
#include <QImage>
#include <QTransform>

extern "C" {
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <mutex>
#include <new>
#include <set>
#include <thread>
#include <utility>

namespace montaz::media {
namespace {

constexpr std::size_t maxAnalyzedFrames = 100'000;
constexpr std::size_t maxCandidates = 2'000;
constexpr std::size_t maxCuts = 200;
constexpr std::int64_t maxPixels = 4096LL * 2304;
constexpr auto pixelLimit = "Klatka przekracza limit rozmiaru obrazu do wykrywania scen (9 437 184 piksele).";
constexpr auto analysisTimeout = std::chrono::minutes{2};
constexpr int columns = 8;
constexpr int rows = 6;

struct Color {
    float luma = 0;
    float blue = 0;
    float red = 0;
    int count = 0;
};

struct Thumbnail {
    core::PreciseTimeUs time;
    QImage image;
    std::array<Color, columns * rows> cells{};
    std::array<std::array<float, 8>, 3> histogram{};
};

struct Candidate {
    core::PreciseTimeUs time;
    double score;
    QImage before;
    QImage after;
};

Thumbnail thumbnail(SwsContext& scaler, const VideoFrame& frame, core::PreciseTimeUs time)
{
    const auto& original = *frame.image;
    if (original.width <= 0 || original.height <= 0 || std::int64_t{original.width} * original.height > maxPixels) {
        throw std::runtime_error(pixelLimit);
    }
    const auto longest = std::max(original.width, original.height);
    const int thumbWidth = std::max(columns, original.width * 72 / longest);
    const int thumbHeight = std::max(rows, original.height * 72 / longest);
    Thumbnail result{time, {}};
    const auto hdr = hdrTransfer(original.color_trc);
    if (hdr != core::HdrTransfer::None) {
        const auto mapped = render::mapHdrToRec709(original, {}, thumbWidth, thumbHeight, hdr);
        result.image = QImage(mapped->data[0], mapped->width, mapped->height, mapped->linesize[0],
                              QImage::Format_RGB32).convertToFormat(QImage::Format_RGB888);
    } else {
        auto scaled = makeFrame();
        scaled->format = AV_PIX_FMT_RGB24;
        scaled->width = thumbWidth;
        scaled->height = thumbHeight;
        scaled->colorspace = AVCOL_SPC_RGB;
        scaled->color_range = AVCOL_RANGE_JPEG;
        scaled->color_primaries = original.color_primaries;
        scaled->color_trc = original.color_trc;
        if (const auto status = sws_scale_frame(&scaler, scaled.get(), &original); status < 0) {
            throw std::runtime_error(avError("Zmniejszanie obrazu do wykrywania scen", status));
        }
        result.image = QImage(scaled->data[0], scaled->width, scaled->height, scaled->linesize[0],
                              QImage::Format_RGB888).copy();
    }
    if (result.image.isNull()) {
        throw std::bad_alloc();
    }
    if (frame.rotationDegrees != 0) {
        result.image = result.image.transformed(QTransform().rotate(frame.rotationDegrees));
        if (result.image.isNull()) {
            throw std::bad_alloc();
        }
    }
    const int width = result.image.width();
    const int height = result.image.height();
    const float weight = 1.0f / (width * height);
    const auto bin = [](float channel) { return std::clamp(static_cast<int>(channel * 8), 0, 7); };
    for (int y = 0; y < height; ++y) {
        const auto* line = result.image.constScanLine(y);
        for (int x = 0; x < width; ++x) {
            const float red = line[3 * x] / 255.0f;
            const float green = line[3 * x + 1] / 255.0f;
            const float blue = line[3 * x + 2] / 255.0f;
            const float luma = 0.2126f * red + 0.7152f * green + 0.0722f * blue;
            const float cb = (blue - luma) / 1.8556f;
            const float cr = (red - luma) / 1.5748f;
            auto& cell = result.cells[(y * rows / height) * columns + x * columns / width];
            cell.luma += luma;
            cell.blue += cb;
            cell.red += cr;
            ++cell.count;
            result.histogram[0][bin(luma)] += weight;
            result.histogram[1][bin(cb + 0.5f)] += weight;
            result.histogram[2][bin(cr + 0.5f)] += weight;
        }
    }
    for (auto& cell : result.cells) {
        if (cell.count > 0) {
            cell.luma /= cell.count;
            cell.blue /= cell.count;
            cell.red /= cell.count;
        }
    }
    return result;
}

double distance(const Thumbnail& a, const Thumbnail& b)
{
    double spatial = 0;
    for (std::size_t i = 0; i < a.cells.size(); ++i) {
        const auto& x = a.cells[i];
        const auto& y = b.cells[i];
        spatial += std::max(std::abs(x.luma - y.luma),
            0.8f * (std::abs(x.blue - y.blue) + std::abs(x.red - y.red)));
    }
    spatial /= a.cells.size();
    double distribution = 0;
    for (std::size_t channel = 0; channel < a.histogram.size(); ++channel) {
        for (std::size_t bin = 0; bin < a.histogram[channel].size(); ++bin) {
            distribution += std::abs(a.histogram[channel][bin] - b.histogram[channel][bin]);
        }
    }
    // Samo przesunięcie pikseli między kubełkami histogramu nie tworzy skoku.
    return std::min(1.0, 0.72 * spatial + 0.28 * std::min(2.5 * spatial, distribution / 6));
}

double cutScore(const Thumbnail* earlier, const Thumbnail& before, const Thumbnail& after,
                const Thumbnail* later, double threshold)
{
    const auto score = distance(before, after);
    if (score < threshold) {
        return 0;
    }
    const auto left = earlier ? distance(*earlier, before) : 0;
    const auto right = later ? distance(after, *later) : 0;
    // Po błysku obraz wraca w pobliże stanu sprzed skoku. Sprawdzamy oba brzegi błysku.
    const auto returnLimit = std::max(0.035, score * 0.28);
    if ((earlier && left >= score * 0.55 && distance(*earlier, after) <= returnLimit)
        || (later && right >= score * 0.55 && distance(before, *later) <= returnLimit)) {
        return 0;
    }
    // Cięcie powinno wyróżniać się na tle zwykłych zmian po obydwu jego stronach.
    return score >= 1.45 * std::max(left, right) + 0.018 ? score : 0;
}

QString previewUrl(const QImage& image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
        throw std::runtime_error("Nie można przygotować miniatury sceny.");
    }
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
}

bool matchesFramePoint(const VideoFrame& frame, const core::SourceFramePoint& point)
{
    return frame.pts == point.pts && frame.presentationPts == point.presentationPts
        && frame.presentationUs == point.timeUs;
}

core::PreciseTimeUs legacyCutTime(const core::Clip& clip, const core::ClipTrimTiming& timing,
                                 core::PreciseTimeUs pts, core::Rate fps)
{
    const auto anchor = clip.sourceAnchor.value_or(core::ClipSourceAnchor{clip.inUs, 0});
    const auto sourceUs = clip.frameRange ? clip.frameRange->in.timeUs
        + core::subtractPreciseTime(pts, timing.frameIn).wholeUs : pts.wholeUs;
    const auto fromAnchor = core::scalePreciseTime({sourceUs - anchor.inUs, {}},
        core::Rate(clip.rateDen, clip.rateNum));
    const auto elapsed = fromAnchor.wholeUs - anchor.elapsedUs;
    const auto offset = core::addSignedPreciseTime({elapsed, {}}, {fromAnchor.fraction.numerator() != 0, {}});
    const core::PreciseTimeUs start{clip.startUs, clip.startFraction};
    if (offset.wholeUs <= 0) {
        return start;
    }
    const auto firstFrameTime = core::addPreciseTime({clip.startUs, {}}, offset);
    const auto firstSceneFrame = core::frameIndexAtOrAfter(firstFrameTime, fps);
    // Starsze klipy przechowują całkowite przesunięcia. Popraw fazę zaokrąglenia
    // tylko wtedy, gdy nadal podzielimy przed tą samą klatką projektu.
    const auto down = offset.wholeUs % clip.rateDen;
    const auto up = clip.rateDen - down;
    for (const auto shift : {-down, up}) {
        if (shift < -2 || shift > 2) {
            continue;
        }
        const auto candidate = core::addSignedPreciseTime(core::addPreciseTime(start, offset), {shift, {}});
        if (core::frameIndexAtOrAfter(candidate, fps) == firstSceneFrame) {
            return candidate;
        }
    }
    return core::addPreciseTime(start, offset);
}

SceneAnalysisResult scan(const core::Clip& clip, const core::Source& source, core::Rate fps,
                         int sensitivity, int minimumMs, std::stop_token stop,
                         const std::function<void(int)>& progress)
{
    const auto stream = std::ranges::find(source.streams,
        clip.frameRange ? clip.frameRange->streamIndex : clip.streamIndex, &core::Stream::index);
    if (clip.track != core::TrackKind::Video || clip.freezeFrame || source.isStill
        || stream == source.streams.end() || stream->isAttachedPicture) {
        throw std::invalid_argument("Wybierz ruchome ujęcie na ścieżce V1.");
    }
    const core::PreciseTimeUs start{clip.startUs, clip.startFraction};
    const auto end = core::clipEndTime(clip);
    const auto duration = core::subtractPreciseTime(end, start);
    if (core::PreciseTimeUs{maxSceneDurationUs, {}} < duration) {
        throw std::invalid_argument("Wybierz ujęcie o długości do 30 minut na osi projektu.");
    }
    const auto file = checkSourceFile(source.path, source.fileStamp, true);
    if (!file.lease || !file.stamp) {
        throw SourceFileError(file.error.toStdString());
    }
    const auto timing = core::trimTimingForRate(clip, source, *stream);
    const core::Rate inverse(clip.rateDen, clip.rateNum);
    const auto sourceDuration = core::subtractPreciseTime(timing.sourceOut, timing.sourceIn);
    const bool roundedLegacy = !clip.trimTiming && !clip.reversed && clip.rateNum != clip.rateDen;
    const core::PreciseTimeUs minimum{minimumMs * 1'000LL, {}};
    if (duration < core::addPreciseTime(minimum, minimum)) {
        return {{}, file.stamp};
    }

    VideoReader reader;
    const auto opened = reader.openWithDecoder(source.path, stream->index, stop, {},
        [](const AVCodecParameters& parameters, AVRational timeBase) {
            if (std::int64_t{parameters.width} * parameters.height > maxPixels) {
                throw std::runtime_error(pixelLimit);
            }
            auto decoder = detail::openSoftwareDecoderWithFlags(parameters, timeBase, AV_CODEC_FLAG_COPY_OPAQUE);
            decoder->max_pixels = maxPixels;
            return decoder;
        });
    if (!opened) {
        throw std::runtime_error(opened.error);
    }
    // Indeksowana granica I/O rozróżnia klatki o tym samym PTS. Sekwencyjny odczyt
    // pozwala zweryfikować indeks bez trzymania pełnego indeksu ani dodatkowego dekodera.
    // Dojście do późnej granicy I nadal zajmuje czas z limitu całej analizy.
    const auto* range = clip.frameRange ? &*clip.frameRange : nullptr;
    auto read = range || timing.sourceIn == core::PreciseTimeUs{}
        ? reader.next() : reader.seekForSequentialRead(timing.sourceIn, stop);
    if (read.status == VideoReadStatus::BeforeFirstFrame) {
        read = reader.next();
    }
    const std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scaler(sws_alloc_context(), sws_freeContext);
    if (!scaler) {
        throw std::bad_alloc();
    }
    scaler->scaler = SWS_SCALE_AREA;

    std::deque<Thumbnail> window;
    std::vector<Candidate> candidates;
    const double threshold = std::lerp(0.45, 0.075, (sensitivity - 1) / 99.0);
    const auto collectCut = [&](const Thumbnail* earlier, const Thumbnail& before, const Thumbnail& after,
                                const Thumbnail* later) {
        if (!(timing.sourceIn < after.time && after.time < timing.sourceOut)) {
            return;
        }
        const auto score = cutScore(earlier, before, after, later, threshold);
        if (score == 0) {
            return;
        }
        // Wstecz wybieramy ostatni PTS ściśle wcześniejszy od granicy. Czas granicy
        // w źródle nadal wyznacza wyższy PTS, czyli koniec poprzedniego obrazu.
        const auto sourceOffset = clip.reversed ? core::subtractPreciseTime(timing.sourceOut, after.time)
                                                : core::subtractPreciseTime(after.time, timing.sourceIn);
        const auto cut = roundedLegacy ? legacyCutTime(clip, timing, after.time, fps)
            : core::addPreciseTime(start, core::scalePreciseTime(sourceOffset, inverse));
        if (core::subtractPreciseTime(cut, start) < minimum || core::subtractPreciseTime(end, cut) < minimum) {
            return;
        }
        if (candidates.size() == maxCandidates) {
            throw std::runtime_error("Ponad 2000 możliwych granic scen. Zmniejsz czułość lub wybierz krótsze ujęcie.");
        }
        candidates.push_back({cut, score, clip.reversed ? after.image : before.image,
            clip.reversed ? before.image : after.image});
    };
    const auto append = [&](Thumbnail next) {
        window.push_back(std::move(next));
        if (window.size() == 3) {
            collectCut(nullptr, window[0], window[1], &window[2]);
        } else if (window.size() == 4) {
            collectCut(&window[0], window[1], window[2], &window[3]);
            window.pop_front();
        }
    };

    std::optional<VideoFrame> pending;
    core::PreciseTimeUs pendingTime;
    std::size_t analyzed = 0;
    bool reachedRangeEnd = false;
    int reported = 0;
    for (; !stop.stop_requested() && read.status == VideoReadStatus::Frame; read = reader.next()) {
        auto& frame = *read.frame;
        if (range && frame.presentationIndex < range->in.presentationIndex) {
            continue;
        }
        if (range && frame.presentationIndex > range->out.presentationIndex) {
            reachedRangeEnd = true;
            break;
        }
        const bool lastRangeFrame = range && frame.presentationIndex == range->out.presentationIndex;
        if (!frame.presentationPts || !frame.presentationUs) {
            throw std::runtime_error("Brakuje czasu prezentacji klatki potrzebnego do wykrywania scen.");
        }
        if (range && (std::int64_t{frame.timeBase.num} * range->timeBaseDen
                != std::int64_t{frame.timeBase.den} * range->timeBaseNum
            || (frame.presentationIndex == range->in.presentationIndex && !matchesFramePoint(frame, range->in))
            || (lastRangeFrame && !matchesFramePoint(frame, range->out)))) {
            throw std::runtime_error("Klatki źródła nie zgadzają się z zapisanymi granicami klipu.");
        }
        const auto time = range ? core::addTimestampSpan(timing.frameIn, *range->in.presentationPts,
            *frame.presentationPts, range->timeBaseNum, range->timeBaseDen)
            : reader.indexedPresentationTime(*frame.presentationPts, *frame.presentationUs);
        if (pending && time < pendingTime) {
            throw std::runtime_error("Znaczniki PTS mają nieprawidłową kolejność.");
        }
        if (pending && pendingTime < time && timing.sourceIn < time) {
            if (pendingTime < timing.sourceIn) {
                // Klatka zaczęła się przed cięciem, ale jej obraz obejmuje początek ujęcia.
                ++analyzed;
            }
            append(thumbnail(*scaler, *pending, pendingTime));
        }
        if (!(time < timing.sourceOut)) {
            reachedRangeEnd = true;
            pending.reset();
            break;
        }
        if (!(time < timing.sourceIn) && ++analyzed > maxAnalyzedFrames) {
            throw std::runtime_error("Przekroczono limit 100 000 analizowanych klatek. Wybierz krótsze ujęcie.");
        }
        if ((frame.image->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) || frame.image->decode_error_flags) {
            throw std::runtime_error("Uszkodzona klatka w analizowanym źródle.");
        }
        // Wynik o równym PTS zastępuje poprzedni obraz z tego samego momentu.
        pending = std::move(frame);
        pendingTime = time;
        const auto position = std::max(core::PreciseTimeUs{}, core::subtractPreciseTime(time, timing.sourceIn));
        if (sourceDuration.wholeUs > 0) {
            const int percent = std::clamp(static_cast<int>(
                static_cast<double>(position.wholeUs) / sourceDuration.wholeUs * 97), 0, 97);
            if (percent > reported && progress) {
                progress(percent);
                reported = percent;
            }
        }
        if (lastRangeFrame) {
            reachedRangeEnd = true;
            break;
        }
    }
    if (stop.stop_requested()) {
        return {};
    }
    if (!reachedRangeEnd && read.status != VideoReadStatus::EndOfStream) {
        throw std::runtime_error(read.error.empty() ? "Czytnik obrazu nie zakończył analizy klipu." : read.error);
    }
    if (!reachedRangeEnd && range) {
        throw std::runtime_error("Źródło kończy się przed zapisaną granicą obrazu.");
    }
    if (pending) {
        append(thumbnail(*scaler, *pending, pendingTime));
    }
    if (window.size() >= 2) {
        collectCut(window.size() == 3 ? &window[0] : nullptr, window[window.size() - 2], window.back(), nullptr);
    }

    // Najsilniejsze granice mają pierwszeństwo. Podniesienie czułości dopuszcza
    // słabsze kandydatury, z zachowaniem tych samych odstępów i granic klipu.
    std::ranges::sort(candidates, [](const Candidate& a, const Candidate& b) {
        return a.score == b.score ? a.time < b.time : a.score > b.score;
    });
    std::set<core::PreciseTimeUs> boundaries{start, end};
    std::vector<SceneCut> cuts;
    for (const auto& candidate : candidates) {
        if (stop.stop_requested()) {
            return {};
        }
        const auto next = boundaries.lower_bound(candidate.time);
        const auto& previous = *std::prev(next);
        if (core::subtractPreciseTime(candidate.time, previous) < minimum
            || core::subtractPreciseTime(*next, candidate.time) < minimum) {
            continue;
        }
        const auto firstFrame = core::frameIndexAtOrAfter(candidate.time, fps);
        if (firstFrame == core::frameIndexAtOrAfter(previous, fps)
            || firstFrame == core::frameIndexAtOrAfter(*next, fps)) {
            continue;
        }
        if (cuts.size() == maxCuts) {
            throw std::runtime_error("Wykryto ponad 200 scen do podziału. Zwiększ minimalny czas ujęcia lub zmniejsz czułość.");
        }
        boundaries.insert(next, candidate.time);
        cuts.push_back({candidate.time, candidate.score, previewUrl(candidate.before), previewUrl(candidate.after)});
    }
    std::ranges::sort(cuts, std::less<core::PreciseTimeUs>{}, &SceneCut::time);
    return {std::move(cuts), file.stamp};
}

} // namespace

SceneAnalysisResult analyzeScenes(const core::Clip& clip, const core::Source& source,
    core::Rate fps, int sensitivity, int minimumMs, std::stop_token stop,
    const std::function<void(int)>& progress)
{
    if (stop.stop_requested()) {
        return {};
    }
    if (sensitivity < 1 || sensitivity > 100 || minimumMs < 1 || minimumMs > 60'000) {
        throw std::invalid_argument("Ustaw czułość 1–100 i minimalny czas ujęcia 1–60 000 ms.");
    }
    std::stop_source interrupt;
    const std::stop_callback forwardStop(stop, [&] { interrupt.request_stop(); });
    std::mutex mutex;
    std::condition_variable_any wake;
    const auto deadline = std::chrono::steady_clock::now() + analysisTimeout;
    const std::jthread timer([&](std::stop_token done) {
        std::unique_lock lock(mutex);
        wake.wait_until(lock, done, deadline, [] { return false; });
        if (!done.stop_requested()) {
            interrupt.request_stop();
        }
    });
    const auto timeout = [&] {
        return !stop.stop_requested() && (interrupt.stop_requested() || std::chrono::steady_clock::now() >= deadline);
    };
    try {
        auto result = scan(clip, source, fps, sensitivity, minimumMs, interrupt.get_token(), progress);
        if (!timeout()) {
            return result;
        }
    } catch (const std::exception&) {
        if (!timeout()) {
            throw;
        }
    }
    throw std::runtime_error("Analiza przekroczyła 2 minuty. Wybierz krótsze ujęcie.");
}

} // namespace montaz::media
