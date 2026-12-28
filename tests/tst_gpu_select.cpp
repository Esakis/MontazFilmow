#include "app/EditorController.h"
#include "diagnostics/Metrics.h"
#include "preview/PreviewItem.h"
#include <QDir>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QUuid>
#include <QtTest>
#include <cmath>

using namespace montaz;

class GpuSelectTest : public QObject {
  Q_OBJECT
private slots:
  void decisions();
  void windowWorkflow();
};

void GpuSelectTest::decisions() {
  gpu::DeviceInfo device;
  gpu::AdapterInfo a;
  a.name = QStringLiteral("adapter A");
  a.luid = 17;
  gpu::AdapterInfo b;
  b.name = QStringLiteral("adapter B");
  b.luid = 42;
  device.adapters = {b, a};
  device.renderer.backend = QStringLiteral("Direct3D 11");
  device.renderer.adapter = a;
  device.renderer.d3d11 = gpu::Support::Supported;
  device.decoderAdapter = a;
  device.decoder = gpu::Support::Supported;
  device.nvenc = gpu::Support::Unsupported;
  device.decoderReason = QStringLiteral("decoder");
  device.nvencReason = QStringLiteral("encoder unavailable");
  const auto normal = diagnostics::previewGpuDecision(device, false, gpu::Override::None);
  QVERIFY(normal.hardwareEligible);
  QVERIFY(!normal.reason.isEmpty());
  QCOMPARE(normal.device.renderer.adapter->luid, quint64(17));
  QCOMPARE(normal.device.nvenc, gpu::Support::Unsupported);
  for (auto mode :
       {gpu::Override::NoHardware, gpu::Override::DifferentAdapter, gpu::Override::UnsupportedCodec}) {
    const auto result = diagnostics::previewGpuDecision(device, false, mode);
    QVERIFY(!result.hardwareEligible);
    QVERIFY(!result.reason.isEmpty());
    QCOMPARE(result.overrideMode, mode);
    QCOMPARE(result.device.decoder, device.decoder);
    QCOMPARE(result.device.nvenc, device.nvenc);
    QCOMPARE(result.device.renderer.adapter->luid, quint64(17));
  }
  const auto forced = diagnostics::previewGpuDecision(device, true, gpu::Override::None);
  QVERIFY(forced.forceCpu);
  QVERIFY(!forced.hardwareEligible);
  QVERIFY(!forced.reason.isEmpty());
  device.decoderAdapter = b;
  const auto mismatch = diagnostics::previewGpuDecision(device, false, gpu::Override::None);
  QVERIFY(!mismatch.hardwareEligible);
  QVERIFY(!mismatch.reason.isEmpty());
  device.decoderAdapter = a;
  device.decoder = gpu::Support::Unsupported;
  QVERIFY(!diagnostics::previewGpuDecision(device, false, gpu::Override::None).hardwareEligible);
  device.decoder = gpu::Support::Supported;
  device.renderer.d3d11 = gpu::Support::Unsupported;
  QVERIFY(!diagnostics::previewGpuDecision(device, false, gpu::Override::None).hardwareEligible);
}

