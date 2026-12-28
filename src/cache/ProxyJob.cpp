#include "cache/ProxyJob.h"

#include "export/Mp4Muxer.h"
#include "export/VideoEncoder.h"
#include "media/HdrColor.h"
#include "media/Probe.h"
#include "media/SourceFile.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QDataStream>
#include <QIODevice>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace montaz::cache {
namespace {

constexpr quint32 mapVersion = 1;
constexpr int proxyRate = 30;
constexpr qint64 mapHeaderBytes = 5 * 4 + 8;
constexpr qint64 frameRecordBytes = 5 * 8;

QByteArray keyFor(const std::filesystem::path& source)
{
    return CacheStore::makeKey(source, "proxy", mapVersion, "h264-sdr-720p-gop12");
}

void checkStop(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano tworzenie kopii roboczej.");
    }
}

void appendFrame(ProxyMap& map, ProxyFrame frame)
{
    if (!map.frames.empty() && frame.sourceTimeUs < map.frames.back().sourceTimeUs) {
        map.orderedTimes = false;
    }
    map.frames.push_back(frame);
}

QByteArray pack(const ProxyMap& map, std::stop_token stop)
{
    QByteArray bytes;
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_8);
    out << mapVersion << qint32(map.sourceStreamIndex) << qint32(map.sourceTimeBaseNum) << qint32(map.sourceTimeBaseDen)
        << qint32(map.proxyFramesPerSecond) << qint64(map.frames.size());
    for (const auto& frame : map.frames) {
        checkStop(stop);
        out << qint64(frame.sourcePts) << qint64(frame.presentationPts) << qint64(frame.sourceTimeUs)
            << qint64(frame.sourceIndex) << qint64(frame.proxyIndex);
    }
    out << qint64(map.sourceEndPts) << qint64(map.sourceEndUs);
    if (out.status() != QDataStream::Ok) {
        throw std::runtime_error("Nie można zapisać mapy klatek kopii roboczej.");
    }
    return bytes;
}

std::optional<ProxyMap> unpack(const QByteArray& bytes, std::stop_token stop)
{
    QDataStream in(bytes);
    in.setVersion(QDataStream::Qt_6_8);
    quint32 version = 0;
    qint32 streamIndex = -1, numerator = 0, denominator = 0, fps = 0;
    qint64 count = 0;
    in >> version >> streamIndex >> numerator >> denominator >> fps >> count;
    if (in.status() != QDataStream::Ok || version != mapVersion || streamIndex < 0 || numerator <= 0 || denominator <= 0
        || fps != proxyRate || count <= 0 || count > (bytes.size() - mapHeaderBytes) / frameRecordBytes
        || (bytes.size() != mapHeaderBytes + count * frameRecordBytes
            && bytes.size() != mapHeaderBytes + count * frameRecordBytes + 16)) {
        return {};
    }
    ProxyMap map;
    map.sourceStreamIndex = streamIndex;
    map.sourceTimeBaseNum = numerator;
    map.sourceTimeBaseDen = denominator;
    map.proxyFramesPerSecond = fps;
    map.frames.reserve(std::size_t(count));
    for (qint64 i = 0; i < count; ++i) {
        checkStop(stop);
        qint64 pts, presentationPts, time, sourceIndex, proxyIndex;
        in >> pts >> presentationPts >> time >> sourceIndex >> proxyIndex;
        if (in.status() != QDataStream::Ok || sourceIndex != i || proxyIndex != i) {
            return {};
        }
        appendFrame(map, {pts, presentationPts, time, sourceIndex, proxyIndex});
    }
    if (!in.atEnd()) {
        qint64 pts, time;
        in >> pts >> time;
        if (in.status() != QDataStream::Ok) {
            return {};
        }
        map.sourceEndPts = pts;
        map.sourceEndUs = time;
    }
    return map;
}

media::VideoFrame nextFrame(media::VideoReader& reader, std::stop_token stop)
{
    for (;;) {
        checkStop(stop);
        auto result = reader.next();
        switch (result.status) {
        case media::VideoReadStatus::Frame:
            return std::move(result.frame.value());
        case media::VideoReadStatus::EndOfStream:
            return {};
        case media::VideoReadStatus::NoData:
            continue;
        default:
            checkStop(stop);
            throw std::runtime_error(result.error.empty() ? "Nie można odczytać obrazu kopii roboczej."
                                                         : result.error);
        }
    }
}

