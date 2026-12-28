#include "preview/FrameWorker.h"
#include "preview/SourceResolver.h"
#include "gpu/VideoPass.h"

#include "core/Evaluate.h"
#include "core/ClipEdit.h"
#include "core/Time.h"
#include "media/FrameIndex.h"
#include "media/HdrColor.h"
#include "media/SourceFile.h"
#include "media/VideoReader.h"
#include "media/StillImage.h"
#include "render/BackgroundRemoval.h"
#include "render/CpuFrame.h"

#include <QDebug>
#include <QtEnvironmentVariables>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <list>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace montaz::preview {
namespace {

constexpr int maxPreviewEdge = 1920;
constexpr std::size_t maxOpenReaders = 2;
constexpr std::size_t maxBufferedFrames = 5;
// Budżet wyników obejmuje BGRA oraz osobną teksturę RGBA sceny Qt.
constexpr std::size_t maxBufferedSurfaces = 6;
constexpr std::size_t bufferedSurfaceBudget = 96ULL * 1024 * 1024;
constexpr std::size_t maxCachedFrames = 5;
constexpr std::size_t maxReversePredecessors = maxCachedFrames - 1;
constexpr std::size_t reverseFrameBytes = media::detail::previewFrameBudgetBytes / 8;
constexpr std::size_t previewBytes = 8ULL * maxPreviewEdge * maxPreviewEdge * 4;
static_assert(previewBytes < media::detail::previewFrameBudgetBytes);

using QueueClock = std::chrono::steady_clock;

bool queueDiagnosticsEnabled()
{
    static const bool enabled = qgetenv("MONTAZ_QUEUE_DIAGNOSTICS") == "1";
    return enabled;
}

void logSeekQueue(const FrameRequest& request, QueueClock::time_point enqueued,
                  QueueClock::time_point dequeued, bool reusedNeighbor)
{
    using std::chrono::duration_cast;
    using std::chrono::microseconds;
    qInfo("seek_queue generation=%llu revision=%llu enqueued_us=%lld dequeued_us=%lld wait_us=%lld reused_neighbor=%d",
          static_cast<unsigned long long>(request.generation),
          static_cast<unsigned long long>(request.revision),
          static_cast<long long>(duration_cast<microseconds>(enqueued.time_since_epoch()).count()),
          static_cast<long long>(duration_cast<microseconds>(dequeued.time_since_epoch()).count()),
          static_cast<long long>(duration_cast<microseconds>(dequeued - enqueued).count()),
          static_cast<int>(reusedNeighbor));
}

void checkSourceFrameSize(const AVFrame& image)
{
    // Budżet aplikacji na obrazy obejmuje klatkę źródłową przekazaną przez dekoder.
    // Wewnętrzne bufory referencyjne kodeka pozostają w kontekstach FFmpeg.
    if (!media::detail::frameFitsBudget(image, media::detail::previewFrameBudgetBytes - previewBytes)) {
        throw std::length_error("Rozmiar klatki źródłowej przekracza budżet pamięci podglądu.");
    }
}

struct ReaderEntry {
    std::filesystem::path path;
    int stream;
    std::size_t lane;
    std::optional<core::SourceFileStamp> stamp;
    media::VideoReader reader;

    ReaderEntry(const std::filesystem::path& sourcePath, int streamIndex, std::size_t videoLane,
                const std::optional<core::SourceFileStamp>& fileStamp)
        : path(sourcePath), stream(streamIndex), lane(videoLane), stamp(fileStamp)
    {}
};

bool sameSource(const FrameRequest& a, const FrameRequest& b)
{
    return a.source && b.source && a.revision == b.revision
        && a.fullResolution == b.fullResolution && a.quality == b.quality && a.proxy == b.proxy
        && a.videoDevice == b.videoDevice
        && a.source->path == b.source->path && a.source->stream.index == b.source->stream.index
        && a.source->fileStamp == b.source->fileStamp;
}

bool sameSourceFrame(const FrameRequest& a, const FrameRequest& b)
{
    return sameSource(a, b) && a.source->index == b.source->index;
}

struct PreviewRenderer {
    explicit PreviewRenderer(std::stop_token shutdown) : shutdown(shutdown) {}

    std::stop_token shutdown;
    std::shared_ptr<const core::Project> project;
    quint64 revision = 0;
    std::optional<core::ProjectEvaluator> evaluator;
    std::list<ReaderEntry> readers;
    std::shared_ptr<const ProxySource> activeProxy;
    bool proxyFailed = false;
    std::shared_ptr<ID3D11Device> videoDevice;
    struct VideoInput {
        gpu::D3D11Reader reader;
        gpu::StreamInput stream;
        std::optional<core::SourceFileStamp> stamp;
        QString failure;

        void close()
        {
            reader.close();
            stream = {};
            stamp.reset();
            failure.clear();
        }
    };
    VideoInput originalVideo;
    VideoInput proxyVideo;
    std::unique_ptr<gpu::VideoPass> videoPass;
    std::unique_ptr<gpu::CompositePass> compositePass;
    gpu::CompositeCounters completedComposites;
    [[nodiscard]] gpu::CompositeCounters compositeCounters() const noexcept;
    [[nodiscard]] gpu::CompositePass& compositor();
    std::uint64_t fullReadbacks = 0;
    void setVideoDevice(const std::shared_ptr<ID3D11Device>& device);
    bool prepareVideo(VideoInput& input, const gpu::StreamInput& stream,
                      const std::optional<core::SourceFileStamp>& stamp, std::stop_token request,
                      bool shareDelete = false);
    void switchProxy(const std::shared_ptr<const ProxySource>& proxy);
    std::optional<media::VideoFrame> readProxy(const FrameRequest& job,
        const montaz::cache::ProxyFrame& mapped, FrameResult& result, std::stop_token request,
        bool hardwareEligible);
    struct CachedFrame {
        FrameRequest job;
        FrameResult result;
    };
    std::list<CachedFrame> cache;
    std::optional<FrameRequest> reverseSource;
    media::PreviousFrames previous{maxReversePredecessors, reverseFrameBytes, {}};
    std::size_t largestOutput = 0;

