#include "preview/PreviewItem.h"

#include "preview/FrameWorker.h"

#include <QPainter>
#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QStringList>
#include <QThreadPool>
#include <QtConcurrentRun>
#include <d3d11.h>

#include <utility>

namespace montaz::preview {

namespace {

class NativeVideoNode final : public QSGSimpleTextureNode {
public:
    NativeVideoNode(std::shared_ptr<ID3D11Texture2D> sceneTexture, QSGTexture* texture,
                    quint64 binding, quint64 serial)
        : binding(binding), serial(serial), sceneTexture_(std::move(sceneTexture))
    {
        setOwnsTexture(false);
        setTexture(texture);
    }

    ~NativeVideoNode() override
    {
        // Qt opakowuje uchwyt, a referencję COM utrzymuje węzeł.
        delete texture();
    }

    const quint64 binding;
    const quint64 serial;

private:
    std::shared_ptr<ID3D11Texture2D> sceneTexture_;
};

QString supportLabel(gpu::Support support)
{
    switch (support) {
    case gpu::Support::Supported: return QStringLiteral("Potwierdzona");
    case gpu::Support::Unsupported: return QStringLiteral("Niedostępna");
    default: return QStringLiteral("Niepotwierdzona");
    }
}

QString adapterLabel(const gpu::AdapterInfo& adapter)
{
    const auto name = adapter.name.isEmpty() ? QStringLiteral("Nieznany adapter") : adapter.name;
    return QStringLiteral("%1 (LUID %2)").arg(name).arg(adapter.luid, 16, 16, QLatin1Char('0'));
}

} // namespace

struct PreviewItem::SwapState {
    // Dostęp podczas synchronizacji sceny i przy frameSwapped.
    std::optional<MeasuredFrame> textureFrame;
    QRectF textureArea;
    std::optional<MeasuredFrame> drawn;
    quint64 lastBinding = 0;
    quint64 lastSerial = 0;
    quint64 syncedBinding = 0;
    quint64 syncedSerial = 0;
    std::atomic_bool pacePlayback{false};
};

PreviewItem::PreviewItem(QQuickItem* parent) : QQuickPaintedItem(parent)
{
    setFillColor(Qt::transparent);
    connect(this, &QQuickItem::windowChanged, this, &PreviewItem::observeWindow);
    connect(&gpuWatcher_, &QFutureWatcher<gpu::DeviceInfo>::finished, this, [this] {
        const auto cancellation = std::exchange(gpuCancellation_, {});
        if (!cancellation->load(std::memory_order_relaxed)) {
            gpuDevice_ = gpuWatcher_.result();
            emit gpuDiagnosticsChanged();
        }
        startGpuProbe();
    });
}

PreviewItem::~PreviewItem()
{
    if (controller_ && controller_->previewView_ == this) {
        controller_->previewView_.clear();
    }
    if (controller_ && renderDevice_ && controller_->previewVideoDevice_ == renderDevice_) {
        controller_->setPreviewVideoDevice({});
    }
    disconnect(renderConnection_);
    disconnect(invalidateConnection_);
    if (gpuCancellation_) {
        gpuCancellation_->store(true, std::memory_order_relaxed);
    }
}

void PreviewItem::setForceCpu(bool enabled)
{
    if (forceCpu_ != enabled) {
        forceCpu_ = enabled;
        updatePreviewDevice();
        emit forceCpuChanged();
        emit gpuDiagnosticsChanged();
    }
}

void PreviewItem::setGpuOverride(gpu::Override mode)
{
    if (gpuOverride_ != mode) {
        gpuOverride_ = mode;
        updatePreviewDevice();
        emit gpuDiagnosticsChanged();
    }
}

diagnostics::PreviewGpuDiagnostics PreviewItem::gpuDiagnostics() const
{
    auto status = diagnostics::previewGpuDecision(gpuDevice_, forceCpu_, gpuOverride_);
    if (!forceCpu_ && gpuOverride_ == gpu::Override::None) {
        if (showingSurface_ && renderDevice_ && !importFailed_) {
            status.previewPath = QStringLiteral("D3D11VA / D3D11");
            status.reason = tr("Wyświetlono obraz z dekodera sprzętowego przez D3D11.");
            status.hardwareEligible = true;
        } else if (!surfaceError_.isEmpty()) {
            status.reason = surfaceError_;
        } else if (status.hardwareEligible) {
            status.reason = tr("Można użyć D3D11 w podglądzie zgodnego strumienia.");
        }
    }
    return status;
}

gpu::VideoSurfaceCounters PreviewItem::surfaceCounters() const noexcept
{
    return {presentedSurfaces_,
            controller_ ? controller_->frameWorker_->fullReadbacks() + controller_->previewImageReadbacks_ : 0};
}

gpu::CompositeCounters PreviewItem::compositeCounters() const noexcept
{
    auto counts = controller_ ? controller_->frameWorker_->compositeCounters() : gpu::CompositeCounters{};
    counts.fullReadbacks = surfaceCounters().fullReadbacks;
    return counts;
}

QImage PreviewItem::image() const
{
    return surface_.texture && controller_ ? controller_->previewImage() : image_;
}

QVariantMap PreviewItem::gpuStatus() const
{
    const auto status = gpuDiagnostics();
    const auto& device = status.device;
    const auto counters = surfaceCounters();
    const auto composite = compositeCounters();
    QStringList adapters;
    for (const auto& adapter : device.adapters) {
        adapters.append(adapterLabel(adapter));
    }
    return {
        {QStringLiteral("previewPath"), status.previewPath},
        {QStringLiteral("reason"), status.reason},
        {QStringLiteral("backend"), device.renderer.backend},
        {QStringLiteral("rendererSupport"), supportLabel(device.renderer.d3d11)},
        {QStringLiteral("rendererAdapter"), device.renderer.adapter ? adapterLabel(*device.renderer.adapter) : QString{}},
        {QStringLiteral("decoderAdapter"), device.decoderAdapter ? adapterLabel(*device.decoderAdapter) : QString{}},
        {QStringLiteral("adapters"), adapters},
        {QStringLiteral("decoderSupport"), supportLabel(device.decoder)},
        {QStringLiteral("decoderReason"), device.decoderReason},
        {QStringLiteral("nvencSupport"), supportLabel(device.nvenc)},
        {QStringLiteral("nvencReason"), device.nvencReason},
        {QStringLiteral("hardwareEligible"), status.hardwareEligible},
        {QStringLiteral("presentedSurfaces"), QVariant::fromValue(quint64(counters.presentedSurfaces))},
        {QStringLiteral("fullReadbacks"), QVariant::fromValue(quint64(counters.fullReadbacks))},
        {QStringLiteral("compositedFrames"), QVariant::fromValue(quint64(composite.submittedFrames))},
        {QStringLiteral("captionUploads"), QVariant::fromValue(quint64(composite.captionUploads))},
        {QStringLiteral("captionUploadBytes"), QVariant::fromValue(quint64(composite.captionUploadBytes))},
        {QStringLiteral("compositeSubmissionNs"), QVariant::fromValue(qint64(composite.submissionTime.count()))}
    };
}

void PreviewItem::updateGpuStream()
{
    const auto* frame = controller_ ? controller_->confirmedFrame_.get() : nullptr;
    const auto input = frame ? frame->gpuStream : gpu::StreamInput{};
    const auto stamp = frame ? frame->gpuStreamStamp : std::nullopt;
    if (input != gpuStream_ || stamp != gpuSourceStamp_) {
        gpuStream_ = input;
        gpuSourceStamp_ = stamp;
        gpuDevice_.decoder = gpu::Support::Unchecked;
        gpuDevice_.codec.clear();
        gpuDevice_.decoderReason.clear();
        invalidateGpuProbe();
    }
}

void PreviewItem::setGpuRenderer(gpu::RendererInfo renderer)
{
    if (renderer != gpuRenderer_) {
        gpuRenderer_ = std::move(renderer);
        gpuDevice_ = {};
        gpuDevice_.renderer = gpuRenderer_;
        invalidateGpuProbe();
    }
}

void PreviewItem::invalidateGpuProbe()
{
    if (gpuCancellation_) {
        gpuCancellation_->store(true, std::memory_order_relaxed);
    }
    gpuProbePending_ = !gpuRenderer_.backend.isEmpty();
    startGpuProbe();
    emit gpuDiagnosticsChanged();
}

void PreviewItem::startGpuProbe()
{
    if (!gpuProbePending_ || gpuCancellation_) {
        return;
    }
    gpuProbePending_ = false;
    gpuCancellation_ = std::make_shared<std::atomic_bool>(false);
    static QThreadPool pool;
    pool.setMaxThreadCount(1);
    gpuWatcher_.setFuture(QtConcurrent::run(&pool,
        [renderer = gpuRenderer_, stream = gpuStream_, cancellation = gpuCancellation_] {
            return gpu::inspectDevice(renderer, stream, *cancellation);
        }));
}

void PreviewItem::observeWindow(QQuickWindow* window)
{
    disconnect(syncConnection_);
    disconnect(animationConnection_);
    disconnect(swapConnection_);
    disconnect(renderConnection_);
    disconnect(invalidateConnection_);
    const auto binding = ++windowBinding_;
    renderDevice_.reset();
    importFailed_ = false;
    showingSurface_ = false;
    surfaceError_.clear();
    updatePreviewDevice();
    setGpuRenderer({});
    if (window) {
        const auto sampled = std::make_shared<std::atomic_bool>(false);
        const QPointer<PreviewItem> item(this);
        renderConnection_ = connect(window, &QQuickWindow::beforeRendering, this,
            [item, window, binding, sampled] {
                if (sampled->exchange(true, std::memory_order_relaxed)) {
                    return;
                }
                auto renderer = gpu::inspectRenderer(*window);
                std::shared_ptr<ID3D11Device> device;
                if (renderer.d3d11 == gpu::Support::Supported && renderer.adapter && !renderer.adapter->software) {
                    if (auto* native = static_cast<ID3D11Device*>(window->rendererInterface()->getResource(
                            window, QSGRendererInterface::DeviceResource))) {
                        native->AddRef();
                        device = {native, [](ID3D11Device* value) { value->Release(); }};
                    }
                }
                QMetaObject::invokeMethod(window, [item, binding, renderer = std::move(renderer),
                                                   device = std::move(device)] {
                    if (item && binding == item->windowBinding_) {
                        item->renderDevice_ = device;
                        item->importFailed_ = false;
                        item->setGpuRenderer(renderer);
                        item->updatePreviewDevice();
                    }
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
        invalidateConnection_ = connect(window, &QQuickWindow::sceneGraphInvalidated, this,
            [item, window, binding, sampled] {
                sampled->store(false, std::memory_order_relaxed);
                QMetaObject::invokeMethod(window, [item, binding] {
                    if (item && binding == item->windowBinding_) {
                        item->renderDevice_.reset();
                        item->showingSurface_ = false;
                        item->importFailed_ = false;
                        item->surfaceError_.clear();
                        item->setGpuRenderer({});
                        item->updatePreviewDevice();
                    }
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
        window->update();
    }
    swapState_.reset();
    if (!window || !controller_) {
        return;
    }

    swapState_ = std::make_shared<SwapState>();
    animationConnection_ = connect(window, &QQuickWindow::afterAnimating, this, [this] {
        // GUI może jeszcze zmienić węzeł i powiadomić odbiorców przed synchronizacją sceny.
        const auto state = swapState_;
        const bool pace = controller_ && controller_->previewView_ == this && controller_->usesScenePlayback();
        state->pacePlayback.store(pace, std::memory_order_relaxed);
        if (pace) {
            controller_->syncFilmPlayback();
        }
    });
    syncConnection_ = connect(window, &QQuickWindow::afterSynchronizing, this, [this, window] {
        synchronizedFrame(window);
    }, Qt::DirectConnection);
    const QPointer<PreviewItem> item(this);
    swapConnection_ = connect(window, &QQuickWindow::frameSwapped, this,
        [state = swapState_, window, item, windowBinding = binding] {
        const auto requestNext = [item, window, windowBinding, binding = state->syncedBinding,
                                  serial = state->syncedSerial] {
            if (item && item->windowBinding_ == windowBinding && item->controller_
                && item->controller_->previewView_ == item.data() && item->controller_->usesScenePlayback()) {
                if (item->controllerBinding_ == binding) {
                    item->controller_->scenePlaybackSwapSerial_ = serial;
                }
                window->update();
            }
        };
        const bool pace = state->pacePlayback.load(std::memory_order_relaxed);
        auto drawn = std::exchange(state->drawn, std::nullopt);
        if (!drawn) {
            if (pace) {
                QMetaObject::invokeMethod(window, requestNext, Qt::QueuedConnection);
            }
            return;
        }
        state->lastBinding = drawn->binding;
        state->lastSerial = drawn->serial;
        const auto swappedAt = diagnostics::MetricsClock::now();
        diagnostics::PreviewPresentation presentation{std::move(drawn->identity), swappedAt};
        if (drawn->requestedAt && *drawn->requestedAt <= swappedAt) {
            presentation.requestToPresentation = std::chrono::duration_cast<diagnostics::MetricsDuration>(
                swappedAt - *drawn->requestedAt);
        }
        if (const auto& slot = drawn->playbackSlot) {
            slot->presented(presentation.frame.sourcePreview ? presentation.frame.sourceIndex
                                                             : presentation.frame.projectIndex);
            presentation.playbackSession = slot->session();
        }
        // Zegar i potwierdzenie slotu należą do chwili wymiany, publikacja do GUI.
        QMetaObject::invokeMethod(window,
            [controller = std::move(drawn->controller), serial = drawn->serial, item,
             binding = drawn->binding, hardware = drawn->hardware, windowBinding,
             presentation = std::move(presentation), pace, requestNext]() mutable {
                if (item && item->windowBinding_ == windowBinding && item->controllerBinding_ == binding) {
                    if (hardware) {
                        ++item->presentedSurfaces_;
                    }
                    if (hardware || item->showingSurface_ != hardware) {
                        item->showingSurface_ = hardware;
                        emit item->gpuDiagnosticsChanged();
                    }
                }
                if (controller) {
                    controller->recordPreviewPresentation(serial, std::move(presentation));
                }
                if (pace) {
                    requestNext();
                }
            }, Qt::QueuedConnection);
    }, Qt::DirectConnection);
    update();
}

void PreviewItem::setController(app::EditorController* controller)
{
    if (controller_ == controller) {
        return;
    }
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
        if (controller_->previewView_ == this) {
            controller_->previewView_.clear();
        }
        if (renderDevice_ && controller_->previewVideoDevice_ == renderDevice_) {
            controller_->setPreviewVideoDevice({});
        }
    }
    controller_ = controller;
    ++controllerBinding_;
    if (controller) {
        controller->previewView_ = this;
        connect(controller, &app::EditorController::previewFrameChanged,
                this, &PreviewItem::syncFrame);
        connect(controller, &QObject::destroyed, this, [this] {
            observeWindow(nullptr);
            syncFrame();
            emit controllerChanged();
        });
    }
    if (!swapState_ || !controller) {
        observeWindow(window());
    }
    updatePreviewDevice();
    syncFrame();
    emit controllerChanged();
}

void PreviewItem::updatePreviewDevice()
{
    if (controller_) {
        controller_->setPreviewVideoDevice(forceCpu_ || gpuOverride_ != gpu::Override::None || importFailed_
                                               ? nullptr : renderDevice_);
    }
}

void PreviewItem::syncFrame()
{
    image_ = controller_ ? controller_->previewImage_ : QImage{};
    frameTimeUs_ = controller_ ? controller_->frameTimeUs() : -1;
    frameGeneration_ = controller_ ? controller_->frameGeneration() : 0;
    frameRevision_ = controller_ ? controller_->frameRevision() : 0;
    const auto* frame = controller_ ? controller_->confirmedFrame_.get() : nullptr;
    surface_ = frame ? frame->surface : gpu::VideoSurface{};
    if (!importFailed_) {
        const auto error = frame ? frame->surfaceFallback : QString{};
        if (surfaceError_ != error) {
            surfaceError_ = error;
            emit gpuDiagnosticsChanged();
        }
    }
    frameToPaint_.reset();
    if (controller_ && (!image_.isNull() || surface_.texture)) {
        frameToPaint_.emplace(MeasuredFrame{
            controller_, controllerBinding_, controller_->previewFrameSerial_, controller_->frameIdentity_,
            controller_->frameRequestedAt_, controller_->framePlaybackSlot_, bool(surface_.texture)});
    }
    updateGpuStream();
    update();
    emit frameChanged();
}

void PreviewItem::setThumbnail(const QImage& thumbnail)
{
    if (thumbnail_.cacheKey() != thumbnail.cacheKey()) {
        thumbnail_ = thumbnail;
        update();
        emit thumbnailChanged();
    }
}

void PreviewItem::setNativeSize(bool nativeSize)
{
    if (nativeSize_ != nativeSize) {
        nativeSize_ = nativeSize;
        update();
        emit nativeSizeChanged();
    }
}

void PreviewItem::setNativeRect(const QRectF& rect)
{
    if (nativeRect_ != rect) {
        nativeRect_ = rect;
        if (nativeSize_) {
            update();
        }
        emit nativeRectChanged();
    }
}

QSGNode* PreviewItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data)
{
    paintedArea_ = {};
    QSGNode* node = nullptr;
    auto* native = dynamic_cast<NativeVideoNode*>(oldNode);
    if (surface_.texture && frameToPaint_ && window()) {
        if (!native || native->binding != frameToPaint_->binding || native->serial != frameToPaint_->serial) {
            delete oldNode;
            native = nullptr;
            if (auto* texture = gpu::importVideoSurface(surface_, *window())) {
                native = new NativeVideoNode(surface_.sceneTexture, texture,
                                             frameToPaint_->binding, frameToPaint_->serial);
            } else {
                const QPointer<PreviewItem> item(this);
                QMetaObject::invokeMethod(window(), [item, binding = windowBinding_, serial = frameToPaint_->serial] {
                    if (item && item->windowBinding_ == binding && item->frameToPaint_
                        && item->frameToPaint_->serial == serial && !item->importFailed_) {
                        item->importFailed_ = true;
                        item->surfaceError_ = tr("Nie można użyć tekstury podglądu w scenie Qt. Włączono podgląd CPU.");
                        item->updatePreviewDevice();
                        emit item->gpuDiagnosticsChanged();
                    }
                }, Qt::QueuedConnection);
            }
        }
        if (native) {
            const auto fitted = QSizeF(surface_.size).scaled(size(), Qt::KeepAspectRatio);
            const QRectF centered((width() - fitted.width()) / 2, (height() - fitted.height()) / 2,
                                  fitted.width(), fitted.height());
            const auto target = nativeSize_ ? (nativeRect_.isValid() ? nativeRect_ : boundingRect()) : centered;
            native->setRect(target);
            native->setFiltering(nativeSize_ ? QSGTexture::Nearest : QSGTexture::Linear);
            paintedArea_ = target.intersected(boundingRect());
        }
        node = native;
    } else {
        if (native) {
            delete native;
            oldNode = nullptr;
        }
        node = QQuickPaintedItem::updatePaintNode(oldNode, data);
    }
    if (swapState_) {
        if (!node || !frameToPaint_ || paintedArea_.isEmpty()) {
            swapState_->textureFrame.reset();
        } else {
            // Opis i prostokąt z tej samej aktualizacji co zawartość tekstury.
            swapState_->textureFrame = frameToPaint_;
            swapState_->textureArea = paintedArea_;
        }
    }
    return node;
}

void PreviewItem::synchronizedFrame(QQuickWindow* window)
{
    auto& state = *swapState_;
    // Ostatnia klatka może zostać zsynchronizowana także poza widocznym obszarem.
    // Numer tej synchronizacji służy wyłącznie do zamknięcia odtwarzania.
    state.syncedBinding = controllerBinding_;
    state.syncedSerial = frameToPaint_ ? frameToPaint_->serial : 0;
    state.drawn.reset();
    const auto& frame = state.textureFrame;
    if (!frame || frame->binding != controllerBinding_ || !isVisible() || opacity() <= 0
        || (frame->binding == state.lastBinding && frame->serial == state.lastSerial)) {
        return;
    }
    auto area = mapRectToScene(state.textureArea).intersected(QRectF(QPointF{}, QSizeF(window->size())));
    for (auto* item = parentItem(); item && !area.isEmpty(); item = item->parentItem()) {
        if (item->opacity() <= 0) {
            return;
        }
        if (item->clip()) {
            area = area.intersected(item->mapRectToScene(item->boundingRect()));
        }
    }
    if (!area.isEmpty()) {
        state.drawn = frame;
    }
}

void PreviewItem::paint(QPainter* painter)
{
    const auto& picture = controller_ ? image_ : thumbnail_;
    if (picture.isNull()) {
        return;
    }
    if (nativeSize_) {
        const auto target = nativeRect_.isValid() ? nativeRect_ : boundingRect();
        painter->setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter->drawImage(target, picture);
        paintedArea_ = target.intersected(boundingRect());
        return;
    }
    const auto fitted = QSizeF(picture.size()).scaled(size(), Qt::KeepAspectRatio);
    const QRectF target((width() - fitted.width()) / 2, (height() - fitted.height()) / 2,
                        fitted.width(), fitted.height());
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(target, picture);
    paintedArea_ = target.intersected(boundingRect());
}

} // namespace montaz::preview