void GpuSelectTest::windowWorkflow() {
  using app::EditorController;
  const QString dir =
      QDir(QString::fromUtf8(GPU_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(dir));
  qInfo().noquote() << "T58 evidence:" << dir << "scale" << qgetenv("QT_SCALE_FACTOR");
  for (const QString codec : {QStringLiteral("h264"), QStringLiteral("hevc")}) {
    const QString path = QDir(dir).filePath(codec + QStringLiteral(".mp4"));
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v",
                                                  "error",
                                                  "-nostdin",
                                                  "-n",
                                                  "-f",
                                                  "lavfi",
                                                  "-i",
                                                  "testsrc2=size=320x180:rate=30:duration=2",
                                                  "-an",
                                                  "-c:v",
                                                  codec == "h264" ? "libx264" : "libx265",
                                                  "-preset",
                                                  "ultrafast",
                                                  "-threads",
                                                  "2",
                                                  "-pix_fmt",
                                                  "yuv420p",
                                                  "-color_primaries",
                                                  "bt709",
                                                  "-color_trc",
                                                  "bt709",
                                                  "-colorspace",
                                                  "bt709",
                                                  path});
    QVERIFY2(ffmpeg.waitForStarted(30000), qPrintable(ffmpeg.errorString()));
    QVERIFY(ffmpeg.waitForFinished(180000));
    QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0,
             ffmpeg.readAllStandardError().constData());
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
    auto *controller = window->findChild<EditorController *>();
    auto *preview = window->findChild<preview::PreviewItem *>(QStringLiteral("previewItem"));
    QVERIFY(controller);
    QVERIFY(preview);
    controller->importUrls({QUrl::fromLocalFile(path)});
    QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(), 30000);
    QCOMPARE(controller->sourceModel()->rowCount(), 1);
    const auto id = controller->sourceModel()
                        ->data(controller->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole)
                        .toString();
    QVERIFY(controller->appendSource(id));
    QVERIFY(controller->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && !preview->image().isNull() &&
                                 controller->frameGeneration() == controller->requestGeneration(),
                             30000);
    QTRY_VERIFY_WITH_TIMEOUT(!preview->gpuDiagnostics().device.renderer.backend.isEmpty() &&
                                 preview->gpuDiagnostics().device.decoder != gpu::Support::Unchecked,
                             60000);
    const auto real = preview->gpuDiagnostics().device;
    const auto actualApi = window->rendererInterface()->graphicsApi();
    qInfo() << "Qt renderer graphicsApi" << int(actualApi);
    if (real.renderer.d3d11 == gpu::Support::Supported)
      QCOMPARE(actualApi, QSGRendererInterface::Direct3D11);
    qInfo() << "actual codec" << codec << real.codec << "backend" << real.renderer.backend << "D3D11"
            << int(real.renderer.d3d11) << "decoder" << int(real.decoder) << real.decoderReason << "NVENC"
            << int(real.nvenc) << real.nvencReason << "registered" << real.nvencEncoderRegistered;
    for (const auto &adapter : real.adapters)
      qInfo() << "actual adapter" << adapter.name << "LUID" << Qt::hex << adapter.luid << "vendor"
              << adapter.vendorId << "device" << adapter.deviceId << Qt::dec << "software"
              << adapter.software;
    if (real.renderer.adapter)
      qInfo() << "renderer adapter LUID" << Qt::hex << real.renderer.adapter->luid << Qt::dec;
    if (real.decoderAdapter)
      qInfo() << "decoder adapter LUID" << Qt::hex << real.decoderAdapter->luid << Qt::dec;
    QVERIFY(!real.decoderReason.isEmpty());
    QVERIFY(!real.nvencReason.isEmpty());
    if (real.renderer.d3d11 == gpu::Support::Supported) {
      QVERIFY(real.renderer.adapter.has_value());
      QVERIFY(real.renderer.adapter->luid != 0);
      bool found = false;
      for (const auto &a : real.adapters)
        found |= a.luid == real.renderer.adapter->luid;
      QVERIFY(found);
    }
    auto click = [&](QQuickItem *item) {
      if (!item || !item->isVisible() || !item->isEnabled())
        return false;
      QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                        item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
      return true;
    };
    auto *gpuButton = window->findChild<QQuickItem *>(QStringLiteral("previewGpuButton"));
    QVERIFY(click(gpuButton));
    auto *forceButton = window->findChild<QQuickItem *>(QStringLiteral("previewForceCpu"));
    auto *report = window->findChild<QQuickItem *>(QStringLiteral("previewGpuReport"));
    auto *closeButton = window->findChild<QQuickItem *>(QStringLiteral("previewGpuCloseButton"));
    QVERIFY(forceButton);
    QVERIFY(report);
    QVERIFY(closeButton);
    QTRY_VERIFY_WITH_TIMEOUT(forceButton->isVisible() && report->isVisible(), 5000);
    const QString reportText = report->property("text").toString();
    QVERIFY(reportText.contains(real.renderer.backend));
    QVERIFY(reportText.contains(real.decoderReason));
    QVERIFY(reportText.contains(real.nvencReason));
    QVERIFY(reportText.contains(QStringLiteral("DXGI")));
    const auto beforeFrame = controller->projectFrameIndex();
    const auto beforeRevision = controller->documentRevision();
    QVERIFY(!controller->playing());
    report->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(report->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTest::keyClick(window, Qt::Key_Right);
    QTest::qWait(150);
    QVERIFY(!controller->playing());
    QCOMPARE(controller->projectFrameIndex(), beforeFrame);
    QCOMPARE(controller->documentRevision(), beforeRevision);
    qInfo() << "GPU dialog blocks Space and Right" << beforeFrame << beforeRevision;
    qInfo().noquote() << "GPU dialog report:" << reportText;
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(codec + QStringLiteral("-gpu-dialog.png"))));
    QVERIFY(click(forceButton));
    QTRY_VERIFY_WITH_TIMEOUT(preview->forceCpu(), 5000);
    QVERIFY(report->property("text").toString().contains(QStringLiteral("CPU")));
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(codec + QStringLiteral("-gpu-forced.png"))));
    QVERIFY(click(forceButton));
    QTRY_VERIFY_WITH_TIMEOUT(!preview->forceCpu(), 5000);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!forceButton->isVisible(), 5000);
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    QTest::keyClick(window, Qt::Key_Right);
    QTRY_COMPARE_WITH_TIMEOUT(controller->projectFrameIndex(), beforeFrame + 1, 15000);
    QVERIFY(!controller->playing());
    qInfo() << "GPU dialog Escape closes; Right restored" << beforeFrame << controller->projectFrameIndex();
    QVERIFY(controller->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() &&
                                 controller->frameGeneration() == controller->requestGeneration(),
                             30000);
    const QImage reference = preview->image();
    QVERIFY(reference.width() > 0 && reference.height() > 0);
    QVERIFY(reference.pixelColor(reference.width() / 4, reference.height() / 2) !=
            reference.pixelColor(reference.width() * 3 / 4, reference.height() / 2));
    const struct {
      gpu::Override mode;
      bool cpu;
      const char *name;
    } cases[] = {{gpu::Override::None, false, "actual"},
                 {gpu::Override::NoHardware, false, "no-hardware"},
                 {gpu::Override::DifferentAdapter, false, "different-adapter"},
                 {gpu::Override::UnsupportedCodec, false, "unsupported-codec"},
                 {gpu::Override::None, true, "force-cpu"},
                 {gpu::Override::None, false, "restored"}};
    int caseNumber = 0;
    for (const auto &test : cases) {
      preview->setGpuOverride(test.mode);
      preview->setForceCpu(test.cpu);
      QTRY_VERIFY_WITH_TIMEOUT(preview->gpuDiagnostics().overrideMode == test.mode &&
                                   preview->gpuDiagnostics().forceCpu == test.cpu,
                               10000);
      const auto diag = preview->gpuDiagnostics();
      if (test.mode != gpu::Override::None || test.cpu)
        QVERIFY(!diag.hardwareEligible);
      QVERIFY(!diag.reason.isEmpty());
      QCOMPARE(diag.device.decoder, real.decoder);
      QCOMPARE(diag.device.nvenc, real.nvenc);
      qInfo() << "decision" << codec << test.name << "eligible" << diag.hardwareEligible << "reason"
              << diag.reason << "override" << int(diag.overrideMode) << "forceCpu" << diag.forceCpu;
      const qint64 requestedTime = (++caseNumber % 2) ? 500000 : 1000000;
      QVERIFY(controller->requestPreview(requestedTime));
      QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() &&
                                   controller->frameGeneration() == controller->requestGeneration() &&
                                   !preview->image().isNull(),
                               30000);
      QCOMPARE(preview->image().size(), reference.size());
      QVERIFY(preview->image().pixelColor(reference.width() / 4, reference.height() / 2) !=
              preview->image().pixelColor(reference.width() * 3 / 4, reference.height() / 2));
      QCOMPARE(controller->frameTimeUs(), requestedTime);
      QTest::qWait(150);
      const QImage shot = window->grabWindow();
      QVERIFY(!shot.isNull());
      const auto pic = preview->image();
      const QSizeF fitted = QSizeF(pic.size()).scaled(preview->size(), Qt::KeepAspectRatio);
      const QPointF top = preview->mapToScene(
          QPointF((preview->width() - fitted.width()) / 2, (preview->height() - fitted.height()) / 2));
      const double sx = double(shot.width()) / window->width(), sy = double(shot.height()) / window->height();
      int checked = 0;
      for (int quadrant = 0; quadrant < 4; ++quadrant) {
        const int left = (quadrant % 2) * pic.width() / 2 + 8;
        const int right = (quadrant % 2 + 1) * pic.width() / 2 - 8;
        const int topY = (quadrant / 2) * pic.height() / 2 + 8;
        const int bottom = (quadrant / 2 + 1) * pic.height() / 2 - 8;
        QPoint chosen(-1, -1);
        int bestVariation = 100000;
        for (int y = topY; y < bottom; y += 5) {
          for (int x = left; x < right; x += 5) {
            const QColor center = pic.pixelColor(x, y);
            if (center.red() + center.green() + center.blue() < 60)
              continue;
            int variation = 0;
            for (const QPoint offset : {QPoint(-4, -4), QPoint(4, -4), QPoint(-4, 4), QPoint(4, 4)}) {
              const QColor other = pic.pixelColor(x + offset.x(), y + offset.y());
              variation = std::max(variation, std::abs(center.red() - other.red()) +
                                                  std::abs(center.green() - other.green()) +
                                                  std::abs(center.blue() - other.blue()));
            }
            if (variation < bestVariation) {
              bestVariation = variation;
              chosen = QPoint(x, y);
            }
          }
        }
        QVERIFY(chosen.x() >= 0);
        QVERIFY(bestVariation < 30);
        const QColor expected = pic.pixelColor(chosen);
        const double ux = (chosen.x() + 0.5) / pic.width(), uy = (chosen.y() + 0.5) / pic.height();
        const QColor shown = shot.pixelColor(int((top.x() + ux * fitted.width()) * sx),
                                             int((top.y() + uy * fitted.height()) * sy));
        const int error = std::abs(expected.red() - shown.red()) +
                          std::abs(expected.green() - shown.green()) +
                          std::abs(expected.blue() - shown.blue());
        QVERIFY2(error < 90,
                 qPrintable(QStringLiteral(
                                "Rendered pixel mismatch: expected %1, shown %2, RGB error %3, variation %4")
                                .arg(expected.name(), shown.name())
                                .arg(error)
                                .arg(bestVariation)));
        ++checked;
      }
      qInfo() << "Window rendered CPU pixels" << codec << test.name << checked << "time" << requestedTime;
      QVERIFY(shot.save(QDir(dir).filePath(codec + QLatin1Char('-') + QString::fromLatin1(test.name) +
                                           QStringLiteral(".png"))));
    }
    window->close();
  }
}
QTEST_MAIN(GpuSelectTest)
#include "tst_gpu_select.moc"
