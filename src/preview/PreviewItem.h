#pragma once

#include "app/EditorController.h"
#include "gpu/CompositePass.h"

#include <QFutureWatcher>
#include <QVariantMap>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QtQmlIntegration/qqmlintegration.h>

namespace montaz::preview {

class PreviewItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(montaz::app::EditorController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(QImage image READ image NOTIFY frameChanged)
    Q_PROPERTY(QImage thumbnail READ thumbnail WRITE setThumbnail NOTIFY thumbnailChanged)
    Q_PROPERTY(qint64 frameTimeUs READ frameTimeUs NOTIFY frameChanged)
    Q_PROPERTY(quint64 frameGeneration READ frameGeneration NOTIFY frameChanged)
    Q_PROPERTY(quint64 frameRevision READ frameRevision NOTIFY frameChanged)
    Q_PROPERTY(int imageWidth READ imageWidth NOTIFY frameChanged)
    Q_PROPERTY(int imageHeight READ imageHeight NOTIFY frameChanged)
    Q_PROPERTY(bool nativeSize READ nativeSize WRITE setNativeSize NOTIFY nativeSizeChanged)
    Q_PROPERTY(QRectF nativeRect READ nativeRect WRITE setNativeRect NOTIFY nativeRectChanged)

    Q_PROPERTY(bool forceCpu READ forceCpu WRITE setForceCpu NOTIFY forceCpuChanged)
    Q_PROPERTY(QVariantMap gpuStatus READ gpuStatus NOTIFY gpuDiagnosticsChanged)

public:
    explicit PreviewItem(QQuickItem* parent = nullptr);

    ~PreviewItem() override;
    [[nodiscard]] bool forceCpu() const noexcept { return forceCpu_; }
    void setForceCpu(bool enabled);
    void setGpuOverride(gpu::Override mode);
    [[nodiscard]] diagnostics::PreviewGpuDiagnostics gpuDiagnostics() const;
    [[nodiscard]] QVariantMap gpuStatus() const;
    // Odczyt w GUI. Powierzchnia jest liczona po frameSwapped.
    [[nodiscard]] gpu::VideoSurfaceCounters surfaceCounters() const noexcept;
    [[nodiscard]] gpu::CompositeCounters compositeCounters() const noexcept;

    [[nodiscard]] app::EditorController* controller() const noexcept { return controller_.data(); }
    void setController(app::EditorController* controller);
    [[nodiscard]] QImage image() const;
    [[nodiscard]] QImage thumbnail() const { return thumbnail_; }
    void setThumbnail(const QImage& thumbnail);
    [[nodiscard]] qint64 frameTimeUs() const noexcept { return frameTimeUs_; }
    [[nodiscard]] quint64 frameGeneration() const noexcept { return frameGeneration_; }
    [[nodiscard]] quint64 frameRevision() const noexcept { return frameRevision_; }
    [[nodiscard]] int imageWidth() const noexcept { return surface_.texture ? surface_.size.width() : image_.width(); }
    [[nodiscard]] int imageHeight() const noexcept { return surface_.texture ? surface_.size.height() : image_.height(); }
    [[nodiscard]] bool nativeSize() const noexcept { return nativeSize_; }
    void setNativeSize(bool nativeSize);
    [[nodiscard]] QRectF nativeRect() const noexcept { return nativeRect_; }
    void setNativeRect(const QRectF& rect);
    void paint(QPainter* painter) override;

protected:
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;

signals:
    void forceCpuChanged();
    void gpuDiagnosticsChanged();
    void controllerChanged();
    void frameChanged();
    void thumbnailChanged();
    void nativeSizeChanged();
    void nativeRectChanged();

private:
    struct MeasuredFrame {
        QPointer<app::EditorController> controller;
        quint64 binding;
        quint64 serial;
        diagnostics::PreviewFrameIdentity identity;
        std::optional<diagnostics::MetricsClock::time_point> requestedAt;
        std::shared_ptr<diagnostics::PlaybackFrameSlot> playbackSlot;
        bool hardware = false;
    };
    struct SwapState;
    void syncFrame();
    void observeWindow(QQuickWindow* window);
    void synchronizedFrame(QQuickWindow* window);

    void updateGpuStream();
    void setGpuRenderer(gpu::RendererInfo renderer);
    void invalidateGpuProbe();
    void startGpuProbe();
    void updatePreviewDevice();

    QMetaObject::Connection renderConnection_;
    QMetaObject::Connection invalidateConnection_;
    quint64 windowBinding_ = 0;
    std::optional<core::SourceFileStamp> gpuSourceStamp_;
    gpu::StreamInput gpuStream_;
    gpu::RendererInfo gpuRenderer_;
    gpu::DeviceInfo gpuDevice_;
    QFutureWatcher<gpu::DeviceInfo> gpuWatcher_;
    std::shared_ptr<std::atomic_bool> gpuCancellation_;
    bool gpuProbePending_ = false;
    bool forceCpu_ = false;
    gpu::Override gpuOverride_ = gpu::Override::None;
    std::shared_ptr<ID3D11Device> renderDevice_;
    std::uint64_t presentedSurfaces_ = 0;
    gpu::VideoSurface surface_;
    QString surfaceError_;
    bool showingSurface_ = false;
    bool importFailed_ = false;

    QMetaObject::Connection syncConnection_;
    QMetaObject::Connection animationConnection_;
    QMetaObject::Connection swapConnection_;
    std::shared_ptr<SwapState> swapState_;
    quint64 controllerBinding_ = 0;
    std::optional<MeasuredFrame> frameToPaint_;
    QRectF paintedArea_;

    QPointer<app::EditorController> controller_;
    QImage image_;
    QImage thumbnail_;
    qint64 frameTimeUs_ = -1;
    quint64 frameGeneration_ = 0;
    quint64 frameRevision_ = 0;
    bool nativeSize_ = false;
    QRectF nativeRect_;
};

} // namespace montaz::preview
