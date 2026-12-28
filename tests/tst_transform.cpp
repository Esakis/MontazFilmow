#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "preview/PreviewItem.h"
#include "render/CaptionRaster.h"
#include "render/CpuFrame.h"
#include <QDir>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(TRANSFORM_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString asymmetric(const QString &dir) {
  QImage image(640, 360, QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x) {
      const QColor color =
          y < 180
              ? (x < 320 ? QColor(240, 0, 0, 128) : QColor(0, 240, 0, 255))
              : (x < 320 ? QColor(0, 0, 240, 255) : QColor(240, 240, 0, 255));
      image.setPixelColor(x, y, color);
    }
  const auto path = QDir(dir).filePath("asymmetric.png");
  return image.save(path, "PNG") ? path : QString();
}
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
void prepare(EditorController &editor, const QString &png) {
  editor.importUrls({QUrl::fromLocalFile(fixture("B.mp4")),
                     QUrl::fromLocalFile(fixture("A.mp4")),
                     QUrl::fromLocalFile(png)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  editor.showFilm();
}
void seek(EditorController &editor, qint64 timeUs) {
  QVERIFY(editor.requestPreview(timeUs));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor.previewLoading() &&
          editor.frameRevision() == editor.documentRevision() &&
          editor.frameGeneration() == editor.requestGeneration(),
      30000);
  QVERIFY(!editor.previewImage().isNull());
}
const Clip *mainVideo(const Project &project) {
  const auto it = std::find_if(
      project.clips.begin(), project.clips.end(),
      [](const Clip &clip) { return clip.track == TrackKind::Video; });
  return it == project.clips.end() ? nullptr : &*it;
}
void checkColor(const QColor &actual, int red, int green, int blue,
                int tolerance) {
  QVERIFY2(std::abs(actual.red() - red) <= tolerance &&
               std::abs(actual.green() - green) <= tolerance &&
               std::abs(actual.blue() - blue) <= tolerance,
           qPrintable(actual.name()));
}
void checkLayered(const QImage &frame, int tolerance) {
  QVERIFY(!frame.isNull());
  checkColor(frame.pixelColor(80, 70), 0, 0, 250, tolerance);
  checkColor(frame.pixelColor(280, 90), 0, 0, 240, tolerance);
  checkColor(frame.pixelColor(360, 90), 120, 0, 125, tolerance);
  checkColor(frame.pixelColor(280, 270), 240, 240, 0, tolerance);
  checkColor(frame.pixelColor(360, 270), 0, 240, 0, tolerance);
  checkColor(frame.pixelColor(625, 330), 250, 0, 0, tolerance);
  checkColor(frame.pixelColor(580, 330), 0, 0, 250, tolerance);
}
QQuickItem *findItem(QQuickItem *root,
                     const std::function<bool(QQuickItem *)> &test) {
  if (test(root))
    return root;
  for (auto *child : root->childItems())
    if (auto *result = findItem(child, test))
      return result;
  return nullptr;
}
QQuickItem *named(QQuickWindow *window, const QString &name) {
  return findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == name && item->isVisible();
  });
}
QPoint center(QQuickItem *item) {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
      .toPoint();
}
} // namespace

class TransformTest : public QObject {
  Q_OBJECT
private slots:
  void layeredAndExport();
  void mainVideoAndExport();
  void explicitGpuExport();
  void editsAndPersistence();
  void windowWorkflow();
};

