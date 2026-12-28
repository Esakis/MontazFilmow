#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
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
#include <numbers>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(KEYFRAME_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString picture(const QString &dir) {
  QImage image(640, 360, QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x) {
      const QColor color =
          y < 180
              ? (x < 320 ? QColor(240, 0, 0, 128) : QColor(0, 240, 0, 255))
              : (x < 320 ? QColor(240, 0, 240, 255) : QColor(240, 240, 0, 255));
      image.setPixelColor(x, y, color);
    }
  const auto path = QDir(dir).filePath("keyframes.png");
  return image.save(path, "PNG") ? path : QString();
}
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
void prepare(EditorController &editor, const QString &png, bool photo,
             int layer) {
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4")),
                     QUrl::fromLocalFile(fixture("B.mp4")),
                     QUrl::fromLocalFile(png)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(
      editor.appendSource(sourceId(editor, layer == 1 ? (photo ? 2 : 0) : 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  if (layer != 1)
    QVERIFY(
        editor.addVideoLayerClip(sourceId(editor, photo ? 2 : 0), layer, 0));
  editor.showFilm();
}
QString targetId(const Project &project, int layer) {
  if (layer > 1) {
    if (layer > 3 || project.videoLayers[layer - 2].empty())
      return {};
    return QString::fromStdString(project.videoLayers[layer - 2].front().id);
  }
  const auto it = std::find_if(
      project.clips.begin(), project.clips.end(),
      [](const Clip &clip) { return clip.track == TrackKind::Video; });
  return it == project.clips.end() ? QString() : QString::fromStdString(it->id);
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
void nearColor(const QColor &actual, int red, int green, int blue,
               int tolerance) {
  QVERIFY2(std::abs(actual.red() - red) <= tolerance &&
               std::abs(actual.green() - green) <= tolerance &&
               std::abs(actual.blue() - blue) <= tolerance,
           qPrintable(actual.name()));
}
double progress(int frame) {
  return std::clamp((frame / 30. - 1.) / 2., 0., 1.);
}
std::vector<QPoint> probes(bool photo, int frame) {
  const double p = progress(frame);
  if (!photo) {
    const int cx = qRound(320 + 640 * (-.25 + .5 * p));
    const int cy = qRound(180 + 360 * (-.2 + .4 * p));
    return {QPoint(cx, cy), QPoint(cx + 100, cy)};
  }
  const double scale = .25 + .25 * p;
  const double radians = (90. * p) * std::numbers::pi / 180.;
  std::vector<QPoint> result;
  for (const auto &[dx, dy] : {std::pair<double, double>{-160., -90.},
                               {160., -90.},
                               {-160., 90.},
                               {160., 90.}})
    result.emplace_back(
        qRound(320 + scale * (std::cos(radians) * dx - std::sin(radians) * dy)),
        qRound(180 +
               scale * (std::sin(radians) * dx + std::cos(radians) * dy)));
  result.emplace_back(30, 30);
  return result;
}
void verify(const QImage &image, bool photo, int layer, int frame,
            int tolerance) {
  QVERIFY(!image.isNull());
  const auto points = probes(photo, frame);
  const int backgroundBlue = layer == 1 ? 0 : 250;
  if (!photo) {
    nearColor(image.pixelColor(points[0]), 250, 0, 0, tolerance);
    nearColor(image.pixelColor(points[1]), 0, 0, backgroundBlue, tolerance);
  } else {
    nearColor(image.pixelColor(points[0]), 120, 0, backgroundBlue / 2,
              tolerance);
    nearColor(image.pixelColor(points[1]), 0, 240, 0, tolerance);
    nearColor(image.pixelColor(points[2]), 240, 0, 240, tolerance);
    nearColor(image.pixelColor(points[3]), 240, 240, 0, tolerance);
    nearColor(image.pixelColor(points[4]), 0, 0, backgroundBlue, tolerance);
  }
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

class KeyframeTest : public QObject {
  Q_OBJECT
private slots:
  void renderAndExport_data();
  void renderAndExport();
  void editingAndPersistence();
  void splitCopyTrim();
  void retime();
  void transitionInteraction();
  void windowWorkflow();
};

void KeyframeTest::renderAndExport_data() {
  QTest::addColumn<bool>("photo");
  QTest::addColumn<int>("layer");
  QTest::newRow("video-V1") << false << 1;
  QTest::newRow("video-V2") << false << 2;
  QTest::newRow("photo-V1") << true << 1;
  QTest::newRow("photo-V3") << true << 3;
}
void KeyframeTest::renderAndExport() {
  QFETCH(bool, photo);
  QFETCH(int, layer);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png, photo, layer);
  const auto id = targetId(editor.project(), layer);
  QVERIFY(!id.isEmpty());
  if (photo) {
    QVERIFY(editor.setTransformKeyframe(id, 1000000, 0., 0., .25, 0.));
    QVERIFY(editor.setTransformKeyframe(id, 3000000, 0., 0., .5, 90.));
  } else {
    QVERIFY(editor.setTransformKeyframe(id, 1000000, -.25, -.2, .25, 0.));
    QVERIFY(editor.setTransformKeyframe(id, 3000000, .25, .2, .25, 0.));
  }
  for (const int frame : {15, 30, 60, 90, 135}) {
    const auto offset = frameStartUs(frame, Rate(30, 1));
    const auto transform = editor.transformAtOffset(id, offset);
    QVERIFY(!transform.isEmpty());
    const double p = progress(frame);
    const double expectedX = photo ? 0. : -.25 + .5 * p;
    const double expectedY = photo ? 0. : -.2 + .4 * p;
    const double expectedScale = photo ? .25 + .25 * p : .25;
    const double expectedRotation = photo ? 90. * p : 0.;
    QVERIFY(std::abs(transform.value("x").toDouble() - expectedX) < 1e-8);
    QVERIFY(std::abs(transform.value("y").toDouble() - expectedY) < 1e-8);
    QVERIFY(std::abs(transform.value("scale").toDouble() - expectedScale) <
            1e-8);
    QVERIFY(std::abs(transform.value("rotation").toDouble() -
                     expectedRotation) < 1e-8);
    seek(editor, offset);
    verify(editor.previewImage(), photo, layer, frame, 35);
    qInfo() << "R09 podglad" << (photo ? "foto" : "film") << "V" << layer
            << "klatka" << frame;
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("keyframes.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(output.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  QCOMPARE(result.videoFrames, qint64(150));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 15 || count == 30 || count == 60 || count == 90 ||
        count == 135) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      verify(frame, photo, layer, count, 50);
    }
    ++count;
  }
  QCOMPARE(count, 150);
  qInfo().noquote() << "Eksport klatek kluczowych R09:" << dir;
}

void KeyframeTest::editingAndPersistence() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  prepare(editor, png, true, 3);
  const auto id = targetId(editor.project(), 3);
  QVERIFY(!id.isEmpty());
  const auto before = editor.project();
  const auto rev = editor.documentRevision();
  const auto audio = std::find_if(
      before.clips.begin(), before.clips.end(),
      [](const Clip &clip) { return clip.track == TrackKind::Original; });
  QVERIFY(audio != before.clips.end());
  QVERIFY(!editor.setTransformKeyframe(QString::fromStdString(audio->id), 0, 0.,
                                       0., 1., 0.));
  QVERIFY(!editor.setTransformKeyframe(id, -1, 0., 0., 1., 0.));
  QVERIFY(!editor.setTransformKeyframe(id, 5000001, 0., 0., 1., 0.));
  QVERIFY(!editor.setTransformKeyframe(
      id, 0, std::numeric_limits<double>::quiet_NaN(), 0., 1., 0.));
  QVERIFY(!editor.setTransformKeyframe(id, 0, 0., 0., 0., 0.));
  QVERIFY(!editor.setTransformKeyframe(
      id, 0, 0., 0., 1., std::numeric_limits<double>::infinity()));
  QCOMPARE(editor.documentRevision(), rev);
  QVERIFY(editor.project() == before);
  QVERIFY(editor.setTransformKeyframe(id, 0, -.2, 0., .5, 0.));
  const auto one = editor.project();
  QCOMPARE(editor.documentRevision(), rev + 1);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == one);
  QVERIFY(editor.setTransformKeyframe(id, 5000000, .2, 0., 1., 90.));
  const auto two = editor.project();
  QCOMPARE(two.videoLayers[1][0].transformKeyframes.points().size(), size_t(2));
  QCOMPARE(two.videoLayers[1][0].transformKeyframes.points()[0].offsetUs,
           qint64(0));
  QCOMPARE(two.videoLayers[1][0].transformKeyframes.points()[1].offsetUs,
           qint64(5000000));
  QVERIFY(editor.setTransformKeyframe(id, 0, -.1, 0., .5, 0.));
  QCOMPARE(
      editor.project().videoLayers[1][0].transformKeyframes.points().size(),
      size_t(2));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == two);
  QVERIFY(editor.removeTransformKeyframe(id, 0));
  const auto removed = editor.project();
  QVERIFY(removed != two);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == two);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == removed);
  QVERIFY(editor.undo());
  QVERIFY(editor.clearTransformKeyframes(id));
  const auto cleared = editor.project();
  QVERIFY(cleared != two);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == two);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == cleared);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == two);
  QVERIFY(editor.applyTransformZoom(id));
  const auto zoom =
      editor.project().videoLayers[1][0].transformKeyframes.points();
  QCOMPARE(zoom.size(), size_t(2));
  QCOMPARE(zoom[0].offsetUs, qint64(0));
  QCOMPARE(zoom[1].offsetUs, qint64(5000000));
  QVERIFY(std::abs(zoom[0].transform.scale - 1.) < 1e-8);
  QVERIFY(std::abs(zoom[1].transform.scale - 1.3) < 1e-8);
  QVERIFY(
      std::abs(editor.transformAtOffset(id, 2500000).value("scale").toDouble() -
               1.15) < 1e-8);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == two);
  const auto file = QDir(dir).filePath("keyframes.montaz");
  document.saveFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == two, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  const auto originalPoints = two.videoLayers[1][0].transformKeyframes;
  QVERIFY(editor.moveVideoLayerClip(id, 5000000));
  const auto moved = editor.project();
  QVERIFY(editor.selectVideoLayerClip(id));
  QVERIFY(editor.copySelectedClip());
  editor.showFilm();
  seek(editor, 0);
  QVERIFY(editor.pasteClip());
  const auto copied = editor.project();
  QCOMPARE(copied.videoLayers[1].size(), size_t(2));
  for (const auto &clip : copied.videoLayers[1])
    QVERIFY(clip.transformKeyframes == originalPoints);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == moved);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == two);
  qInfo().noquote() << "Zapis i historia R09:" << dir;
}

