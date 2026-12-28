#pragma once

#include "cache/CacheStore.h"
#include "preview/Peaks.h"

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QString>
#include <QtQmlIntegration/qqmlintegration.h>

#include <memory>

namespace montaz::app { class EditorController; }

namespace montaz::preview {

struct TimelineMediaClip {
    QString id;
    core::AudioClipRange range;
    std::optional<core::Stream> videoStream;
    std::optional<core::ClipTrimTiming> videoTiming;
    bool isStill = false;
};

class TimelineMedia : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Podgląd osi czasu udostępnia kontroler edytora.")
    Q_PROPERTY(quint64 requestCount READ requestCount NOTIFY statisticsChanged)
    Q_PROPERTY(int pendingRequestCount READ pendingRequestCount NOTIFY statisticsChanged)
    Q_PROPERTY(int requestLimit READ requestLimit CONSTANT)
    Q_PROPERTY(qint64 cacheBytes READ cacheBytes NOTIFY statisticsChanged)
    Q_PROPERTY(qint64 cacheLimitBytes READ cacheLimitBytes CONSTANT)
    Q_PROPERTY(bool diskCacheEnabled READ diskCacheEnabled NOTIFY diskCacheChanged)
    Q_PROPERTY(qint64 diskCacheLimitBytes READ diskCacheLimitBytes WRITE setDiskCacheLimitBytes NOTIFY diskCacheChanged)
    Q_PROPERTY(quint64 thumbnailCacheHits READ thumbnailCacheHits NOTIFY statisticsChanged)
    Q_PROPERTY(quint64 peakCacheHits READ peakCacheHits NOTIFY statisticsChanged)
    Q_PROPERTY(bool diskCacheWriteDisabled READ diskCacheWriteDisabled NOTIFY statisticsChanged)

public:
    explicit TimelineMedia(app::EditorController& editor);
    ~TimelineMedia() override;

    Q_INVOKABLE void setViewport(double startUs, double width, double pixelsPerSecond);
    void configureDiskCache(cache::CacheStore::Options options, bool persistLimit = false);
    [[nodiscard]] cache::CacheStore::Options diskCacheOptions() const;
    [[nodiscard]] bool diskCacheEnabled() const;
    [[nodiscard]] qint64 diskCacheLimitBytes() const;
    void setDiskCacheLimitBytes(qint64 bytes);
    [[nodiscard]] quint64 thumbnailCacheHits() const;
    [[nodiscard]] quint64 peakCacheHits() const;
    [[nodiscard]] bool diskCacheWriteDisabled() const;
    void invalidate();
    void stop();

    // Licznik przyjętych żądań jest narastający. Kolejka obejmuje też bieżący odczyt.
    [[nodiscard]] quint64 requestCount() const;
    [[nodiscard]] int pendingRequestCount() const;
    [[nodiscard]] int requestLimit() const;
    // Pamięć pikseli i przedziałów zapisanych dla aktualnego widoku.
    [[nodiscard]] qint64 cacheBytes() const;
    [[nodiscard]] qint64 cacheLimitBytes() const;
    void paintClip(QPainter& painter, const QString& clipId, double startUs, double width,
        double pixelsPerSecond, const QRectF& rect) const;

signals:
    void contentChanged();
    void statisticsChanged();
    void diskCacheChanged();

private:
    void submit();
    void collect();
    void queueDiskCacheConfiguration();
    struct State;
    std::unique_ptr<State> state_;
};

class TimelineMediaItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(TimelineMedia* media READ media WRITE setMedia NOTIFY mediaChanged)
    Q_PROPERTY(QString clipId MEMBER clipId_ NOTIFY geometryKeyChanged)
    Q_PROPERTY(double viewStartUs MEMBER viewStartUs_ NOTIFY geometryKeyChanged)
    Q_PROPERTY(double viewportWidth MEMBER viewportWidth_ NOTIFY geometryKeyChanged)
    Q_PROPERTY(double pixelsPerSecond MEMBER pixelsPerSecond_ NOTIFY geometryKeyChanged)

public:
    explicit TimelineMediaItem(QQuickItem* parent = nullptr);
    TimelineMedia* media() const;
    void setMedia(TimelineMedia* media);
    void paint(QPainter* painter) override;

signals:
    void mediaChanged();
    void geometryKeyChanged();

private:
    QPointer<TimelineMedia> media_;
    QString clipId_;
    double viewStartUs_ = 0;
    double viewportWidth_ = 0;
    double pixelsPerSecond_ = 0;
};

} // namespace montaz::preview