    FrameResult renderRequest(const FrameRequest& job, std::stop_token request, bool paused);
    media::VideoReader& readerFor(const std::filesystem::path& path, int stream,
                                  std::stop_token request, bool shareDelete = false,
                                  const std::optional<core::SourceFileStamp>& stillStamp = {}, std::size_t lane = 0);
    std::optional<SourceIndexInfo> scanSource(const FrameRequest& job, std::stop_token request,
                                             bool& done);
    std::optional<SourceRangeResult> readRangeEdge(const SourceRangeRequest& job,
                                                   std::stop_token request);
    TrimPreview readTrim(const TrimRequest& job, std::stop_token request);
    void trimCache(std::size_t reserve, std::size_t remainingFrames);
};

gpu::CompositeCounters PreviewRenderer::compositeCounters() const noexcept
{
    auto total = completedComposites;
    if (compositePass) {
        const auto active = compositePass->counters();
        total.submittedFrames += active.submittedFrames;
        total.captionUploads += active.captionUploads;
        total.captionUploadBytes += active.captionUploadBytes;
        total.submissionTime += active.submissionTime;
    }
    return total;
}

gpu::CompositePass& PreviewRenderer::compositor()
{
    if (!compositePass) {
        compositePass = std::make_unique<gpu::CompositePass>(videoDevice.get());
    }
    return *compositePass;
}

void PreviewRenderer::setVideoDevice(const std::shared_ptr<ID3D11Device>& device)
{
    if (videoDevice != device) {
        originalVideo.close();
        proxyVideo.close();
        videoPass.reset();
        completedComposites = compositeCounters();
        compositePass.reset();
        videoDevice = device;
        if (device) {
            cache.clear();
            previous.frames.clear();
        }
    }
}

bool PreviewRenderer::prepareVideo(VideoInput& input, const gpu::StreamInput& stream,
    const std::optional<core::SourceFileStamp>& stamp, std::stop_token request, bool shareDelete)
{
    if (stream == input.stream && stamp == input.stamp) {
        return input.failure.isEmpty();
    }
    input.stream = stream;
    input.stamp = stamp;
    input.failure.clear();
    const auto opened = input.reader.open(stream.path, stream.index,
        gpu::D3D11Options{.device = videoDevice.get(), .primaryPreviewIndex = true, .openRequest = request,
                          .shareDelete = shareDelete},
        shutdown);
    if (!opened) {
        if (request.stop_requested() || shutdown.stop_requested()) {
            input.close();
        } else {
            input.failure = QString::fromStdString(opened.error);
        }
    }
    return bool(opened);
}

media::VideoReader& PreviewRenderer::readerFor(const std::filesystem::path& path, int stream,
                                               std::stop_token request, bool shareDelete,
                                               const std::optional<core::SourceFileStamp>& stillStamp, std::size_t lane)
{
    const auto found = std::ranges::find_if(readers, [&](const ReaderEntry& entry) {
        return entry.path == path && entry.stream == stream && entry.lane == lane && entry.stamp == stillStamp;
    });
    if (found != readers.end()) {
        readers.splice(readers.begin(), readers, found);
        return readers.front().reader;
    }

    const auto limit = project && !project->videoTransitions.empty() ? 4
        : project && project->hasVideoLayers() ? 3 : maxOpenReaders;
    while (readers.size() >= limit) {
        readers.pop_back();
    }
    // W razie błędu otwarcia czytnik nie trafia do puli.
    std::list<ReaderEntry> opening;
    const auto file = stillStamp ? media::checkSourceFile(path, stillStamp, true) : media::SourceFile{};
    if (stillStamp && !file.stamp) {
        throw media::SourceFileError(file.error.toStdString());
    }
    auto& reader = opening.emplace_front(path, stream, lane, stillStamp).reader;
    const auto opened = reader.openInterruptibly(path, stream, shutdown, request, true, shareDelete);
    if (!opened) {
        throw std::runtime_error(opened.error);
    }
    readers.splice(readers.begin(), opening);
    return reader;
}

void PreviewRenderer::switchProxy(const std::shared_ptr<const ProxySource>& proxy)
{
    if (activeProxy == proxy) {
        return;
    }
    if (activeProxy) {
        readers.remove_if([&](const ReaderEntry& entry) { return entry.path == activeProxy->path; });
    }
    proxyVideo.close();
    activeProxy = proxy;
    proxyFailed = false;
}

std::optional<media::VideoFrame> PreviewRenderer::readProxy(const FrameRequest& job,
    const montaz::cache::ProxyFrame& mapped, FrameResult& result, std::stop_token request,
    bool hardwareEligible)
{
    const auto& proxy = *job.proxy;
    if (!proxyFailed) {
        try {
            media::requireSourceFile(proxy.original, core::SourceAvailability::Unknown, proxy.originalStamp);
            const auto checked = media::checkSourceFile(proxy.path, proxy.proxyStamp, true);
            if (!checked.lease) {
                throw std::runtime_error("Kopia robocza zmieniła się lub została usunięta.");
            }
            const auto timeUs = proxy.map.proxyTimeUs(mapped.sourceIndex);
            const auto matches = [&](const media::VideoReadResult& read) {
                return read.frame && read.frame->image
                    && read.frame->presentationIndex == std::uint64_t(mapped.proxyIndex)
                    && read.frame->presentationUs == timeUs && !read.frame->image->decode_error_flags
                    && !(read.frame->image->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD));
            };
            const gpu::StreamInput stream{proxy.path, 0};
            media::VideoReadResult decoded{media::VideoReadStatus::NoData, {}, {}};
            if (hardwareEligible && job.videoDevice) {
                if (prepareVideo(proxyVideo, stream, proxy.proxyStamp, request, true)) {
                    decoded = proxyVideo.reader.seekByIndex(mapped.proxyIndex, gpu::D3D11Output::Surface, request);
                    if (!request.stop_requested() && !shutdown.stop_requested() && !matches(decoded)) {
                        proxyVideo.reader.close();
                        proxyVideo.failure = FrameWorker::tr("Odczyt D3D11 kopii nie zgadza się z mapą klatek.");
                    }
                }
                result.surfaceFallback = proxyVideo.failure.isEmpty()
                    ? QString::fromStdString(proxyVideo.reader.fallbackReason()) : proxyVideo.failure;
            }
            if (!matches(decoded) && !request.stop_requested() && !shutdown.stop_requested()) {
                decoded = readerFor(proxy.path, 0, request, true).seekByIndex(mapped.proxyIndex, request);
            }
            if (request.stop_requested() || shutdown.stop_requested()) {
                return {};
            }
            if (!matches(decoded)) {
                throw std::runtime_error("Nie można odczytać obrazu z kopii roboczej.");
            }
            const auto stamp = [](auto value) -> std::optional<std::int64_t> {
                if (value == montaz::cache::ProxyFrame::missing) {
                    return {};
                }
                return value;
            };
            auto& frame = *decoded.frame;
            frame.presentationIndex = mapped.sourceIndex;
            frame.pts = stamp(mapped.sourcePts);
            frame.presentationPts = stamp(mapped.presentationPts);
            frame.presentationUs = stamp(mapped.sourceTimeUs);
            frame.timeBase = {proxy.map.sourceTimeBaseNum, proxy.map.sourceTimeBaseDen};
            frame.streamIndex = proxy.map.sourceStreamIndex;
            frame.rotationDegrees = 0;
            result.usedProxy = true;
            result.gpuStream = stream;
            result.gpuStreamStamp = proxy.proxyStamp;
            return std::move(decoded.frame);
        } catch (const std::exception&) {
            if (request.stop_requested() || shutdown.stop_requested()) {
                return {};
            }
            readers.remove_if([&](const ReaderEntry& entry) { return entry.path == proxy.path; });
            proxyVideo.close();
            proxyFailed = true;
        }
    }
    result.failedProxy = job.proxy;
    return {};
}

void PreviewRenderer::trimCache(std::size_t reserve, std::size_t remainingFrames)
{
    auto available = media::detail::previewFrameBudgetBytes - reserve;
    auto it = cache.begin();
    for (; it != cache.end() && remainingFrames > 0; ++it, --remainingFrames) {
        const auto bytes = static_cast<std::size_t>(it->result.image.sizeInBytes());
        if (bytes > available) {
            break;
        }
        available -= bytes;
    }
    cache.erase(it, cache.end());
}

QSize displaySize(int width, int height, AVRational sar, const core::Stream& stream, int rotation)
{
    const double ratio = sar.num > 0 && sar.den > 0 ? double(sar.num) / sar.den
        : stream.sarNum > 0 && stream.sarDen > 0 ? double(stream.sarNum) / stream.sarDen : 1.0;
    const double angle = (rotation % 360) * (std::acos(-1.0) / 180.0);
    const double c = std::abs(std::cos(angle));
    const double s = std::abs(std::sin(angle));
    const double w = width * ratio;
    const double h = height;
    const auto dimension = [](double pixels) {
        if (pixels > std::numeric_limits<int>::max()) {
            throw std::length_error("Rozmiar oryginału przekracza zakres podglądu.");
        }
        return std::max(1, static_cast<int>(std::ceil(pixels - 1e-8)));
    };
    return {dimension(w * c + h * s), dimension(w * s + h * c)};
}

QSize originalSize(const media::VideoFrame& frame, const core::Stream& stream, int rotation)
{
    return displaySize(frame.image->width, frame.image->height, frame.image->sample_aspect_ratio,
                       stream, rotation);
}

void describeSource(FrameResult& result, const media::VideoFrame& frame,
                    const std::filesystem::path& path)
{
    result.sourceIndex = static_cast<std::int64_t>(frame.presentationIndex);
    result.sourcePts = frame.pts;
    result.sourcePresentationPts = frame.presentationPts;
    result.sourceTimeUs = frame.presentationUs;
    result.sourceTimeBaseNum = frame.timeBase.num;
    result.sourceTimeBaseDen = frame.timeBase.den;
    result.sourceName = QString::fromStdWString(path.filename().wstring());
}

std::optional<SourceIndexInfo> PreviewRenderer::scanSource(const FrameRequest& job,
                                                          std::stop_token request, bool& done)
{
    media::requireSourceFile(job.source->path, job.source->availability, job.source->fileStamp);
    const auto stillStamp = media::isStillImagePath(job.source->path) ? job.source->fileStamp : std::nullopt;
    auto& reader = readerFor(job.source->path, job.source->stream.index, request, false, stillStamp);
    auto count = reader.indexedFrameCount();
    if (!count) {
        const auto status = reader.extendIndex(8, request);
        done = status != media::VideoReadStatus::Frame && status != media::VideoReadStatus::Cancelled;
        count = reader.indexedFrameCount();
    }
    if (count) {
        done = true;
        return SourceIndexInfo{job.revision, job.generation, *count};
    }
    return std::nullopt;
}