void KeyframeTest::retime() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png, false, 1);
  const auto id = targetId(editor.project(), 1);
  QVERIFY(!id.isEmpty());
  QVERIFY(editor.setTransformKeyframe(id, 0, -.2, 0., 1., 0.));
  QVERIFY(editor.setTransformKeyframe(id, 1000000, .1, .2, 1.1, 30.));
  QVERIFY(editor.setTransformKeyframe(id, 5000000, .3, .4, 1.3, 90.));
  const auto before = editor.project();
  const auto values = editor.transformAtOffset(id, 1000000);
  QVERIFY(editor.setClipRate(id, 1, 2));
  const auto slower = editor.project();
  const auto slowPoints = editor.transformKeyframes(id);
  QCOMPARE(slowPoints.size(), 3);
  QCOMPARE(slowPoints[0].toMap().value("offsetUs").toLongLong(), qint64(0));
  QCOMPARE(slowPoints[1].toMap().value("offsetUs").toLongLong(),
           qint64(2000000));
  QCOMPARE(slowPoints[2].toMap().value("offsetUs").toLongLong(),
           qint64(10000000));
  QCOMPARE(editor.transformAtOffset(id, 2000000), values);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == slower);
  QVERIFY(editor.undo());
  QVERIFY(editor.setClipRate(id, 2, 1));
  const auto fastPoints = editor.transformKeyframes(id);
  QCOMPARE(fastPoints.size(), 3);
  QCOMPARE(fastPoints[0].toMap().value("offsetUs").toLongLong(), qint64(0));
  QCOMPARE(fastPoints[1].toMap().value("offsetUs").toLongLong(),
           qint64(500000));
  QCOMPARE(fastPoints[2].toMap().value("offsetUs").toLongLong(),
           qint64(2500000));
  QCOMPARE(editor.transformAtOffset(id, 500000), values);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
}