core::Profile proxyProfile(const media::VideoFrame& frame)
{
    const auto sar = frame.image->sample_aspect_ratio;
    const auto ratio = sar.num > 0 && sar.den > 0 ? double(sar.num) / sar.den : 1.0;
    const double width = frame.image->width * std::min(ratio, 1.0);
    const double height = frame.image->height / std::max(ratio, 1.0);
    const auto degrees = render::videoFrameRotation(frame) % 180;
    const auto radians = degrees * std::numbers::pi / 180.0;
    const double sine = std::abs(degrees) == 90 ? 1.0 : std::abs(std::sin(radians));
    const double cosine = std::abs(degrees) == 90 ? 0.0 : std::abs(std::cos(radians));
    const double rotatedWidth = cosine * width + sine * height;
    const double rotatedHeight = sine * width + cosine * height;
    const bool portrait = rotatedHeight > rotatedWidth;
    const auto scale = std::min({1.0, (portrait ? 720.0 : 1280.0) / rotatedWidth,
                                     (portrait ? 1280.0 : 720.0) / rotatedHeight});
    core::Profile profile;
    profile.width = 2 * int(std::floor(rotatedWidth * scale / 2 + 1e-9));
    profile.height = 2 * int(std::floor(rotatedHeight * scale / 2 + 1e-9));
    profile.fpsNum = proxyRate;
    if (profile.width < 2 || profile.height < 2) {
        throw std::runtime_error("Obraz jest za mały do zapisania kopii H.264 bez powiększenia.");
    }
    return profile;
}

void verify(const std::filesystem::path& path, const core::Profile& profile,
            const ProxyMap& map, std::stop_token stop)
{
    const auto name = path.u8string();
    auto input = media::detail::openInterruptibleInput(std::string(name.begin(), name.end()),
        {[](void* opaque) -> int { return static_cast<std::stop_token*>(opaque)->stop_requested(); }, &stop});
    const int analyzed = avformat_find_stream_info(input.get(), nullptr);
    checkStop(stop);
    if (analyzed < 0) {
        throw std::runtime_error(media::avError("Sprawdzanie strumieni kopii roboczej", analyzed));
    }
    if (input->nb_streams != 1) {
        throw std::runtime_error("Kopia robocza musi zawierać tylko jeden strumień obrazu.");
    }
    const auto& codec = *input->streams[0]->codecpar;
    if (codec.codec_type != AVMEDIA_TYPE_VIDEO || codec.codec_id != AV_CODEC_ID_H264
        || codec.width != profile.width || codec.height != profile.height
        || codec.color_trc != AVCOL_TRC_BT709) {
        throw std::runtime_error("Kopia robocza nie ma oczekiwanych parametrów H.264 SDR.");
    }
    input.reset();

    media::VideoReader reader;
    if (auto opened = reader.openInterruptibly(path, 0, stop); !opened) {
        checkStop(stop);
        throw std::runtime_error(opened.error);
    }
    std::int64_t lastKey = -12;
    for (const auto& entry : map.frames) {
        auto frame = nextFrame(reader, stop);
        if (!frame.image || frame.presentationIndex != std::uint64_t(entry.proxyIndex)
            || frame.presentationUs != map.proxyTimeUs(entry.sourceIndex)
            || frame.image->width != profile.width || frame.image->height != profile.height
            || av_cmp_q(frame.image->sample_aspect_ratio, {1, 1}) != 0
            || render::videoFrameRotation(frame) != 0
            || (frame.image->flags & AV_FRAME_FLAG_CORRUPT) || frame.image->decode_error_flags) {
            throw std::runtime_error("Weryfikacja klatki kopii roboczej nie powiodła się.");
        }
        if (frame.keyFrame) {
            lastKey = entry.proxyIndex;
        }
        if (entry.proxyIndex - lastKey >= 12) {
            throw std::runtime_error("Kopia robocza ma zbyt długi odstęp między klatkami kluczowymi.");
        }
    }
    if (nextFrame(reader, stop).image) {
        throw std::runtime_error("Kopia robocza zawiera dodatkowe klatki.");
    }
}

} // namespace

std::optional<ProxyResult> ProxyJob::find(CacheStore& cache, const std::filesystem::path& source,
                                         std::stop_token stop)
{
    checkStop(stop);
    const auto original = media::checkSourceFile(source, {}, true);
    if (!original.stamp) {
        return {};
    }
    if (auto movie = cache.readMovie(keyFor(source), stop)) {
        if (auto map = unpack(movie->metadata, stop)) {
            const auto info = media::probeInterruptibly(source, stop);
            checkStop(stop);
            if (info && media::hdrTransfer(info.source.color) == core::HdrTransfer::None
                && core::defaultStreamIndex(info.source, core::TrackKind::Video) == map->sourceStreamIndex) {
                return ProxyResult{std::move(movie->path), std::move(*map), std::move(movie->lease)};
            }
        }
    }
    checkStop(stop);
    return {};
}