std::optional<SourceRangeResult> PreviewRenderer::readRangeEdge(const SourceRangeRequest& job,
                                                              std::stop_token request)
{
    SourceRangeResult result{.token = job.token};
    try {
        if (job.trim) {
            result.trim = readTrim(*job.trim, request);
            return result;
        }
        const auto& target = job.target;
        media::requireSourceFile(target.path, target.availability, target.fileStamp);
        auto& reader = readerFor(target.path, target.stream.index, request);
        result.count = reader.indexedFrameCount();
        if (job.last && !result.count) {
            const auto status = reader.extendIndex(8, request);
            if (status == media::VideoReadStatus::Frame || status == media::VideoReadStatus::Cancelled) {
                return std::nullopt;
            }
            result.count = reader.indexedFrameCount();
        }
        if (job.last && result.count.value_or(0) == 0) {
            throw std::runtime_error("Nie można ustalić ostatniej klatki źródła.");
        }
        const auto index = job.last ? *result.count - 1 : target.index;
        result.index = index;
        if (job.needThumbnail) {
            const auto read = reader.seekByIndex(index, request);
            if (!read.frame) {
                throw std::runtime_error(read.error.empty()
                    ? "Brak zdekodowanej klatki dla miniatury." : read.error);
            }
            const auto& frame = *read.frame;
            result.timeBaseNum = frame.timeBase.num;
            result.timeBaseDen = frame.timeBase.den;
            if (frame.presentationUs) {
                result.point = core::SourceFramePoint{frame.presentationIndex, frame.pts,
                    frame.presentationPts, *frame.presentationUs};
            }

            constexpr int edge = 160;
            const auto reserve = media::detail::frameStorageBytes(*frame.image) + largestOutput
                + edge * edge * 16;
            if (reserve >= media::detail::previewFrameBudgetBytes) {
                throw std::length_error("Obraz przekracza budżet pamięci miniatur.");
            }
            const auto predecessorBytes = [&] {
                std::size_t sum = 0;
                for (const auto& prior : previous.frames) {
                    sum += media::detail::frameStorageBytes(*prior.image);
                }
                return sum;
            }();
            if (predecessorBytes > media::detail::previewFrameBudgetBytes - reserve) {
                previous.frames.clear();
            }
            trimCache(reserve + (previous.frames.empty() ? 0 : predecessorBytes),
                      maxCachedFrames - 1 - previous.frames.size());
            const QSize size = originalSize(frame, target.stream, frame.rotationDegrees)
                .scaled(edge, edge, Qt::KeepAspectRatio);
            core::FramePlan plan{};
            plan.profile.width = std::max(1, size.width());
            plan.profile.height = std::max(1, size.height());
            core::PlannedClip clip{.track = core::TrackKind::Video, .stream = target.stream,
                                   .rate = core::Rate(1, 1)};
            plan.video = core::PlannedVideo{std::move(clip),
                {frame.image->width, frame.image->height, frame.rotationDegrees}, {}};
            const auto pixels = render::renderCpuFrame(plan, frame);
            result.thumbnail = QImage(pixels.pixels.data(), pixels.width, pixels.height,
                                      pixels.stride, QImage::Format_RGB32).copy();
            if (result.thumbnail.isNull()) {
                throw std::runtime_error("Brak pamięci na miniaturę.");
            }
        }
        if (job.out) {
            const auto after = reader.boundaryAfter(index, request);
            result.count = reader.indexedFrameCount();
            if (after.entry && after.entry->presentationUs) {
                const auto& entry = *after.entry;
                result.point = core::SourceFramePoint{entry.presentationIndex, entry.pts,
                    entry.bestEffortTimestamp ? entry.bestEffortTimestamp : entry.pts,
                    *entry.presentationUs};
                result.timeBaseNum = entry.timeBase.num;
                result.timeBaseDen = entry.timeBase.den;
            }
            if (!after.boundary) {
                throw std::runtime_error(after.error.empty()
                    ? "Nie można ustalić granicy prezentacji po O." : after.error);
            }
            result.end = core::SourceFrameEnd{after.boundary->pts, after.boundary->timeUs};
        }
        if (!result.point) {
            throw std::runtime_error("Brak wiarygodnego czasu prezentacji klatki.");
        }
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
    }
    return result;
}

TrimPreview PreviewRenderer::readTrim(const TrimRequest& job, std::stop_token stop)
{
    const auto& base = *job.project;
    const core::Clip* clip = core::trimVideoClip(base, job.clipId, true);
    if (!clip) {
        throw std::invalid_argument("Zaznacz klip obrazu lub jego dźwięk.");
    }

    const auto sourceFor = [&base](const core::Clip& item) -> const core::Source& {
        const auto key = QByteArray::fromStdString(item.sourceId).toLower();
        const auto source = std::ranges::find_if(base.sources, [&key](const core::Source& entry) {
            return QByteArray::fromStdString(entry.id).toLower() == key;
        });
        return *source;
    };
    const auto mediaFor = [&sourceFor](const core::Clip& item) {
        const auto& source = sourceFor(item);
        return SourceFrameTarget{source.path,
            *std::ranges::find(source.streams, item.streamIndex, &core::Stream::index), 0,
            source.availability, source.fileStamp};
    };
    const auto target = mediaFor(*clip);
    media::requireSourceFile(target.path, target.availability, target.fileStamp);
    auto& reader = readerFor(target.path, target.stream.index, stop);
    const auto timing = core::trimTiming(*clip, sourceFor(*clip), target.stream);
    const auto point = [](const media::FrameIndexEntry& entry) {
        if (!entry.presentationUs) {
            throw std::runtime_error("Brak wiarygodnego PTS klatki źródła.");
        }
        return core::SourceFramePoint{entry.presentationIndex, entry.pts,
            entry.bestEffortTimestamp ? entry.bestEffortTimestamp : entry.pts, *entry.presentationUs};
    };
    const auto boundary = [stop](media::VideoReader& input, std::int64_t index) {
        if (index < 0) {
            throw std::invalid_argument("Granica jest przed pierwszą klatką źródła.");
        }
        auto value = input.boundaryAfter(static_cast<std::uint64_t>(index), stop);
        if (!value.entry || !value.boundary) {
            throw std::runtime_error(value.error.empty()
                ? "Granica jest poza źródłem lub brakuje jej PTS." : value.error);
        }
        return value;
    };
    const auto frameTime = [&point](media::VideoReader& input, const media::FrameIndexEntry& entry) {
        const auto frame = point(entry);
        if (!frame.presentationPts) {
            throw std::runtime_error("Brak wiarygodnego PTS klatki źródła.");
        }
        return input.indexedPresentationTime(*frame.presentationPts, frame.timeUs);
    };
    const auto indexAt = [stop](media::VideoReader& input, core::PreciseTimeUs time, bool before) {
        const auto read = input.seekAtBoundary(time, before, stop);
        if (read.frame) {
            return static_cast<std::int64_t>(read.frame->presentationIndex);
        }
        if (read.status == media::VideoReadStatus::BeforeFirstFrame) {
            return std::int64_t{0};
        }
        if (read.status == media::VideoReadStatus::EndOfStream && input.indexedFrameCount().value_or(0) > 0) {
            return *input.indexedFrameCount() - 1;
        }
        throw std::runtime_error(read.error.empty()
            ? "Nie można odczytać klatki przy granicy." : read.error);
    };
    const auto firstIndex = [&](const core::Clip& item, const core::ClipTrimTiming& time,
                                media::VideoReader& input) {
        if (item.frameRange && time.sourceIn == time.frameIn) {
            return static_cast<std::int64_t>(item.frameRange->in.presentationIndex);
        }
        return indexAt(input, time.sourceIn, false);
    };
    const auto lastIndex = [&](const core::Clip& item, const core::ClipTrimTiming& time,
                               media::VideoReader& input) {
        if (item.frameRange) {
            const auto& range = *item.frameRange;
            const auto end = core::addTimestampSpan(time.frameIn, *range.in.presentationPts,
                range.end.pts, range.timeBaseNum, range.timeBaseDen);
            if (time.sourceOut == end) {
                return static_cast<std::int64_t>(range.out.presentationIndex);
            }
        }
        return indexAt(input, time.sourceOut, true);
    };

    TrimPreview result;
    result.first = firstIndex(*clip, timing, reader);
    result.last = lastIndex(*clip, timing, reader);
    const auto baseFirst = result.first;
    const auto baseLast = result.last;
    if (job.action != TrimRequest::Inspect) {
        try {
            auto first = baseFirst;
            auto last = baseLast;
            const bool start = job.edge == core::TrimEdge::Start;
            const bool sourceStart = start != clip->reversed;
            bool changeStart = sourceStart;
            bool changeEnd = !sourceStart;
            if (job.action == TrimRequest::Step) {
                const int direction = clip->reversed ? -job.direction : job.direction;
                if (sourceStart) {
                    const auto time = frameTime(reader, *boundary(reader, first).entry);
                    first += direction < 0 && time < timing.sourceIn ? 0 : direction;
                } else {
                    const auto edge = boundary(reader, last).boundary;
                    const auto time = reader.indexedPresentationTime(edge->pts, edge->timeUs);
                    last += direction > 0 && timing.sourceOut < time ? 0 : direction;
                }
            } else if (job.action == TrimRequest::Frames) {
                first = job.first;
                last = job.last;
                changeStart = first != baseFirst;
                changeEnd = last != baseLast;
            } else {
                const core::PreciseTimeUs oldStart{clip->startUs, clip->startFraction};
                const auto oldEnd = core::clipEndTime(*clip);
                core::PreciseTimeUs low = start ? core::PreciseTimeUs{} : oldStart;
                core::PreciseTimeUs high = start ? oldEnd
                    : core::PreciseTimeUs{std::numeric_limits<core::TimeUs>::max(), {}};
                const auto layer = core::detail::videoLayerOf(base, clip->id);
                const auto& lane = layer ? base.videoLayers[*layer] : base.clips;
                for (const auto& neighbor : lane) {
                    const bool linkedTrack = clip->linkId && neighbor.track == core::TrackKind::Original;
                    if ((neighbor.track != core::TrackKind::Video && !linkedTrack)
                        || neighbor.id == clip->id || (clip->linkId && neighbor.linkId == clip->linkId)) {
                        continue;
                    }
                    const core::PreciseTimeUs neighborStart{neighbor.startUs, neighbor.startFraction};
                    if (start && neighborStart < oldStart) {
                        low = std::max(low, core::clipEndTime(neighbor));
                    } else if (!start && oldStart < neighborStart) {
                        high = std::min(high, neighborStart);
                    }
                }
                const auto requested = std::clamp(core::PreciseTimeUs{job.dragTimeUs, {}}, low, high);
                const auto origin = start ? oldStart : oldEnd;
                const auto sourceOrigin = sourceStart ? timing.sourceIn : timing.sourceOut;
                const auto delta = core::scalePreciseTime(core::subtractPreciseTime(requested, origin),
                                                          core::Rate(clip->rateNum, clip->rateDen));
                const auto sourceTime = clip->reversed ? core::subtractPreciseTime(sourceOrigin, delta)
                    : core::addSignedPreciseTime(sourceOrigin, delta);
                if (sourceStart) {
                    first = std::min(baseLast, indexAt(reader, sourceTime, false));
                } else {
                    last = std::max(baseFirst, indexAt(reader, sourceTime, true));
                }
            }
            const auto apply = [&](std::int64_t from, std::int64_t through) {
                if (from > through) {
                    throw std::invalid_argument("Pozostaw co najmniej jedną klatkę źródła.");
                }
                const auto in = *boundary(reader, from).entry;
                const auto out = boundary(reader, through);
                const core::FrameRange frames{clip->streamIndex, in.timeBase.num, in.timeBase.den,
                    point(in), point(*out.entry), {out.boundary->pts, out.boundary->timeUs}};
                return core::trimClip(base, job.clipId, {frames, changeStart, changeEnd},
                                      job.animationOriginal.get());
            };
            auto edit = apply(first, last);
            if (!edit.error.empty() && job.action == TrimRequest::Drag
                && ((sourceStart && first < baseFirst) || (!sourceStart && last > baseLast))) {
                // Po ograniczeniu celu do sąsiada najbliższa granica indeksu
                // może wypaść jeszcze po niewłaściwej stronie styku.
                first += sourceStart;
                last -= !sourceStart;
                edit = apply(first, last);
            }
            if (!edit.error.empty()) {
                throw std::invalid_argument(edit.error);
            }
            if (edit.project) {
                result.candidate = std::move(edit.project);
                result.first = first;
                result.last = last;
            }
        } catch (const std::exception& error) {
            result.notice = QString::fromUtf8(error.what());
        }
    }

    const auto& shown = result.candidate ? *result.candidate : base;
    clip = core::trimVideoClip(shown, job.clipId, true);
    const bool start = job.edge == core::TrimEdge::Start;
    const bool sourceStart = start != clip->reversed;
    const auto cut = start ? core::PreciseTimeUs{clip->startUs, clip->startFraction}
                           : core::clipEndTime(*clip);
    const auto shownTiming = core::trimTiming(*clip, sourceFor(*clip), target.stream);
    const auto keptIndex = sourceStart ? result.first : result.last;
    const auto kept = boundary(reader, keptIndex);
    const auto keptTime = frameTime(reader, *kept.entry);
    const auto keptEnd = reader.indexedPresentationTime(kept.boundary->pts, kept.boundary->timeUs);
    const bool atSourceEdge = sourceStart
        ? result.first == 0 && !(keptTime < shownTiming.sourceIn)
        : !kept.boundary->nextFrame && !(shownTiming.sourceOut < keptEnd);
    result.sourceCount = reader.indexedFrameCount().value_or(-1);

    const auto thumbnail = [&](const core::Clip& item, std::int64_t index) {
        auto source = mediaFor(item);
        source.index = index;
        const auto image = readRangeEdge({0, std::move(source), false, false, true}, stop);
        if (!image || image->thumbnail.isNull()) {
            throw std::runtime_error(image ? image->error.toStdString()
                                           : "Nie można odczytać klatki przy cięciu.");
        }
        return image->thumbnail;
    };
    const auto label = [](std::int64_t index) {
        return QObject::tr("Klatka %1").arg(static_cast<qlonglong>(index + 1));
    };
    const auto gap = QObject::tr("Przerwa");
    const auto limit = sourceStart ? QObject::tr("Początek źródła") : QObject::tr("Koniec źródła");
    auto& keptImage = start ? result.after : result.before;
    auto& keptLabel = start ? result.afterLabel : result.beforeLabel;
    auto& otherImage = start ? result.before : result.after;
    auto& otherLabel = start ? result.beforeLabel : result.afterLabel;
    if (sourceStart ? shownTiming.sourceIn < keptTime : keptEnd < shownTiming.sourceOut) {
        keptLabel = gap;
    } else {
        keptImage = thumbnail(*clip, keptIndex);
        keptLabel = label(keptIndex);
    }
    if (atSourceEdge) {
        keptLabel += QStringLiteral(" · ") + limit;
    }
    otherLabel = gap;
    const auto layer = core::detail::videoLayerOf(shown, job.clipId);
    const auto& lane = layer ? shown.videoLayers[*layer] : shown.clips;
    for (const auto& neighbor : lane) {
        if (&neighbor == clip || neighbor.track != core::TrackKind::Video) {
            continue;
        }
        const auto adjacent = start ? core::clipEndTime(neighbor)
                                    : core::PreciseTimeUs{neighbor.startUs, neighbor.startFraction};
        if (adjacent != cut) {
            continue;
        }
        const auto adjacentSource = mediaFor(neighbor);
        media::requireSourceFile(adjacentSource.path, adjacentSource.availability, adjacentSource.fileStamp);
        auto& input = readerFor(adjacentSource.path, adjacentSource.stream.index, stop);
        const auto time = core::trimTiming(neighbor, sourceFor(neighbor), adjacentSource.stream);
        const bool sourceEnd = start != neighbor.reversed;
        const auto index = sourceEnd ? lastIndex(neighbor, time, input) : firstIndex(neighbor, time, input);
        const auto frame = boundary(input, index);
        const auto frameEnd = input.indexedPresentationTime(frame.boundary->pts, frame.boundary->timeUs);
        if (sourceEnd ? frameEnd < time.sourceOut : time.sourceIn < frameTime(input, *frame.entry)) {
            break;
        }
        otherImage = thumbnail(neighbor, index);
        otherLabel = label(index);
        break;
    }
    return result;
}

