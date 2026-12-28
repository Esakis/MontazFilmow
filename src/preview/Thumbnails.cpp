#include "preview/Thumbnails.h"

#include "cache/CacheStore.h"
#include "media/SourceFile.h"

#include <QDataStream>
#include <QIODevice>
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <algorithm>

namespace montaz::preview {

ThumbnailResult readThumbnail(const core::PlannedClip& clip, std::stop_token stop)
{
    return readThumbnail(clip, stop, nullptr);
}

ThumbnailResult readThumbnail(const core::PlannedClip& clip, std::stop_token stop,
                              cache::CacheStore* store, bool* cacheHit)
{
    if (cacheHit) {
        *cacheHit = false;
    }
    if (stop.stop_requested()) {
        return {};
    }
    try {
        media::checkPlannedVideoSource(clip);
        const auto file = media::checkSourceFile(clip.sourcePath, clip.fileStamp, true);
        if (file.availability != core::SourceAvailability::Available) {
            return {{}, file.error};
        }
        auto time = clip.exactSourceTime.value_or(core::PreciseTimeUs{clip.sourceUs, {}});
        if (!clip.frozenFrame && !clip.frameRange && clip.stream.startUs
            && time < core::PreciseTimeUs{*clip.stream.startUs, {}}) {
            return {};
        }
        if (clip.isStill) {
            time = {};
        }
        QByteArray key;
        constexpr qsizetype pixelBytes = 4;
        if (store && !clip.frozenFrame) {
            QByteArray parameters;
            QDataStream out(&parameters, QIODevice::WriteOnly);
            const auto timeKey = [&](const core::PreciseTimeUs& value) {
                out << qint64(value.wholeUs) << qint64(value.fraction.numerator())
                    << qint64(value.fraction.denominator());
            };
            const auto optionalTime = [&](const std::optional<core::TimeUs>& value) {
                out << value.has_value() << qint64(value.value_or(0));
            };
            out << qint32(clip.stream.index) << qint32(thumbnailWidth) << qint32(thumbnailHeight);
            out << clip.isStill;
            optionalTime(clip.stream.startUs);
            timeKey(time);
            out << clip.frameRange.has_value() << clip.exactSourceTime.has_value();
            if (const auto& range = clip.frameRange) {
                if (!range->in.presentationPts || !range->out.presentationPts) {
                    return {{}, QStringLiteral("Brak znaczników czasu zakresu miniatury.")};
                }
                out << qint64(*range->in.presentationPts) << qint64(range->in.timeUs)
                    << qint64(*range->out.presentationPts) << qint64(range->out.timeUs);
                if (!clip.exactSourceTime) {
                    timeKey(clip.exactFrameRangeOffset.value_or(
                        core::PreciseTimeUs{clip.frameRangeOffsetUs, {}}));
                }
            }
            if (clip.beforeSourceBoundary) {
                out << clip.beforeSourceBoundary;
            }
            key = cache::CacheStore::makeKey(clip.sourcePath, "thumbnail", 3, parameters);
            if (const auto entry = store->read(key); entry
                && entry->data.size() == thumbnailWidth * thumbnailHeight * pixelBytes) {
                const QImage view(reinterpret_cast<const uchar*>(entry->data.constData()),
                    thumbnailWidth, thumbnailHeight, thumbnailWidth * pixelBytes, QImage::Format_RGB32);
                if (auto image = view.copy(); !image.isNull()) {
                    if (cacheHit) {
                        *cacheHit = true;
                    }
                    return {std::move(image), {}};
                }
            }
        }
        media::VideoReader reader;
        const auto open = reader.openInterruptibly(clip.sourcePath, clip.stream.index, stop);
        if (!open) {
            return stop.stop_requested() ? ThumbnailResult{} : ThumbnailResult{{}, QString::fromStdString(open.error)};
        }
        if (const auto& range = clip.frameRange) {
            if (!range->in.presentationPts || !range->out.presentationPts) {
                return {{}, QStringLiteral("Brak znaczników czasu zakresu miniatury.")};
            }
            const auto first = reader.indexedPresentationTime(*range->in.presentationPts, range->in.timeUs);
            const auto last = reader.indexedPresentationTime(*range->out.presentationPts, range->out.timeUs);
            if (!clip.exactSourceTime) {
                const auto offset = clip.exactFrameRangeOffset.value_or(
                    core::PreciseTimeUs{clip.frameRangeOffsetUs, {}});
                time = core::addSignedPreciseTime(first, offset);
            }
            if (time < first || (clip.beforeSourceBoundary && time == first && range->in.presentationIndex == 0)) {
                return {};
            }
            if (!clip.beforeSourceBoundary) {
                time = std::min(time, last);
            }
        }
        const auto result = clip.frozenFrame ? media::readPlannedVideoFrame(reader, clip, stop)
            : reader.seekThumbnail(time, stop, clip.beforeSourceBoundary);
        if (!result.frame || stop.stop_requested()) {
            return {{}, QString::fromStdString(result.error)};
        }
        const auto pixels = render::renderCpuFrame(*result.frame, thumbnailWidth, thumbnailHeight);
        auto image = QImage(pixels.pixels.data(), pixels.width, pixels.height, pixels.stride,
                            QImage::Format_RGB32).copy();
        if (image.isNull()) {
            return {{}, QStringLiteral("Brak pamięci na miniaturę klipu.")};
        }
        if (!key.isEmpty() && !stop.stop_requested()
            && image.width() == thumbnailWidth && image.height() == thumbnailHeight
            && image.bytesPerLine() == thumbnailWidth * pixelBytes) {
            static_cast<void>(store->write(key, QByteArray(
                reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes())));
        }
        return {std::move(image), {}};
    } catch (const std::exception& error) {
        return {{}, QString::fromUtf8(error.what())};
    }
}

} // namespace montaz::preview