void TransformTest::layeredAndExport() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = asymmetric(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png);
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 2), 2, 0));
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 3, 0));
  const auto pngId =
      QString::fromStdString(editor.project().videoLayers[0][0].id);
  const auto topId =
      QString::fromStdString(editor.project().videoLayers[1][0].id);
  QVERIFY(editor.setVideoTransform(pngId, 0., 0., .5, 90.));
  QVERIFY(editor.setVideoTransform(topId, .55, .45, .2, 0.));
  seek(editor, 1000000);
  const auto withoutCaptions =
      editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  checkLayered(withoutCaptions, 35);
  QVERIFY(editor.addCue("R07", "0", "5"));
  seek(editor, 1000000);
  const auto withCaptions =
      editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  checkLayered(withCaptions, 35);
  const auto mask =
      render::rasterizeCaptions(withCaptions.size(), editor.project().cues);
  QVERIFY(!mask.isNull());
  int captionPixels = 0;
  for (int y = 0; y < mask.height(); ++y)
    for (int x = 0; x < mask.width(); ++x)
      if (mask.pixelColor(x, y).alpha() > 200 &&
          qGray(withCaptions.pixel(x, y)) >
              qGray(withoutCaptions.pixel(x, y)) + 50)
        ++captionPixels;
  QVERIFY(captionPixels > 20);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto path = QDir(dir).filePath("layered.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(path.toStdWString()))));
  int count = 0;
  int exportedCaptionPixels = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 0 || count == 30 || count == 149) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      checkLayered(image, 48);
      if (count == 30) {
        for (int y = 0; y < mask.height(); ++y)
          for (int x = 0; x < mask.width(); ++x)
            if (mask.pixelColor(x, y).alpha() > 200 &&
                qGray(image.pixel(x, y)) >
                    qGray(withoutCaptions.pixel(x, y)) + 40)
              ++exportedCaptionPixels;
      }
    }
    ++count;
  }
  QCOMPARE(count, 150);
  QVERIFY(exportedCaptionPixels > 20);
  qInfo() << "R07 klatki" << count << "piksele napisu preview" << captionPixels
          << "eksport" << exportedCaptionPixels;
  qInfo().noquote() << "Warstwy R07:" << dir;
}

void TransformTest::mainVideoAndExport() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = asymmetric(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png);
  const auto *clip = mainVideo(editor.project());
  QVERIFY(clip);
  const auto id = QString::fromStdString(clip->id);
  QVERIFY(editor.setVideoTransform(id, .25, .25, .5, 0.));
  seek(editor, 1000000);
  const auto preview = editor.previewImage();
  checkColor(preview.pixelColor(80, 70), 0, 0, 0, 25);
  checkColor(preview.pixelColor(500, 300), 0, 0, 250, 35);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto path = QDir(dir).filePath("main.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  QVERIFY(result.videoEncoderCalls > 0);
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(path.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 0 || count == 149) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      checkColor(image.pixelColor(80, 70), 0, 0, 0, 30);
      checkColor(image.pixelColor(500, 300), 0, 0, 250, 45);
    }
    ++count;
  }
  QCOMPARE(count, 150);
  qInfo().noquote() << "Transformacja V1 R07:" << dir;
}

void TransformTest::explicitGpuExport() {
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
    QSKIP("Proba NVENC wymaga jawnego MONTAZ_TEST_RTX=1");
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = asymmetric(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png);
  const auto id = QString::fromStdString(mainVideo(editor.project())->id);
  QVERIFY(editor.setVideoTransform(id, .25, .25, .5, 0.));
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::FullRender;
  settings.encoder.preference = exporting::EncoderPreference::Nvidia;
  settings.tryD3D11Nvenc = true;
  const auto path = QDir(dir).filePath("gpu-fallback.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QCOMPARE(result.videoEncoder.route, exporting::VideoEncodeRoute::NvencRam);
  QVERIFY(result.videoEncoder.fallbackReason.find("Transformac") !=
          std::string::npos);
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  QCOMPARE(result.videoFrames, qint64(150));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(path.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 0 || count == 149) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      checkColor(image.pixelColor(80, 70), 0, 0, 0, 30);
      checkColor(image.pixelColor(500, 300), 0, 0, 250, 45);
    }
    ++count;
  }
  QCOMPARE(count, 150);
  qInfo() << "R07 NVENC trasa" << int(result.videoEncoder.route) << "powod"
          << QString::fromStdString(result.videoEncoder.fallbackReason)
          << "klatki" << count;
  qInfo().noquote() << "Eksport GPU R07:" << dir;
}