FrameResult PreviewRenderer::renderRequest(const FrameRequest& job, std::stop_token request, bool paused)
{
    const auto quality = job.quality.value_or(PreviewQuality::Full);
    FrameResult result{.timeUs = job.timeUs, .revision = job.revision, .generation = job.generation,
                       .projectIndex = job.projectIndex,
                       .quality = quality == PreviewQuality::Auto ? PreviewQuality::Full : quality};
    try {
        if (request.stop_requested() || shutdown.stop_requested()) {
            return result;
        }
        const bool transitioning = !job.source && job.project && !job.project->videoTransitions.empty();
        const bool layered = !job.source && job.project && (job.project->hasVideoLayers() || transitioning);
        if (job.source) {
            const bool hdr = media::hdrTransfer(job.source->stream.color) != core::HdrTransfer::None;
            setVideoDevice(hdr ? nullptr : job.videoDevice);
            switchProxy(hdr ? nullptr : job.proxy);
        }
        if (layered && job.videoDevice) {
            result.surfaceFallback = transitioning ? FrameWorker::tr("Przejścia są komponowane przez CPU.")
                : FrameWorker::tr("Ścieżki V2 i V3 są komponowane przez CPU.");
        }
        if (job.source) {
            media::requireSourceFile(job.source->path, job.source->availability, job.source->fileStamp);
        }
        if (!job.fullResolution && !job.source) {
            cache.clear();
        }
        if (reverseSource && !sameSource(job, *reverseSource)) {
            previous.frames.clear();
            reverseSource.reset();
        }

        const auto cached = transitioning || job.proxy || job.videoDevice ? cache.end() : std::ranges::find_if(cache, [&job](const CachedFrame& entry) {
            const auto& other = entry.job;
            if (other.fullResolution != job.fullResolution || other.quality != job.quality
                || other.source.has_value() != job.source.has_value()) {
                return false;
            }
            if (job.source) {
                return sameSourceFrame(job, other);
            }
            return job.project == other.project && job.revision == other.revision
                && job.timeUs == other.timeUs && job.bypassEffectsClipId == other.bypassEffectsClipId;
        });
        if (cached != cache.end()) {
            if (!job.source && !cached->result.sourceId.isEmpty()) {
                const auto source = std::ranges::find(job.project->sources,
                    cached->result.sourceId.toStdString(), &core::Source::id);
                if (source != job.project->sources.end()) {
                    media::requireSourceFile(source->path, source->availability,
                        source->fileStamp ? source->fileStamp : source->stillFileStamp);
                }
            }
            result = cached->result;
            result.generation = job.generation;
            result.revision = job.revision;
            result.projectIndex = job.projectIndex;
            if (job.source) {
                const auto stillStamp = media::isStillImagePath(job.source->path)
                    ? job.source->fileStamp : std::nullopt;
                auto& reader = readerFor(job.source->path, job.source->stream.index, request, false, stillStamp);
                result.sourceFrameCount = reader.indexedFrameCount();
                result.sourceEndUs = reader.indexedEndUs();
            }
            cache.splice(cache.begin(), cache, cached);
            return result;
        }

        core::FramePlan plan{};
        std::optional<media::VideoFrame> sourceFrame;
        const auto readVideo = [&](const gpu::StreamInput& input,
                                   const std::optional<core::SourceFileStamp>& stamp, auto&& read) {
            if (!job.videoDevice || !prepareVideo(originalVideo, input, stamp, request)) {
                if (job.videoDevice) {
                    result.surfaceFallback = originalVideo.failure;
                }
                return media::VideoReadResult{media::VideoReadStatus::NoData, {}, {}};
            }
            auto& videoReader = originalVideo.reader;
            const auto transfers = videoReader.readbackCount();
            auto decoded = read();
            fullReadbacks += videoReader.readbackCount() - transfers;
            result.surfaceFallback = QString::fromStdString(videoReader.fallbackReason());
            return decoded;
        };
        if (job.source) {
            const auto& source = *job.source;
            if (source.index < 0) {
                throw std::invalid_argument("Numer klatki źródła jest ujemny.");
            }
            const bool still = media::isStillImagePath(source.path);
            const bool hdr = media::hdrTransfer(source.stream.color) != core::HdrTransfer::None;
            if (!still && !hdr && job.proxy && source.path == job.proxy->original
                && source.stream.index == job.proxy->map.sourceStreamIndex
                && !job.proxy->map.frames.empty()) {
                const auto count = static_cast<std::int64_t>(job.proxy->map.frames.size());
                const auto& mapped = job.proxy->map.frames[std::min(source.index, count - 1)];
                if (mapped.sourceTimeUs != montaz::cache::ProxyFrame::missing
                    && (mapped.sourceIndex < count - 1 || job.proxy->endUs)) {
                    sourceFrame = readProxy(job, mapped, result, request, true);
                    if (sourceFrame) {
                        result.sourceFrameCount = count;
                        result.sourceEndUs = job.proxy->endUs;
                    }
                }
            }
            if (request.stop_requested() || shutdown.stop_requested()) {
                return result;
            }
            if (!still && !hdr && !sourceFrame) {
                auto decoded = readVideo({source.path, source.stream.index}, source.fileStamp, [&] {
                    auto& videoReader = originalVideo.reader;
                    auto read = videoReader.seekByIndex(source.index, gpu::D3D11Output::Surface, request);
                    result.sourceFrameCount = videoReader.indexedFrameCount();
                    result.sourceEndUs = videoReader.indexedEndUs();
                    if (read.status == media::VideoReadStatus::EndOfStream
                        && result.sourceFrameCount.value_or(0) > 0) {
                        read = videoReader.seekByIndex(*result.sourceFrameCount - 1,
                                                       gpu::D3D11Output::Surface, request);
                    }
                    return read;
                });
                if (decoded.status == media::VideoReadStatus::Cancelled
                    || request.stop_requested() || shutdown.stop_requested()) {
                    return result;
                }
                sourceFrame = std::move(decoded.frame);
            }
            if (!sourceFrame) {
                auto& reader = readerFor(source.path, source.stream.index, request, false,
                                         still ? source.fileStamp : std::nullopt);
                const auto backed = std::ranges::find(previous.frames,
                    static_cast<std::uint64_t>(source.index), &media::VideoFrame::presentationIndex);
                media::VideoReadResult read{media::VideoReadStatus::Frame, {}, {}};
                if (backed != previous.frames.end()) {
                    read.frame = std::move(*backed);
                    previous.frames.erase(backed);
                } else if (job.stepDirection < 0) {
                    // Poprzednicy zajmują te same miejsca co gotowe obrazy RGB.
                    cache.clear();
                    previous.frames.clear();
                    reverseSource = job;
                    const auto pixels = std::int64_t{source.stream.width} * source.stream.height;
                    previous.maxFrames = pixels > 1920 * 1080 ? 1 : maxReversePredecessors;
                    read = reader.seekByIndex(source.index, request, &previous);
                } else {
                    read = reader.seekByIndex(source.index, request);
                }
                result.sourceFrameCount = reader.indexedFrameCount();
                result.sourceEndUs = reader.indexedEndUs();
                if (read.status == media::VideoReadStatus::EndOfStream && result.sourceFrameCount.value_or(0) > 0) {
                    read = reader.seekByIndex(*result.sourceFrameCount - 1, request);
                }
                if (read.status == media::VideoReadStatus::Cancelled) {
                    return result;
                }
                if (!read.frame) {
                    throw std::runtime_error(read.error.empty()
                        ? "Brak klatki obrazu w wybranym źródle." : read.error);
                }
                sourceFrame = std::move(read.frame);
            }
            describeSource(result, *sourceFrame, source.path);
            result.sourceStreamIndex = source.stream.index;
            if (!still && !hdr && !result.usedProxy) {
                result.gpuStream = {source.path, source.stream.index};
                result.gpuStreamStamp = source.fileStamp;
            }
            result.timeUs = result.sourceTimeUs.value_or(-1);
            core::PlannedClip clip{.track = core::TrackKind::Video, .stream = source.stream,
                                   .rate = core::Rate(1, 1)};
            plan.video = core::PlannedVideo{std::move(clip),
                {sourceFrame->image->width, sourceFrame->image->height, sourceFrame->rotationDegrees}, {}};
            const QSize size = result.usedProxy
                ? displaySize(source.stream.width, source.stream.height, {0, 1}, source.stream, source.stream.rotationDegrees)
                : originalSize(*sourceFrame, source.stream, sourceFrame->rotationDegrees);
            plan.profile.width = size.width();
            plan.profile.height = size.height();
        } else {
            if (!job.project) {
                throw std::invalid_argument("Brak dokumentu podglądu.");
            }
            if (project != job.project || revision != job.revision) {
                evaluator.emplace(*job.project);
                project = job.project;
                revision = job.revision;
            }
            const auto& profile = job.project->profile;
            const core::Rate fps(profile.fpsNum, profile.fpsDen);
            const bool onGrid = job.projectIndex && core::frameStartUs(*job.projectIndex, fps) == job.timeUs;
            auto evaluated = onGrid ? evaluator->evaluateFrame(*job.projectIndex)
                                    : evaluator->evaluate(job.timeUs);
            if (!evaluated) {
                throw std::invalid_argument("Wybierz pozycję wewnątrz filmu na osi czasu.");
            }
            plan = std::move(*evaluated);
        }

        if (!job.bypassEffectsClipId.empty()) {
            const auto bypass = [&job](core::PlannedVideo& video) {
                if (video.clip.clipId == job.bypassEffectsClipId) {
                    video.effects.bypass = true;
                }
            };
            if (plan.video) bypass(*plan.video);
            if (plan.transition) bypass(plan.transition->incoming);
            for (auto& layer : plan.videoLayers) {
                if (layer) bypass(*layer);
            }
        }

        const bool transformed = plan.video && plan.video->requiresTransformComposition();
        const bool usesLut = plan.video && plan.video->effects.hasActiveLut();
        const bool removesBackground = plan.hasBackgroundRemoval();
        const bool hdr = plan.video && media::hdrTransfer(plan.video->clip.stream.color) != core::HdrTransfer::None;
        if (!job.source) {
            setVideoDevice(hdr || layered || removesBackground ? nullptr : job.videoDevice);
            switchProxy(hdr || layered || removesBackground ? nullptr : job.proxy);
        }
        const bool cpuComposition = hdr || layered || transformed || usesLut || removesBackground;
        if (removesBackground && job.videoDevice) {
            result.surfaceFallback = FrameWorker::tr("Usuwanie tła wymaga kompozycji CPU.");
        } else if (usesLut && job.videoDevice) {
            result.surfaceFallback = FrameWorker::tr("LUT 3D jest nakładana podczas kompozycji CPU.");
        } else if (plan.video && plan.video->stabilization.curve && job.videoDevice) {
            result.surfaceFallback = FrameWorker::tr("Stabilizacja obrazu wymaga kompozycji CPU.");
        } else if (transformed && job.videoDevice) {
            result.surfaceFallback = FrameWorker::tr("Transformacja klipu wymaga kompozycji CPU.");
        }
        if (!job.source && plan.video) {
            const auto& clip = plan.video->clip;
            media::requireSourceFile(clip.sourcePath, clip.availability, clip.fileStamp);
            if (!hdr && !layered && !transformed && !removesBackground && !clip.isStill && job.proxy) {
                const montaz::cache::ProxyFrame* mapped = nullptr;
                try {
                    mapped = job.proxy->frameFor(clip);
                } catch (const std::invalid_argument&) {
                    // Niezgodne metadane weryfikuje czytnik oryginału.
                } catch (const std::overflow_error&) {
                    // Pozycję spoza zakresu reprezentacji obsłuży oryginał.
                }
                if (mapped) {
                    sourceFrame = readProxy(job, *mapped, result, request, !cpuComposition);
                }
            }
            if (request.stop_requested() || shutdown.stop_requested()) {
                return result;
            }
            bool videoGap = false;
            if (!cpuComposition && !clip.isStill && !sourceFrame) {
                auto decoded = readVideo({clip.sourcePath, clip.stream.index}, clip.fileStamp, [&] {
                    const auto preroll = paused ? media::SeekPreroll::SkipNonReference : media::SeekPreroll::Full;
                    return originalVideo.reader.readPlanned(clip, gpu::D3D11Output::Surface, request, preroll);
                });
                if (decoded.status == media::VideoReadStatus::Cancelled
                    || request.stop_requested() || shutdown.stop_requested()) {
                    return result;
                }
                videoGap = decoded.status == media::VideoReadStatus::BeforeFirstFrame
                    || decoded.status == media::VideoReadStatus::EndOfStream;
                sourceFrame = std::move(decoded.frame);
            }
            if (!sourceFrame && !videoGap) {
                auto& reader = readerFor(clip.sourcePath, clip.stream.index, request, false,
                                         clip.isStill ? clip.fileStamp : std::nullopt);
                auto read = media::readPlannedVideoFrame(reader, clip, request);
                if (read.status == media::VideoReadStatus::Cancelled) {
                    return result;
                }
                sourceFrame = std::move(read.frame);
            }
            if (sourceFrame) {
                describeSource(result, *sourceFrame, clip.sourcePath);
                result.sourceId = QByteArray::fromStdString(clip.sourceId);
                result.clipId = QByteArray::fromStdString(clip.clipId);
                result.sourceStreamIndex = clip.stream.index;
                if (!cpuComposition && !clip.isStill && !result.usedProxy) {
                    result.gpuStream = {clip.sourcePath, clip.stream.index};
                    result.gpuStreamStamp = clip.fileStamp;
                }
            } else {
                plan.video.reset();
            }
        }
        if (request.stop_requested() || shutdown.stop_requested()) {
            return result;
        }
        const auto largestEdge = std::max(plan.profile.width, plan.profile.height);
        if (!job.fullResolution && !job.source && largestEdge > maxPreviewEdge) {
            const auto scale = [largestEdge](int dimension) {
                return std::max(1, static_cast<int>(
                    (std::int64_t{dimension} * maxPreviewEdge + largestEdge / 2) / largestEdge));
            };
            plan.profile.width = scale(plan.profile.width);
            plan.profile.height = scale(plan.profile.height);
        }
        if (!layered && !transformed && !removesBackground && !job.quality && job.fullResolution && !job.source && sourceFrame
            && !plan.video->clip.isStill && plan.profile.automaticFormat
            && plan.video->fitOverride.value_or(plan.profile.fit) == core::Fit::Contain) {
            const auto& video = *plan.video;
            const auto& stream = video.clip.stream;
            const auto native = result.usedProxy
                ? displaySize(stream.width, stream.height, {0, 1}, stream, video.geometry.rotationDegrees)
                : originalSize(*sourceFrame, stream, video.geometry.rotationDegrees);
            const double scale = std::max({1.0, double(native.width()) / plan.profile.width,
                                          double(native.height()) / plan.profile.height});
            if (std::max(plan.profile.width, plan.profile.height) * scale > std::numeric_limits<int>::max()) {
                throw std::length_error("Rozmiar płótna przekracza zakres podglądu.");
            }
            plan.profile.width = static_cast<int>(std::round(plan.profile.width * scale));
            plan.profile.height = static_cast<int>(std::round(plan.profile.height * scale));
        }

        if (job.quality) {
            const int divisor = qualityDivisor(result.quality);
            plan.profile.width = std::max(1, plan.profile.width / divisor);
            plan.profile.height = std::max(1, plan.profile.height / divisor);
        }

        if (result.usedProxy) {
            auto& video = *plan.video;
            video.geometry = {sourceFrame->image->width, sourceFrame->image->height, 0};
            video.clip.stream.sarNum = video.clip.stream.sarDen = 1;
            video.clip.stream.color = {};
            const int edge = job.source
                ? std::max(sourceFrame->image->width, sourceFrame->image->height)
                : 1280;
            const int largest = std::max(plan.profile.width, plan.profile.height);
            if (largest > edge) {
                plan.profile.width = std::max(1, int(std::int64_t{plan.profile.width} * edge / largest));
                plan.profile.height = std::max(1, int(std::int64_t{plan.profile.height} * edge / largest));
            }
        }

        // Rezerwa na wyświetlony obraz, wynik w locie i konwersję CPU.
        // Wewnętrzne bufory referencyjne kodeka pozostają w kontekstach FFmpeg.
        const auto pixelsPerFrame = static_cast<std::uint64_t>(plan.profile.width)
            * static_cast<std::uint64_t>(plan.profile.height);
        if (pixelsPerFrame > media::detail::previewFrameBudgetBytes / 20) {
            throw std::length_error("Pełny obraz przekracza budżet pamięci podglądu.");
        }
        const auto frameBytes = static_cast<std::size_t>(pixelsPerFrame * 4);
        if (sourceFrame && !removesBackground) {
            if (const auto surface = gpu::d3d11Surface(*sourceFrame)) {
                auto& input = result.usedProxy ? proxyVideo : originalVideo;
                const auto& frame = *surface->frame;
                const auto& video = *plan.video;
                const auto& stream = video.clip.stream;
                const auto sar = frame.sample_aspect_ratio;
                const bool hasSar = sar.num > 0 && sar.den > 0;
                const bool hasStreamSar = stream.sarNum > 0 && stream.sarDen > 0;
                const int streamMatrix = stream.color.matrix.value_or(AVCOL_SPC_UNSPECIFIED);
                const auto defaultMatrix = streamMatrix >= AVCOL_SPC_BT709 && streamMatrix < AVCOL_SPC_NB
                        && streamMatrix != AVCOL_SPC_UNSPECIFIED && streamMatrix != AVCOL_SPC_RESERVED
                    ? static_cast<AVColorSpace>(streamMatrix)
                    : (frame.width >= 1280 || frame.height > 576 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M);
                const auto matrix = frame.colorspace == AVCOL_SPC_UNSPECIFIED ? defaultMatrix : frame.colorspace;
                const auto range = frame.color_range == AVCOL_RANGE_UNSPECIFIED
                    ? (stream.color.range == AVCOL_RANGE_JPEG ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG)
                    : frame.color_range;
                if (!videoPass) {
                    videoPass = std::make_unique<gpu::VideoPass>(videoDevice.get());
                }
                if (media::hdrTransfer(frame, stream.color) != core::HdrTransfer::None) {
                    input.failure = FrameWorker::tr("Podgląd HDR jest mapowany do SDR Rec.709 przez CPU.");
                } else {
                    if (video.effects.hasActiveEffects() || !plan.captions.empty()) {
                        const auto rgb = videoPass->convertRgb(*surface, matrix, range, input.failure);
                        if (rgb.texture) {
                            result.surface = compositor().render(plan, rgb, sar.num, sar.den, input.failure);
                        }
                    } else {
                        const auto geometry = render::frameGeometry(frame.width, frame.height,
                            hasSar ? sar.num : (hasStreamSar ? stream.sarNum : 1),
                            hasSar ? sar.den : (hasStreamSar ? stream.sarDen : 1),
                            video.geometry.rotationDegrees, plan.profile.width, plan.profile.height,
                            video.fitOverride.value_or(plan.profile.fit));
                        result.surface = videoPass->convert(*surface, {plan.profile.width, plan.profile.height},
                                                            geometry, matrix, range, input.failure);
                    }
                }
                if (result.surface.texture) {
                    return result;
                }
                // Zachowaj powód dla danego strumienia, aż zmieni się urządzenie lub wejście.
                sourceFrame.reset();
                input.reader.close();
                // prepareVideo() odrzuci ten sam strumień i wybierze zwykły odczyt CPU.
                return renderRequest(job, request, paused);
            }
        }
        if (!layered && !removesBackground && videoDevice && !plan.video && !plan.captions.empty()) {
            result.surface = compositor().render(plan, {}, 1, 1, result.surfaceFallback);
            if (result.surface.texture) {
                return result;
            }
        }
        if (job.videoDevice && result.surfaceFallback.isEmpty()) {
            if (result.usedProxy) {
                result.surfaceFallback = FrameWorker::tr("Kopia robocza jest odtwarzana przez CPU.");
            } else if (hdr || (sourceFrame && plan.video
                       && media::hdrTransfer(*sourceFrame->image, plan.video->clip.stream.color) != core::HdrTransfer::None)) {
                result.surfaceFallback = FrameWorker::tr("Podgląd HDR jest mapowany do SDR Rec.709 przez CPU.");
            }
        }
        const auto reserve = std::max(largestOutput, frameBytes) * 3 + frameBytes;
        const auto captionBytes = plan.captions.empty() ? std::size_t{0} : frameBytes;
        const auto blurLineBytes = plan.transition && plan.transition->kind == 3
            ? static_cast<std::size_t>(std::max(plan.profile.width, plan.profile.height)) * 4 : 0;
        const auto transitionBytes = plan.transition
            ? frameBytes + blurLineBytes : 0;
        // The transition target and blur line are released before caption rasterization.
        const auto colorBytes = hdr ? frameBytes * 3 : frameBytes;
        const auto conversionBytes = removesBackground ? std::max(colorBytes, render::backgroundScratchBytes)
                                                       : colorBytes;
        const auto renderBytes = reserve + std::max(captionBytes, conversionBytes + transitionBytes);
        if (sourceFrame && (!job.fullResolution && !job.source)) {
            checkSourceFrameSize(*sourceFrame->image);
        }
        if (renderBytes > media::detail::previewFrameBudgetBytes) {
            throw std::length_error("Obraz i napisy przekraczają budżet pamięci podglądu.");
        }
        std::size_t available = media::detail::previewFrameBudgetBytes - renderBytes;
        if (sourceFrame) {
            const auto sourceBytes = media::detail::frameStorageBytes(*sourceFrame->image);
            if (sourceBytes > available) {
                throw std::length_error("Klatka dekodera przekracza budżet pamięci podglądu.");
            }
            available -= sourceBytes;
        }
        std::size_t predecessorBytes = 0;
        for (const auto& frame : previous.frames) {
            predecessorBytes += media::detail::frameStorageBytes(*frame.image);
        }
        while (predecessorBytes > available) {
            predecessorBytes -= media::detail::frameStorageBytes(*previous.frames.front().image);
            previous.frames.erase(previous.frames.begin());
        }
        trimCache(media::detail::previewFrameBudgetBytes - available + predecessorBytes,
                  maxCachedFrames - 1 - previous.frames.size());
        auto pixels = std::make_unique<render::CpuFrame>(render::compositeDecodedCpuFrame(
            plan, sourceFrame ? &*sourceFrame : nullptr, true,
            [&](const core::PlannedClip& clip, std::size_t lane) -> std::optional<media::VideoFrame> {
                media::requireSourceFile(clip.sourcePath, clip.availability, clip.fileStamp);
                auto& reader = readerFor(clip.sourcePath, clip.stream.index, request, false,
                                         clip.isStill ? clip.fileStamp : std::nullopt, lane + 1);
                auto read = media::readPlannedVideoFrame(reader, clip, request);
                if (!read.frame) {
                    return {};
                }
                if (!media::detail::frameFitsBudget(*read.frame->image, available - predecessorBytes)) {
                    throw std::length_error("Klatka nakładki przekracza budżet pamięci podglądu.");
                }
                if (!plan.video) {
                    describeSource(result, *read.frame, clip.sourcePath);
                    result.sourceId = QByteArray::fromStdString(clip.sourceId);
                    result.clipId = QByteArray::fromStdString(clip.clipId);
                    result.sourceStreamIndex = clip.stream.index;
                }
                return std::move(read.frame);
            }));
        if (request.stop_requested() || shutdown.stop_requested()) {
            return result;
        }
        sourceFrame.reset();
        if (pixels->backgroundWarning) {
            result.backgroundWarning = QString::fromUtf8(pixels->backgroundWarning);
        }
        result.image = QImage(pixels->pixels.data(), pixels->width, pixels->height, pixels->stride,
                              QImage::Format_RGB32, [](void* owner) {
                                  delete static_cast<render::CpuFrame*>(owner);
                              }, pixels.get());
        if (result.image.isNull()) {
            throw std::runtime_error("Brak pamięci na obraz podglądu.");
        }
        pixels.release();
        largestOutput = std::max(largestOutput, frameBytes);
        if (!transitioning && !job.proxy && !job.videoDevice && (job.fullResolution || job.source)) {
            cache.push_front({job, result});
        }
    } catch (const std::exception& error) {
        result.image = {};
        result.error = FrameWorker::tr("Nie udało się wyświetlić klatki. "
                                       "Sprawdź położenie i dostępność pliku źródłowego.\n%1")
                           .arg(QString::fromUtf8(error.what()));
    }
    return result;
}

} // namespace