ProxyResult ProxyJob::run(CacheStore& cache, const std::filesystem::path& source,
                         std::stop_token stop, Progress progress)
{
    checkStop(stop);
    const auto original = media::checkSourceFile(source, {}, true);
    if (!original.stamp) {
        throw std::runtime_error(original.error.toUtf8().toStdString());
    }
    const auto info = media::probeInterruptibly(source, stop);
    checkStop(stop);
    if (!info) {
        throw std::runtime_error(info.error);
    }
    if (media::hdrTransfer(info.source.color) != core::HdrTransfer::None) {
        throw std::runtime_error("Kopia robocza HDR jest niedostępna. Użyj oryginału z mapowaniem do SDR w podglądzie.");
    }
    const auto key = keyFor(source);
    if (auto movie = cache.readMovie(key, stop)) {
        if (auto map = unpack(movie->metadata, stop)) {
            const auto count = qint64(map->frames.size());
            if (progress) {
                progress(count, count);
            }
            checkStop(stop);
            return {std::move(movie->path), std::move(*map), std::move(movie->lease)};
        }
    }
    checkStop(stop);
    auto output = cache.beginMovie(key, source);
    ProxyMap map;
    core::Profile profile;
    {
        media::VideoReader reader;
        if (auto opened = reader.openInterruptibly(source, std::nullopt, stop); !opened) {
            checkStop(stop);
            throw std::runtime_error(opened.error);
        }
        auto frame = nextFrame(reader, stop);
        if (!frame.image) {
            throw std::runtime_error("Źródło nie zawiera klatek obrazu do utworzenia kopii roboczej.");
        }
        map.sourceStreamIndex = frame.streamIndex;
        map.sourceTimeBaseNum = frame.timeBase.num;
        map.sourceTimeBaseDen = frame.timeBase.den;
        profile = proxyProfile(frame);
        auto encoder = exporting::VideoEncoder::forProxy(profile);
        exporting::Mp4Muxer muxer(*output);
        const int stream = muxer.addStream(encoder.context());
        muxer.writeHeader();
        const auto write = [&](AVPacket& packet) {
            checkStop(stop);
            muxer.writePacket(stream, packet);
        };
        do {
            const auto index = qint64(map.frames.size());
            if (media::hdrTransfer(frame.image->color_trc) != core::HdrTransfer::None) {
                throw std::runtime_error("Źródło zawiera klatki HDR. Użyj oryginału z mapowaniem do SDR w podglądzie.");
            }
            if (frame.presentationIndex != std::uint64_t(index)
                || (frame.image->flags & AV_FRAME_FLAG_CORRUPT) || frame.image->decode_error_flags) {
                throw std::runtime_error("Źródło zawiera uszkodzoną lub nieobsługiwaną klatkę obrazu SDR.");
            }
            // Przy zmianie geometrii wewnątrz strumienia nie powiększaj obrazu do stałego płótna.
            const auto current = proxyProfile(frame);
            if (current.width != profile.width || current.height != profile.height) {
                throw std::runtime_error("Zmiana wymiarów obrazu w trakcie nagrania uniemożliwia utworzenie kopii.");
            }
            encoder.encode(render::renderCpuFrame(frame, profile.width, profile.height), write);
            appendFrame(map, {frame.pts.value_or(ProxyFrame::missing),
                frame.presentationPts.value_or(ProxyFrame::missing),
                frame.presentationUs.value_or(ProxyFrame::missing), index, index});
            if (progress) {
                progress(index + 1, 0);
            }
            auto next = nextFrame(reader, stop);
            if (!next.image) {
                if (const auto end = reader.sequentialEnd(frame)) {
                    map.sourceEndPts = end->pts;
                    map.sourceEndUs = end->timeUs;
                }
            }
            frame = std::move(next);
        } while (frame.image);
        encoder.finish(write);
        muxer.finish();
    }
    auto metadata = pack(map, stop);
    cache.sealMovie(*output, key, metadata, stop);
    output->closeForVerification();
    output->verify([&](const std::filesystem::path& partial) {
        verify(partial, profile, map, stop);
        return true;
    });
    if (progress) {
        const auto count = qint64(map.frames.size());
        progress(count, count);
    }
    const auto sourceUnchanged = [&] { return keyFor(source) == key; };
    auto movie = cache.publishMovie(*output, key, std::move(metadata), stop, sourceUnchanged);
    return {std::move(movie.path), std::move(map), std::move(movie.lease)};
}

std::future<ProxyResult> ProxyJob::start(std::shared_ptr<CacheStore> cache,
    std::filesystem::path source, std::stop_token stop, Progress progress)
{
    return std::async(std::launch::async,
        [cache = std::move(cache), source = std::move(source), stop, progress = std::move(progress)] {
            if (!cache) {
                throw std::invalid_argument("Brak pamięci podręcznej kopii roboczych.");
            }
            return run(*cache, source, stop, progress);
        });
}

} // namespace montaz::cache