void TransformTest::editsAndPersistence() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = asymmetric(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  prepare(editor, png);
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 2), 2, 0));
  const auto mainId = QString::fromStdString(mainVideo(editor.project())->id);
  const auto layerId =
      QString::fromStdString(editor.project().videoLayers[0][0].id);
  const auto base = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.setVideoTransform(
      mainId, std::numeric_limits<double>::quiet_NaN(), 0., 1., 0.));
  QVERIFY(!editor.setVideoTransform(
      mainId, 0., std::numeric_limits<double>::infinity(), 1., 0.));
  QVERIFY(!editor.setVideoTransform(mainId, 0., 0., 0., 0.));
  QVERIFY(!editor.setVideoTransform(mainId, 1.e20, 0., 1., 0.));
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.project() == base);
  QVERIFY(editor.setVideoTransform(mainId, .25, .1, .7, 30.));
  const auto transformedMain = editor.project();
  QCOMPARE(editor.documentRevision(), revision + 1);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == base);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == transformedMain);
  QVERIFY(editor.setVideoTransform(layerId, -.2, .15, .4, -90.));
  const auto transformed = editor.project();
  const auto expectedTransform = mainVideo(transformed)->videoTransform;
  const auto layerTransform = transformed.videoLayers[0][0].videoTransform;
  QVERIFY(!expectedTransform.isIdentity());
  QVERIFY(!layerTransform.isIdentity());
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == transformedMain);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == transformed);
  const auto projectFile = QDir(dir).filePath("transform.montaz");
  document.saveFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == transformed,
                           30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  editor.showFilm();
  QVERIFY(editor.selectClip(mainId));
  seek(editor, 1000000);
  const auto expected = editor.previewImage().copy();
  seek(editor, 2000000);
  QVERIFY(editor.splitSelectedClip());
  const auto split = editor.project();
  for (const auto &clip : split.clips)
    if (clip.track == TrackKind::Video)
      QVERIFY(clip.videoTransform == expectedTransform);
  QVERIFY(split.videoLayers[0][0].videoTransform == layerTransform);
  QCOMPARE(std::count_if(
               split.clips.begin(), split.clips.end(),
               [](const Clip &clip) { return clip.track == TrackKind::Video; }),
           2);
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), expected);
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), expected);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == transformed);
  QVERIFY(editor.selectClip(mainId));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 1000000);
  QVERIFY(editor.pasteClip());
  const auto pasted = editor.project();
  for (const auto &clip : pasted.clips)
    if (clip.track == TrackKind::Video)
      QVERIFY(clip.videoTransform == expectedTransform);
  QVERIFY(pasted.videoLayers[0][0].videoTransform == layerTransform);
  QCOMPARE(std::count_if(
               pasted.clips.begin(), pasted.clips.end(),
               [](const Clip &clip) { return clip.track == TrackKind::Video; }),
           2);
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), expected);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == transformed);
  QVERIFY(editor.selectVideoLayerClip(layerId));
  seek(editor, 2000000);
  QVERIFY(editor.splitSelectedClip());
  const auto layerSplit = editor.project();
  QCOMPARE(layerSplit.videoLayers[0].size(), size_t(2));
  for (const auto &clip : layerSplit.videoLayers[0])
    QVERIFY(clip.videoTransform == layerTransform);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == transformed);
  QVERIFY(editor.moveVideoLayerClip(layerId, 5000000));
  const auto movedLayer = editor.project();
  QVERIFY(editor.selectVideoLayerClip(layerId));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 0);
  QVERIFY(editor.pasteClip());
  const auto layerCopy = editor.project();
  QCOMPARE(layerCopy.videoLayers[0].size(), size_t(2));
  for (const auto &clip : layerCopy.videoLayers[0])
    QVERIFY(clip.videoTransform == layerTransform);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == movedLayer);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == transformed);
  qInfo().noquote() << "Projekt, historia, podzial i kopia R07:" << dir;
}

void TransformTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = asymmetric(dir);
  QVERIFY(!png.isEmpty());
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  auto *preview =
      window->findChild<preview::PreviewItem *>(QStringLiteral("previewItem"));
  QVERIFY(editor && preview);
  prepare(*editor, png);
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1) {
    QTRY_VERIFY_WITH_TIMEOUT(preview->gpuDiagnostics().device.decoder !=
                                 gpu::Support::Unchecked,
                             60000);
    QVERIFY2(preview->gpuDiagnostics().hardwareEligible,
             qPrintable(preview->gpuDiagnostics().reason));
    QVERIFY(editor->play());
    QTRY_VERIFY_WITH_TIMEOUT(preview->surfaceCounters().presentedSurfaces >= 3,
                             30000);
    editor->pause();
    qInfo() << "R07 przed transformacja: powierzchnie GPU"
            << preview->surfaceCounters().presentedSurfaces
            << preview->gpuStatus();
  }
  const auto mainId = QString::fromStdString(mainVideo(editor->project())->id);
  QVERIFY(editor->selectClip(mainId));
  seek(*editor, 1000000);
  int openCount = 0;
  auto openDialog = [&]() {
    auto *button = named(window, QStringLiteral("videoTransformButton"));
    QVERIFY(button && button->isEnabled());
    QVERIFY(testui::scrollIntoView(window, button));
    auto *viewport = testui::scrollViewport(button); QVERIFY(viewport);
    qInfo() << "R30 transform button bounds" << button->mapRectToScene(button->boundingRect())
            << "viewport" << viewport->mapRectToScene(viewport->boundingRect());
    if (!window->isActive()) window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    QTest::mouseMove(window, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
    const auto shot = QDir(dir).filePath(QStringLiteral("R30-transform-before-%1.png").arg(++openCount));
    QVERIFY(window->grabWindow().save(shot)); qInfo().noquote() << "R30 transform screenshot:" << shot;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("videoTransformX")),
                             5000);
    auto *dialog = window->findChild<QObject *>(QStringLiteral("videoTransformDialog"));
    QVERIFY(dialog);
    QTRY_VERIFY_WITH_TIMEOUT(dialog->property("opened").toBool(), 5000);
  };
  for (int corner = 1; corner <= 4; ++corner) {
    openDialog();
    if (QTest::currentTestFailed())
      return;
    auto *preset = named(window, QStringLiteral("videoTransformPreset"));
    QVERIFY(preset);
    if (!window->isActive()) window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(preset));
    auto *popup = preset->property("popup").value<QObject *>();
    QVERIFY(popup);
    QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(), 5000);
    qInfo() << "R30 preset opened" << corner << "active" << window->isActive()
            << "index" << preset->property("currentIndex")
            << "highlighted" << preset->property("highlightedIndex");
    QVERIFY(window->isActive());
    QTest::keyClick(window, Qt::Key_Home);
    for (int step = 0; step < corner; ++step)
      QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE_WITH_TIMEOUT(preset->property("highlightedIndex").toInt(), corner, 5000);
    qInfo() << "R30 preset selected" << corner << "index" << preset->property("currentIndex")
            << "highlighted" << preset->property("highlightedIndex");
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(), 5000);
    qInfo() << "R30 preset confirmed" << corner << "index" << preset->property("currentIndex")
            << "transform" << mainVideo(editor->project())->videoTransform.x
            << mainVideo(editor->project())->videoTransform.y
            << mainVideo(editor->project())->videoTransform.scale;
    const auto expectedX = corner % 2 ? -.325 : .325;
    const auto expectedY = corner < 3 ? -.325 : .325;
    QTRY_VERIFY_WITH_TIMEOUT(
        std::abs(mainVideo(editor->project())->videoTransform.x - expectedX) <
                1e-8 &&
            std::abs(mainVideo(editor->project())->videoTransform.y -
                     expectedY) < 1e-8 &&
            std::abs(mainVideo(editor->project())->videoTransform.scale - .25) <
                1e-8,
        5000);
    seek(*editor, 1000000);
    const auto image = editor->previewImage();
    const int x = corner % 2 ? 112 : 528;
    const int y = corner < 3 ? 63 : 297;
    checkColor(image.pixelColor(x, y), 0, 0, 250, 35);
    checkColor(image.pixelColor(320, 180), 0, 0, 0, 25);
  }
  QTest::qWait(300);
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1)
    QTRY_COMPARE_WITH_TIMEOUT(
        preview->gpuStatus().value(QStringLiteral("previewPath")).toString(),
        QStringLiteral("CPU"), 30000);
  const auto screen = window->grabWindow();
  QVERIFY(!screen.isNull());
  QVERIFY(screen.save(QDir(dir).filePath("main-corner.png")));
  const qreal factorX = qreal(screen.width()) / window->width();
  const qreal factorY = qreal(screen.height()) / window->height();
  const double scale =
      std::min(preview->width() / 640., preview->height() / 360.);
  const QPointF local((preview->width() - 640 * scale) / 2 + 528 * scale,
                      (preview->height() - 360 * scale) / 2 + 297 * scale);
  const QPointF scene = preview->mapToScene(local);
  const QPoint point(qRound(scene.x() * factorX), qRound(scene.y() * factorY));
  QVERIFY(screen.rect().contains(point));
  const auto visible = screen.pixelColor(point);
  QVERIFY2(visible.blue() > 140 && visible.red() < 90 && visible.green() < 90,
           qPrintable(visible.name()));
  qInfo() << "R07 prezentacja GPU" << preview->gpuStatus() << "piksel"
          << visible;
  QVERIFY(editor->addVideoLayerClip(sourceId(*editor, 2), 2, 0));
  const auto layerId =
      QString::fromStdString(editor->project().videoLayers[0][0].id);
  QVERIFY(editor->selectVideoLayerClip(layerId));
  seek(*editor, 1000000);
  openDialog();
  if (QTest::currentTestFailed())
    return;
  for (const auto &name :
       {QStringLiteral("videoTransformX"), QStringLiteral("videoTransformY"),
        QStringLiteral("videoTransformScale"),
        QStringLiteral("videoTransformRotation"),
        QStringLiteral("videoTransformPreset"),
        QStringLiteral("videoTransformReset"),
        QStringLiteral("videoTransformApply")}) {
    auto *item = named(window, name);
    QVERIFY2(item, qPrintable(name));
    const QRectF bounds(item->mapToScene(QPointF()),
                        QSizeF(item->width(), item->height()));
    QVERIFY2(QRectF(QPointF(), QSizeF(window->size())).contains(bounds),
             qPrintable(name));
  }
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("layer-dialog.png")));
  const auto setField = [&](const QString &name, const QString &value) {
    auto *field = named(window, name);
    QVERIFY(field);
    if (!window->isActive()) window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    field->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    for (const QChar ch : value) {
      if (ch.isDigit())
        QTest::keyClick(window, Qt::Key(int(Qt::Key_0) + ch.digitValue()));
      else if (ch == '.')
        QTest::keyClick(window, Qt::Key_Period);
      else if (ch == '-')
        QTest::keyClick(window, Qt::Key_Minus);
    }
    qInfo() << "R30 transform field" << name << "expected" << value
            << "actual" << field->property("text") << "active" << window->isActive()
            << "focus" << field->hasActiveFocus();
    QCOMPARE(field->property("text").toString(), value);
  };
  setField(QStringLiteral("videoTransformX"), QStringLiteral("0.25"));
  setField(QStringLiteral("videoTransformY"), QStringLiteral("0.25"));
  setField(QStringLiteral("videoTransformScale"), QStringLiteral("0.5"));
  setField(QStringLiteral("videoTransformRotation"), QStringLiteral("90"));
  if (QTest::currentTestFailed())
    return;
  auto *apply = named(window, QStringLiteral("videoTransformApply"));
  QVERIFY(apply);
  if (!window->isActive()) window->requestActivate();
  QVERIFY(QTest::qWaitForWindowActive(window, 5000));
  QTest::mouseMove(window, center(apply));
  QTRY_VERIFY_WITH_TIMEOUT(apply->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(apply));
  qInfo() << "R30 layer apply" << "active" << window->isActive()
          << "values" << editor->project().videoLayers[0][0].videoTransform.x
          << editor->project().videoLayers[0][0].videoTransform.y
          << editor->project().videoLayers[0][0].videoTransform.scale
          << editor->project().videoLayers[0][0].videoTransform.rotation;
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().videoLayers[0][0].videoTransform ==
                               (VideoTransform{.25, .25, .5, 90.}),
                           5000);
  openDialog();
  if (QTest::currentTestFailed())
    return;
  auto *reset = named(window, QStringLiteral("videoTransformReset"));
  QVERIFY(reset);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(reset));
  QTRY_VERIFY_WITH_TIMEOUT(
      editor->project().videoLayers[0][0].videoTransform.isIdentity(), 5000);
  qInfo().noquote() << "Zrzuty okna R07:" << dir;
  window->close();
}
QTEST_MAIN(TransformTest)
#include "tst_transform.moc"