struct FrameWorker::State {
    struct Playback {
        PlaybackRequest request;
        core::Rate fps;
        std::optional<std::int64_t> nextIndex;
        std::deque<FrameResult> frames;
        std::size_t largestSurface = 0;
        bool hardwareOutput = false;

        [[nodiscard]] bool hasDueResult() const
        {
            return !frames.empty() && *frames.front().frameIndex <= request.frameIndex;
        }

        void discardSuperseded(int graceFrames)
        {
            // Jedna klatka tolerancji wyrównuje fazę zegara audio i odświeżania.
            // Gdy dekoder nie nadąża, zachowujemy najnowszy dostępny obraz.
            while (frames.size() > 1 && *frames[1].frameIndex <= request.frameIndex - graceFrames) {
                frames.pop_front();
            }
        }

        void push(FrameResult frame)
        {
            hardwareOutput = bool(frame.surface.texture);
            if (hardwareOutput) {
                const auto size = frame.surface.size;
                const auto bytesPerPixel = frame.surface.sceneTexture ? 8 : 4;
                largestSurface = std::max(largestSurface,
                    static_cast<std::size_t>(size.width()) * size.height() * bytesPerPixel);
            }
            frames.push_back(std::move(frame));
            discardSuperseded(1);
        }

        [[nodiscard]] bool canDecode() const
        {
            const std::size_t limit = hardwareOutput && largestSurface
                ? std::clamp(bufferedSurfaceBudget / largestSurface, std::size_t{2}, maxBufferedSurfaces)
                : request.fullResolution ? 2 : maxBufferedFrames;
            return nextIndex && frames.size() < limit
                && *nextIndex - request.frameIndex <= static_cast<std::int64_t>(limit);
        }
    };