void KeyframeTest::transitionInteraction() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png, false, 1);
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(!id.isEmpty());
  QVERIFY(editor.setTransformKeyframe(id, 0, -.25, 0., .25, 0.));
  QVERIFY(editor.setTransformKeyframe(id, 5000000, .25, 0., .25, 0.));
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  const auto check = [&](const QImage &frame, int index, int tolerance) {
    const double cutProgress = double(index - 135) / 30.;
    const double seconds = std::min(double(index) / 30., 5.);
    const double x = -.25 + .5 * seconds / 5.;
    const int centerX = qRound(320 + 640 * x);
    nearColor(frame.pixelColor(centerX, 180), qRound(250 * (1. - cutProgress)),
              0, qRound(250 * cutProgress), tolerance);
    nearColor(frame.pixelColor(80, 180), 0, 0, qRound(250 * cutProgress),
              tolerance);
  };
  for (int index : {142, 157}) {
    seek(editor, frameStartUs(index, Rate(30, 1)));
    check(editor.previewImage(), index, 40);
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto path = QDir(dir).filePath("animated-transition.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QVERIFY(!result.plan.video.canCopy());
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(path.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 142 || count == 157) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      check(frame, count, 50);
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  qInfo().noquote() << "Animacja z przejsciem R09:" << dir;
}

void KeyframeTest::splitCopyTrim() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png, false, 1);
  const auto id = targetId(editor.project(), 1);
  QVERIFY(!id.isEmpty());
  QVERIFY(editor.setTransformKeyframe(id, 0, -.25, 0., .25, 0.));
  QVERIFY(editor.setTransformKeyframe(id, 5000000, .25, 0., .25, 0.));
  QVERIFY(editor.selectClip(id));
  const auto original = editor.project();
  seek(editor, 1000000);
  const auto expected1 = editor.previewImage().copy();
  seek(editor, 2000000);
  const auto expected2 = editor.previewImage().copy();
  seek(editor, 3000000);
  const auto expected3 = editor.previewImage().copy();
  seek(editor, 2000000);
  QVERIFY(editor.splitSelectedClip());
  const auto split = editor.project();
  QCOMPARE(
      std::count_if(split.clips.begin(), split.clips.end(),
                    [](const Clip &c) { return c.track == TrackKind::Video; }),
      2);
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), expected1);
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), expected3);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == original);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 1000000);
  QVERIFY(editor.pasteClip());
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), expected1);
  seek(editor, 6000000);
  QCOMPARE(editor.previewImage(), expected1);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == original);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.beginTrim(id, EditorController::TrimStart));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor.trimState().value(QStringLiteral("loading")).toBool(), 30000);
  QVERIFY(editor.dragTrim(1000000));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor.trimState().value(QStringLiteral("loading")).toBool(), 30000);
  QVERIFY2(
      editor.trimState().value(QStringLiteral("error")).toString().isEmpty(),
      qPrintable(editor.trimState().value(QStringLiteral("error")).toString()));
  QVERIFY(editor.commitTrim());
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
  const auto trimmed = editor.project();
  const auto video = std::find_if(
      trimmed.clips.begin(), trimmed.clips.end(),
      [&](const Clip &clip) { return clip.id == id.toStdString(); });
  QVERIFY(video != trimmed.clips.end());
  QCOMPARE(video->startUs, qint64(1000000));
  QCOMPARE(clipEndUs(*video), qint64(5000000));
  seek(editor, 2000000);
  QCOMPARE(editor.previewImage(), expected2);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == original);
  qInfo().noquote() << "Podzial, kopia i trim R09:" << dir;
}

void KeyframeTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  prepare(*editor, png, false, 1);
  const auto main = targetId(editor->project(), 1);
  QVERIFY(!main.isEmpty());
  QVERIFY(editor->selectClip(main));
  seek(*editor, 1000000);
  const auto openDialog = [&]() {
    auto *button = named(window, QStringLiteral("transformKeyframesButton"));
    QVERIFY(button && button->isEnabled());
    QVERIFY(testui::scrollIntoView(window, button));
    QTest::mouseMove(window, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
    const QRectF bounds(button->mapToScene(QPointF()),
                        QSizeF(button->width(), button->height()));
    QVERIFY(QRectF(QPointF(), QSizeF(window->size())).contains(bounds));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("keyframeX")), 5000);
  };
  const auto click = [&](const QString &name) {
    QQuickItem *button = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        (button = named(window, name)) && button->isEnabled(), 5000);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
  };
  const auto setField = [&](const QString &name, const QString &value) {
    auto *field = named(window, name);
    QVERIFY(field);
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
  };
  openDialog();
  if (QTest::currentTestFailed())
    return;
  for (const auto &name :
       {QStringLiteral("keyframeX"), QStringLiteral("keyframeY"),
        QStringLiteral("keyframeScale"), QStringLiteral("keyframeRotation"),
        QStringLiteral("keyframeSave"), QStringLiteral("keyframeRemove"),
        QStringLiteral("keyframeClear"), QStringLiteral("keyframeZoom"),
        QStringLiteral("keyframeClose")}) {
    auto *item = named(window, name);
    QVERIFY2(item, qPrintable(name));
    const QRectF bounds(item->mapToScene(QPointF()),
                        QSizeF(item->width(), item->height()));
    QVERIFY2(QRectF(QPointF(), QSizeF(window->size())).contains(bounds),
             qPrintable(name));
  }
  QRectF prior;
  for (const auto &name :
       {QStringLiteral("keyframeSave"), QStringLiteral("keyframeRemove"),
        QStringLiteral("keyframeClear"), QStringLiteral("keyframeZoom"),
        QStringLiteral("keyframeClose")}) {
    auto *button = named(window, name);
    QVERIFY(button);
    const QRectF bounds(button->mapToScene(QPointF()),
                        QSizeF(button->width(), button->height()));
    QVERIFY(prior.isNull() || !prior.intersects(bounds));
    prior = bounds;
  }
  setField(QStringLiteral("keyframeX"), QStringLiteral("0.25"));
  setField(QStringLiteral("keyframeY"), QStringLiteral("-0.2"));
  setField(QStringLiteral("keyframeScale"), QStringLiteral("0.5"));
  setField(QStringLiteral("keyframeRotation"), QStringLiteral("90"));
  if (QTest::currentTestFailed())
    return;
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("main-dialog.png")));
  click(QStringLiteral("keyframeSave"));
  if (QTest::currentTestFailed())
    return;
  QTRY_COMPARE_WITH_TIMEOUT(editor->transformKeyframes(main).size(), 1, 5000);
  const auto point = editor->transformKeyframes(main)[0].toMap();
  QCOMPARE(point.value("offsetUs").toLongLong(), qint64(1000000));
  QVERIFY(std::abs(point.value("x").toDouble() - .25) < 1e-8);
  QVERIFY(std::abs(point.value("y").toDouble() + .2) < 1e-8);
  QVERIFY(std::abs(point.value("scale").toDouble() - .5) < 1e-8);
  QVERIFY(std::abs(point.value("rotation").toDouble() - 90.) < 1e-8);
  click(QStringLiteral("keyframeRemove"));
  QTRY_VERIFY_WITH_TIMEOUT(editor->transformKeyframes(main).isEmpty(), 5000);
  click(QStringLiteral("keyframeSave"));
  QTRY_COMPARE_WITH_TIMEOUT(editor->transformKeyframes(main).size(), 1, 5000);
  click(QStringLiteral("keyframeZoom"));
  QTRY_COMPARE_WITH_TIMEOUT(editor->transformKeyframes(main).size(), 2, 5000);
  const auto zoom = editor->transformKeyframes(main);
  QCOMPARE(zoom[0].toMap().value("offsetUs").toLongLong(), qint64(0));
  QCOMPARE(zoom[1].toMap().value("offsetUs").toLongLong(), qint64(5000000));
  QVERIFY(std::abs(zoom[0].toMap().value("scale").toDouble() - 1.) < 1e-8);
  QVERIFY(std::abs(zoom[1].toMap().value("scale").toDouble() - 1.3) < 1e-8);
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("zoom-dialog.png")));
  click(QStringLiteral("keyframeClear"));
  QTRY_VERIFY_WITH_TIMEOUT(editor->transformKeyframes(main).isEmpty(), 5000);
  click(QStringLiteral("keyframeClose"));
  QVERIFY(editor->undo());
  QCOMPARE(editor->transformKeyframes(main).size(), 2);
  QVERIFY(editor->addVideoLayerClip(sourceId(*editor, 2), 3, 0));
  const auto layer = targetId(editor->project(), 3);
  QVERIFY(editor->selectVideoLayerClip(layer));
  seek(*editor, 2000000);
  openDialog();
  if (QTest::currentTestFailed())
    return;
  setField(QStringLiteral("keyframeX"), QStringLiteral("0.25"));
  setField(QStringLiteral("keyframeScale"), QStringLiteral("0.5"));
  if (QTest::currentTestFailed())
    return;
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("layer-dialog.png")));
  click(QStringLiteral("keyframeSave"));
  QTRY_COMPARE_WITH_TIMEOUT(editor->transformKeyframes(layer).size(), 1, 5000);
  QCOMPARE(editor->transformKeyframes(layer)[0]
               .toMap()
               .value("offsetUs")
               .toLongLong(),
           qint64(2000000));
  click(QStringLiteral("keyframeClose"));
  qInfo().noquote() << "Zrzuty okna R09:" << dir;
  window->close();
}
QTEST_MAIN(KeyframeTest)
#include "tst_transform_keyframes.moc"