    std::mutex mutex;
    std::condition_variable changed;
    std::optional<FrameRequest> pending;
    const bool traceSeekQueue = queueDiagnosticsEnabled();
    QueueClock::time_point pendingEnqueued;
    std::optional<Playback> playback;
    std::optional<std::stop_source> active;
    std::optional<FrameRequest> activeNeighbor;
    std::optional<FrameResult> result;
    std::deque<FrameRequest> neighbors;
    std::optional<FrameRequest> scan;
    std::optional<SourceIndexInfo> indexInfo;
    std::optional<SourceRangeRequest> range;
    std::optional<SourceRangeResult> rangeResult;
    bool activeRange = false;
    bool discardMedia = false;
    bool releaseProxy = false;
    bool releaseDevice = false;
    bool notificationQueued = false;
    bool stopped = false;
    std::jthread thread;
    std::atomic_uint64_t fullReadbacks{0};
    std::atomic_uint64_t compositedFrames{0};
    std::atomic_uint64_t captionUploads{0};
    std::atomic_uint64_t captionUploadBytes{0};
    std::atomic_int64_t compositeSubmissionNs{0};

    void clearRequests(bool keepActive = false)
    {
        if (active && !keepActive) {
            active->request_stop();
        }
        pending.reset();
        playback.reset();
        result.reset();
        neighbors.clear();
        scan.reset();
        indexInfo.reset();
    }

    void notifyResult(FrameWorker& owner)
    {
        if (notificationQueued
            || (!indexInfo && !rangeResult && !result && !(playback && playback->hasDueResult()))) {
            return;
        }
        notificationQueued = true;
        QMetaObject::invokeMethod(&owner, [this, target = &owner] {
            bool frame = false;
            bool index = false;
            bool edge = false;
            {
                const std::lock_guard guard(mutex);
                notificationQueued = false;
                frame = result.has_value() || (playback && playback->hasDueResult());
                index = indexInfo.has_value();
                edge = rangeResult.has_value();
            }
            if (index) {
                emit target->sourceIndexReady();
            }
            if (frame) {
                emit target->resultReady();
            }
            if (edge) {
                emit target->rangeEdgeReady();
            }
        }, Qt::QueuedConnection);
    }

    void scheduleNeighbors(const FrameRequest& job, const FrameResult& ready)
    {
        const auto index = job.source ? ready.sourceIndex : job.projectIndex;
        if (!index || ready.image.isNull() || !job.fullResolution || job.proxy || job.videoDevice
            || !job.bypassEffectsClipId.empty()
            || (!job.source && job.project && !job.project->videoTransitions.empty())) {
            return;
        }
        const auto last = job.source
            ? (ready.sourceFrameCount ? std::optional{*ready.sourceFrameCount - 1} : std::nullopt)
            : job.lastProjectIndex;
        const int direction = job.stepDirection < 0 ? -1 : 1;
        // Dwa kolejne cele w kierunku kroku i jeden w przeciwnym.
        for (const int offset : {direction, -direction, 2 * direction}) {
            if (job.source && direction < 0 && offset != direction) {
                // Jeden odczyt następnego celu zapełnia też okno wcześniejszych klatek.
                continue;
            }
            if (std::abs(offset) == 2 && static_cast<std::size_t>(ready.image.sizeInBytes())
                > media::detail::previewFrameBudgetBytes / 9) {
                continue;
            }
            if ((offset < 0 && *index < -offset)
                || (offset > 0 && *index > std::numeric_limits<std::int64_t>::max() - offset)) {
                continue;
            }
            const auto target = *index + offset;
            if (last && target > *last) {
                continue;
            }
            auto next = job;
            if (next.source) {
                next.source->index = target;
            } else {
                const core::Rate fps(job.project->profile.fpsNum, job.project->profile.fpsDen);
                next.timeUs = core::frameStartUs(target, fps);
                next.projectIndex = target;
            }
            neighbors.push_back(std::move(next));
        }
    }

    void run(FrameWorker& owner, std::stop_token stop)
    {
        std::optional<PreviewRenderer> renderer(std::in_place, stop);
        std::unique_lock lock(mutex);
        while (!stopped) {
            changed.wait(lock, [this] {
                return stopped || discardMedia || releaseProxy || releaseDevice
                    || pending || (playback && playback->canDecode())
                    || !neighbors.empty() || range || scan;
            });
            if (stopped) {
                break;
            }
            if (std::exchange(discardMedia, false)) {
                lock.unlock();
                renderer.emplace(stop);
                lock.lock();
                continue;
            }
            if (std::exchange(releaseProxy, false)) {
                lock.unlock();
                // Czytnik oryginału i jego indeks służą także do następnego skoku w pauzie.
                renderer->switchProxy({});
                lock.lock();
                continue;
            }
            if (std::exchange(releaseDevice, false)) {
                lock.unlock();
                renderer->setVideoDevice({});
                lock.lock();
                continue;
            }
            FrameRequest request;
            std::optional<std::int64_t> frameIndex;
            bool warming = false;
            bool scanning = false;
            bool traceSeek = false;
            QueueClock::time_point seekEnqueued;
            QueueClock::time_point seekDequeued;
            std::optional<SourceRangeRequest> edge;
            if (pending) {
                if (traceSeekQueue) {
                    seekDequeued = QueueClock::now();
                    seekEnqueued = pendingEnqueued;
                    traceSeek = true;
                }
                request = std::move(*pending);
                pending.reset();
            } else if (playback && playback->canDecode()) {
                auto& buffer = *playback;
                const auto& job = buffer.request;
                const auto index = std::max(*buffer.nextIndex, job.frameIndex);
                frameIndex = index;
                request = {job.project, core::frameStartUs(index, buffer.fps),
                           job.revision, job.generation, job.fullResolution, {}, index};
                request.quality = job.quality;
                request.proxy = job.proxy;
                request.videoDevice = job.videoDevice;
                if (index == job.lastFrameIndex) {
                    buffer.nextIndex.reset();
                } else {
                    buffer.nextIndex = index + 1;
                }
            } else if (!neighbors.empty()) {
                request = std::move(neighbors.front());
                neighbors.pop_front();
                warming = true;
            } else if (range) {
                edge = *range;
                activeRange = true;
            } else {
                request = *scan;
                scanning = true;
            }
            const auto token = active.emplace().get_token();
            if (warming && request.source) {
                activeNeighbor = request;
            }
            lock.unlock();
            if (traceSeek) {
                logSeekQueue(request, seekEnqueued, seekDequeued, false);
            }
            bool scanDone = false;
            std::optional<SourceIndexInfo> progress;
            FrameResult ready;
            std::optional<SourceRangeResult> readyEdge;
            if (edge) {
                readyEdge = renderer->readRangeEdge(*edge, token);
            } else if (scanning) {
                try {
                    progress = renderer->scanSource(request, token, scanDone);
                } catch (const std::exception&) {
                    scanDone = true;
                }
            } else {
                const auto before = renderer->fullReadbacks;
                ready = renderer->renderRequest(request, token, !frameIndex && !warming);
                fullReadbacks.fetch_add(renderer->fullReadbacks - before, std::memory_order_relaxed);
                const auto composite = renderer->compositeCounters();
                compositedFrames.store(composite.submittedFrames, std::memory_order_relaxed);
                captionUploads.store(composite.captionUploads, std::memory_order_relaxed);
                captionUploadBytes.store(composite.captionUploadBytes, std::memory_order_relaxed);
                compositeSubmissionNs.store(composite.submissionTime.count(), std::memory_order_relaxed);
            }
            lock.lock();
            active.reset();
            activeNeighbor.reset();
            activeRange = false;
            if (stopped || token.stop_requested()) {
                continue;
            }
            bool traceReusedSeek = false;
            if (warming && pending && !ready.image.isNull() && sameSourceFrame(request, *pending)) {
                if (traceSeekQueue) {
                    seekDequeued = QueueClock::now();
                    seekEnqueued = pendingEnqueued;
                    traceReusedSeek = true;
                }
                request = std::move(*pending);
                pending.reset();
                ready.revision = request.revision;
                ready.generation = request.generation;
                warming = false;
            }

            if (edge) {
                if (readyEdge && range && range->token == edge->token) {
                    rangeResult = std::move(readyEdge);
                    range.reset();
                }
            } else if (scanning) {
                if (scanDone) {
                    scan.reset();
                }
                indexInfo = progress;
            } else if (warming) {
                if (ready.sourceFrameCount && scan) {
                    indexInfo = SourceIndexInfo{request.revision, request.generation, *ready.sourceFrameCount};
                    scan.reset();
                }
            } else if (frameIndex) {
                ready.frameIndex = frameIndex;
                playback->push(std::move(ready));
            } else {
                scheduleNeighbors(request, ready);
                if (request.source && !request.videoDevice && !ready.image.isNull() && !ready.sourceFrameCount) {
                    scan = request;
                }
                result = std::move(ready);
            }
            // Zdarzenie Qt nie przechowuje obrazu.
            notifyResult(owner);
            if (traceReusedSeek) {
                lock.unlock();
                logSeekQueue(request, seekEnqueued, seekDequeued, true);
                lock.lock();
            }
        }
    }
};

FrameWorker::FrameWorker(QObject* parent) : QObject(parent), state_(std::make_unique<State>()) {}

FrameWorker::~FrameWorker()
{
    shutdown();
}

void FrameWorker::requestFrame(FrameRequest request)
{
    auto& state = *state_;
    const std::lock_guard lock(state.mutex);
    if (state.stopped) {
        return;
    }
    ensureStarted();
    const bool reuse = state.active && !state.active->stop_requested() && state.activeNeighbor
        && sameSourceFrame(request, *state.activeNeighbor);
    state.clearRequests(reuse);
    state.pending = std::move(request);
    if (state.traceSeekQueue) {
        state.pendingEnqueued = QueueClock::now();
    }
    state.changed.notify_one();
}

void FrameWorker::startPlayback(PlaybackRequest request)
{
    auto& state = *state_;
    const std::lock_guard lock(state.mutex);
    if (state.stopped || !request.project || request.frameIndex < 0
        || request.frameIndex > request.lastFrameIndex) {
        return;
    }
    // Sprawdź parametry wejścia przed przekazaniem ich wątkowi dekodera.
    const core::Rate fps(request.project->profile.fpsNum, request.project->profile.fpsDen);
    static_cast<void>(core::frameStartUs(request.lastFrameIndex, fps));
    ensureStarted();
    state.clearRequests();
    const auto first = request.frameIndex;
    state.playback.emplace(State::Playback{std::move(request), fps, first, {}});
    state.changed.notify_one();
}

void FrameWorker::advancePlayback(std::int64_t frameIndex)
{
    auto& state = *state_;
    const std::lock_guard lock(state.mutex);
    if (!state.playback) {
        return;
    }
    auto& buffer = *state.playback;
    const auto target = std::min(frameIndex, buffer.request.lastFrameIndex);
    if (target <= buffer.request.frameIndex) {
        return;
    }
    buffer.request.frameIndex = target;
    buffer.discardSuperseded(1);
    state.notifyResult(*this);
    state.changed.notify_one();
}

void FrameWorker::cancel()
{
    const std::lock_guard lock(state_->mutex);
    state_->clearRequests();
    state_->releaseProxy = true;
    state_->changed.notify_one();
}

void FrameWorker::discardMedia()
{
    const std::lock_guard lock(state_->mutex);
    state_->discardMedia = true;
    state_->changed.notify_one();
}

void FrameWorker::releaseVideoDevice()
{
    const std::lock_guard lock(state_->mutex);
    state_->releaseDevice = true;
    state_->changed.notify_one();
}

void FrameWorker::ensureStarted()
{
    if (!state_->thread.joinable()) {
        state_->thread = std::jthread([this](std::stop_token stop) { state_->run(*this, stop); });
    }
}

std::optional<FrameResult> FrameWorker::takeResult(bool scenePaced)
{
    const std::lock_guard lock(state_->mutex);
    if (state_->playback && state_->playback->hasDueResult()) {
        auto& playback = *state_->playback;
        playback.discardSuperseded(scenePaced ? 1 : 0);
        auto& frames = playback.frames;
        auto ready = std::move(frames.front());
        frames.pop_front();
        state_->changed.notify_one();
        return ready;
    }
    return std::exchange(state_->result, std::nullopt);
}

gpu::CompositeCounters FrameWorker::compositeCounters() const noexcept
{
    return {.submittedFrames = state_->compositedFrames.load(std::memory_order_relaxed),
            .captionUploads = state_->captionUploads.load(std::memory_order_relaxed),
            .captionUploadBytes = state_->captionUploadBytes.load(std::memory_order_relaxed),
            .fullReadbacks = fullReadbacks(),
            .submissionTime = std::chrono::nanoseconds(state_->compositeSubmissionNs.load(std::memory_order_relaxed))};
}

std::uint64_t FrameWorker::fullReadbacks() const noexcept
{
    return state_->fullReadbacks.load(std::memory_order_relaxed);
}

std::optional<SourceIndexInfo> FrameWorker::takeSourceIndexInfo()
{
    const std::lock_guard lock(state_->mutex);
    return std::exchange(state_->indexInfo, std::nullopt);
}

void FrameWorker::requestRangeEdge(SourceRangeRequest request)
{
    const std::lock_guard lock(state_->mutex);
    if (state_->stopped) {
        return;
    }
    ensureStarted();
    if (state_->activeRange) {
        state_->active->request_stop();
    }
    state_->rangeResult.reset();
    state_->range = std::move(request);
    state_->changed.notify_one();
}

void FrameWorker::cancelRangeEdge()
{
    const std::lock_guard lock(state_->mutex);
    if (state_->activeRange) {
        state_->active->request_stop();
    }
    state_->range.reset();
    state_->rangeResult.reset();
}

std::optional<SourceRangeResult> FrameWorker::takeRangeEdge()
{
    const std::lock_guard lock(state_->mutex);
    return std::exchange(state_->rangeResult, std::nullopt);
}

void FrameWorker::shutdown()
{
    auto& state = *state_;
    {
        const std::lock_guard lock(state.mutex);
        state.stopped = true;
        state.clearRequests();
        state.range.reset();
        state.rangeResult.reset();
    }
    if (state.thread.joinable()) {
        state.thread.request_stop();
        state.changed.notify_one();
        state.thread.join();
    }
}

} // namespace montaz::preview
