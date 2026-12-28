#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "audio/AudioReader.h"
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
#include <numbers>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(LAYER_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString overlay(const QString &dir) {
  QImage image(640, 360, QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      image.setPixelColor(x, y,
                          x < 213   ? QColor(0, 240, 0, 255)
                          : x < 426 ? QColor(0, 240, 0, 128)
                                    : QColor(0, 240, 0, 0));
  const auto path = QDir(dir).filePath("overlay.png");
  return image.save(path, "PNG") ? path : QString();
}
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
void prepare(EditorController &editor, const QString &png) {
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4")),
                     QUrl::fromLocalFile(fixture("B.mp4")),
                     QUrl::fromLocalFile(png)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  editor.showFilm();
}
const Clip *sourceClip(const Project &project, const QString &id) {
  for (const auto &layer : project.videoLayers)
    for (const auto &clip : layer)
      if (clip.sourceId == id.toStdString())
        return &clip;
  return nullptr;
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
void checkFrame(const QImage &image, int phase, int tolerance) {
  QVERIFY(!image.isNull());
  const auto pixel = [&](double x) {
    return image.pixelColor(qRound(image.width() * x), image.height() / 2);
  };
  const QColor left = pixel(.16), middle = pixel(.5), right = pixel(.84);
  if (phase == 0) {
    QVERIFY2(left.red() > 160 && left.green() < tolerance &&
                 left.blue() < tolerance,
             qPrintable(left.name()));
    QVERIFY2(right.red() > 160 && right.green() < tolerance &&
                 right.blue() < tolerance,
             qPrintable(right.name()));
  } else if (phase == 1) {
    QVERIFY2(left.blue() > 160 && left.red() < tolerance &&
                 left.green() < tolerance,
             qPrintable(left.name()));
    QVERIFY2(right.blue() > 160 && right.red() < tolerance &&
                 right.green() < tolerance,
             qPrintable(right.name()));
  } else {
    QVERIFY2(left.green() > 180 && left.red() < tolerance &&
                 left.blue() < tolerance,
             qPrintable(left.name()));
    QVERIFY2(std::abs(middle.green() - 120) < tolerance &&
                 middle.red() < tolerance,
             qPrintable(middle.name()));
    if (phase == 2) {
      QVERIFY2(std::abs(middle.blue() - 125) < tolerance,
               qPrintable(middle.name()));
      QVERIFY2(right.blue() > 160 && right.red() < tolerance &&
                   right.green() < tolerance,
               qPrintable(right.name()));
    } else {
      QVERIFY2(middle.blue() < tolerance, qPrintable(middle.name()));
      QVERIFY2(right.red() < tolerance && right.green() < tolerance &&
                   right.blue() < tolerance,
               qPrintable(right.name()));
    }
  }
}
int phaseFor(int frame) {
  return frame < 30 ? 0 : frame < 60 ? 1 : frame < 180 ? 2 : 3;
}
double amplitude(const std::vector<float> &samples, int first, int frames,
                 double frequency) {
  double real = 0, imaginary = 0;
  for (int i = 0; i < frames; ++i) {
    const double angle = 2 * std::numbers::pi * frequency * i / 48000.0;
    const float value = samples[size_t(2 * (first + i))];
    real += value * std::cos(angle);
    imaginary -= value * std::sin(angle);
  }
  return 2 * std::hypot(real, imaginary) / frames;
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
QQuickItem *clipItem(QQuickWindow *window, const Id &id) {
  return findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == QStringLiteral("timelineClip") &&
           item->isVisible() &&
           item->property("clipId").toString() == QString::fromStdString(id);
  });
}
QPoint center(QQuickItem *item) {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
      .toPoint();
}
} // namespace

class VideoLayersTest : public QObject {
  Q_OBJECT
private slots:
  void compositionAndExport();
  void editing();
  void moveCollision();
  void windowWorkflow();
};

void VideoLayersTest::compositionAndExport() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = overlay(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  prepare(editor, png);
  const auto base = editor.project();
  const auto b = sourceId(editor, 1);
  const auto image = sourceId(editor, 2);
  QVERIFY(editor.addVideoLayerClip(b, 2, 1000000));
  QVERIFY(editor.addVideoLayerClip(image, 3, 2000000));
  auto layered = editor.project();
  const auto *v2 = sourceClip(layered, b);
  const auto *v3 = sourceClip(layered, image);
  QVERIFY(v2 && v3);
  QCOMPARE(layered.videoLayers[0].size(), size_t(1));
  QCOMPARE(layered.videoLayers[1].size(), size_t(1));
  QCOMPARE(layered.videoLayers[0][0].id, v2->id);
  QCOMPARE(layered.videoLayers[1][0].id, v3->id);
  QCOMPARE(v2->track, TrackKind::Video);
  QCOMPARE(v3->track, TrackKind::Video);
  QVERIFY(!v2->linkId && !v3->linkId);
  QCOMPARE(
      std::count_if(
          layered.clips.begin(), layered.clips.end(),
          [](const Clip &c) { return c.track == TrackKind::Original; }),
      std::count_if(base.clips.begin(), base.clips.end(), [](const Clip &c) {
        return c.track == TrackKind::Original;
      }));
  for (const auto &clip : base.clips) {
    if (clip.track != TrackKind::Original)
      continue;
    const auto found =
        std::find_if(layered.clips.begin(), layered.clips.end(),
                     [&](const Clip &item) { return item.id == clip.id; });
    QVERIFY(found != layered.clips.end());
    QVERIFY(*found == clip);
  }
  QVERIFY(editor.setStillDuration(QString::fromStdString(v3->id), 6000000));
  layered = editor.project();
  QCOMPARE(projectEndUs(layered), qint64(8000000));
  const auto projectFile = QDir(dir).filePath("layers.montaz");
  document.saveFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  QVERIFY(editor.project() != layered);
  document.openFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == layered,
                           30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  editor.showFilm();
  for (const auto &[t, phase] : {std::pair<qint64, int>{500000, 0},
                                 {1500000, 1},
                                 {2500000, 2},
                                 {5500000, 2},
                                 {6500000, 3},
                                 {7966666, 3}}) {
    seek(editor, t);
    checkFrame(editor.previewImage(), phase, 35);
    qInfo() << "Podglad R06" << t << "phase" << phase;
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("layers.mp4");
  const auto result =
      exporting::RenderJob(editor.project(), settings)
          .run(std::filesystem::path(output.toStdWString()),
               [&](const auto &path, const auto &r) {
                 return exporting::verifyOutput(path, layered.profile, r);
               });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  QVERIFY(result.videoEncoderCalls > 0);
  QCOMPARE(result.videoFrames, qint64(240));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
    const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                       QImage::Format_ARGB32);
    checkFrame(frame, phaseFor(count), 45);
    if (count == 0 || count == 29 || count == 30 || count == 59 ||
        count == 60 || count == 149 || count == 150 || count == 179 ||
        count == 180 || count == 239)
      qInfo() << "Eksport R06 klatka" << count << "faza" << phaseFor(count)
              << "lewa" << frame.pixelColor(102, 180) << "srodek"
              << frame.pixelColor(320, 180) << "prawa"
              << frame.pixelColor(538, 180);
    ++count;
  }
  QCOMPARE(count, 240);
  audio::AudioReader sound;
  QVERIFY(bool(sound.open(std::filesystem::path(output.toStdWString()))));
  QVERIFY(sound.hasAudio());
  const auto pcm = sound.read(0, 8 * 48000);
  QVERIFY2(bool(pcm), pcm.error.c_str());
  QCOMPARE(pcm.samples.size(), size_t(8 * 48000 * 2));
  const auto tone440 = amplitude(pcm.samples, 2 * 48000, 24000, 440.0);
  const auto tone880 = amplitude(pcm.samples, 2 * 48000, 24000, 880.0);
  audio::AudioReader originalSound;
  QVERIFY(bool(originalSound.open(
      std::filesystem::path(fixture("A.mp4").toStdWString()))));
  const auto originalPcm = originalSound.read(0, 3 * 48000);
  QVERIFY2(bool(originalPcm), originalPcm.error.c_str());
  const auto original440 =
      amplitude(originalPcm.samples, 2 * 48000, 24000, 440.0);
  QVERIFY(original440 > .02);
  QVERIFY(std::abs(tone440 / original440 - 1.0) < .12);
  double tailPeak = 0;
  for (size_t i = size_t((5 * 48000 + 12000) * 2); i < pcm.samples.size(); ++i)
    tailPeak = std::max(tailPeak, std::abs(double(pcm.samples[i])));
  QVERIFY(tone440 > .02 && tone440 > tone880 * 10);
  QVERIFY(tailPeak < .005);
  qInfo() << "Audio R06 440 Hz" << tone440 << "wzorzec V1" << original440
          << "880 Hz" << tone880 << "cisza max" << tailPeak;
  qInfo().noquote() << "Projekt i eksport R06:" << dir;
}

void VideoLayersTest::editing() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = overlay(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png);
  const auto b = sourceId(editor, 1);
  const auto image = sourceId(editor, 2);
  QVERIFY(editor.addVideoLayerClip(b, 2, 1000000));
  QVERIFY(editor.addVideoLayerClip(image, 3, 2000000));
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.addVideoLayerClip(b, 2, 3000000));
  QVERIFY(!editor.addVideoLayerClip(b, 1, 0));
  QVERIFY(!editor.addVideoLayerClip(b, 4, 0));
  QVERIFY(!editor.addVideoLayerClip(b, 3, -1));
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  const auto *selected = sourceClip(before, image);
  QVERIFY(selected);
  const auto id = selected->id;
  const auto track = selected->track;
  QVERIFY(editor.selectVideoLayerClip(QString::fromStdString(id)));
  QVERIFY(editor.setStillDuration(QString::fromStdString(id), 6000000));
  const auto resized = editor.project();
  const auto *resizedClip = sourceClip(resized, image);
  QVERIFY(resizedClip);
  QCOMPARE(resizedClip->track, track);
  QCOMPARE(clipEndUs(*resizedClip), qint64(8000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == resized);
  QVERIFY(editor.selectVideoLayerClip(QString::fromStdString(id)));
  QVERIFY(editor.moveVideoLayerClip(QString::fromStdString(id), 4000000));
  const auto moved = editor.project();
  const auto *movedClip = sourceClip(moved, image);
  QVERIFY(movedClip);
  QCOMPARE(movedClip->id, id);
  QCOMPARE(movedClip->track, track);
  QCOMPARE(moved.videoLayers[1].front().id, id);
  QCOMPARE(movedClip->startUs, qint64(4000000));
  QCOMPARE(clipEndUs(*movedClip), qint64(10000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == resized);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == moved);
  QVERIFY(editor.selectVideoLayerClip(QString::fromStdString(id)));
  QVERIFY(editor.removeVideoLayerClip(QString::fromStdString(id)));
  const auto removed = editor.project();
  QVERIFY(!sourceClip(removed, image));
  QVERIFY(sourceClip(removed, b));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == moved);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == removed);
}

void VideoLayersTest::moveCollision() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = overlay(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  prepare(editor, png);
  const auto b = sourceId(editor, 1);
  QVERIFY(editor.addVideoLayerClip(b, 2, 1000000));
  QVERIFY(editor.addVideoLayerClip(b, 2, 7000000));
  const auto before = editor.project();
  QCOMPARE(before.videoLayers[0].size(), size_t(2));
  const auto second = before.videoLayers[0][1].id;
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.moveVideoLayerClip(QString::fromStdString(second), 5000000));
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.project() == before);
}

void VideoLayersTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = overlay(dir);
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
  prepare(*editor, png);
  const QStringList controls{"importButton", "appendButton",
                             "addVideoLayerButton"};
  QRectF previous;
  for (const auto &name : controls) {
    auto *button = named(window, name);
    QVERIFY2(button, qPrintable(name));
    const QRectF rect(button->mapToScene(QPointF()),
                      QSizeF(button->width(), button->height()));
    QVERIFY2(QRectF(QPointF(), QSizeF(window->size())).contains(rect),
             qPrintable(name));
    QVERIFY(previous.isNull() || !previous.intersects(rect));
    previous = rect;
    auto *label = button->property("contentItem").value<QObject *>();
    QVERIFY(label);
    QVERIFY(!label->property("truncated").toBool());
  }
  const auto addFromLibrary = [&](int row, int layer) {
    const auto id = sourceId(*editor, row);
    auto *source = findItem(window->contentItem(), [&](QQuickItem *item) {
      return item->objectName() == QStringLiteral("sourceRow") &&
             item->isVisible() && item->property("sourceId").toString() == id;
    });
    QVERIFY(source);
    auto *sourceList = named(window, QStringLiteral("sourceList"));
    QVERIFY(sourceList);
    sourceList->setProperty("contentY", source->y());
    QTest::qWait(150);
    qInfo() << "Wybor zrodla R06" << row << id << "punkt" << center(source)
            << "rect" << source->width() << source->height();
    QVERIFY(window->grabWindow().save(
        QDir(dir).filePath(QStringLiteral("before-source-%1.png").arg(row))));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(source));
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedSourceId(), id, 5000);
    auto *button = named(window, QStringLiteral("addVideoLayerButton"));
    QVERIFY(button && button->isEnabled());
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QQuickItem *action = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        (action = named(window, layer == 2 ? QStringLiteral("addVideoLayer2")
                                           : QStringLiteral("addVideoLayer3"))),
        5000);
    QVERIFY(action->isEnabled());
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(action));
    QTRY_COMPARE_WITH_TIMEOUT(editor->project().videoLayers[layer - 2].size(),
                              size_t(1), 5000);
  };
  seek(*editor, 1000000);
  addFromLibrary(1, 2);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(editor->project().videoLayers[0][0].startUs, qint64(1000000));
  seek(*editor, 2000000);
  addFromLibrary(2, 3);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(editor->project().videoLayers[1][0].startUs, qint64(2000000));
  seek(*editor, 2500000);
  checkFrame(editor->previewImage(), 2, 35);
  auto *lane2 = named(window, QStringLiteral("videoLayer2"));
  auto *lane3 = named(window, QStringLiteral("videoLayer3"));
  QVERIFY(lane2 && lane3);
  QVERIFY(lane3->mapToScene(QPointF()).y() < lane2->mapToScene(QPointF()).y());
  const auto layerId = editor->project().videoLayers[1][0].id;
  auto layerItem = [&]() {
    return findItem(lane3, [&](QQuickItem *item) {
      return item->isVisible() &&
             item->property("modelData").toMap().value("clipId").toString() ==
                 QString::fromStdString(layerId);
    });
  };
  QQuickItem *tile = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT((tile = layerItem()), 5000);
  QTest::qWait(300);
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("layers.png")));
  const auto beforeMove = editor->project();
  const QPoint from = center(tile);
  const QPoint to = from + QPoint(52, 0);
  const auto cancelRevision = editor->documentRevision();
  QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
  for (int step = 1; step <= 8; ++step)
    QTest::mouseMove(window, from + (to - from) * step / 8, 30);
  QTest::keyClick(window, Qt::Key_Escape);
  QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
  QTest::qWait(100);
  QCOMPARE(editor->documentRevision(), cancelRevision);
  QVERIFY(editor->project() == beforeMove);
  QTRY_VERIFY_WITH_TIMEOUT((tile = layerItem()), 5000);
  QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, center(tile));
  for (int step = 1; step <= 8; ++step)
    QTest::mouseMove(window, from + (to - from) * step / 8, 30);
  QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
  QTRY_COMPARE_WITH_TIMEOUT(editor->project().videoLayers[1][0].startUs,
                            qint64(3000000), 5000);
  QCOMPARE(editor->selectedVideoLayerClipId(), QString::fromStdString(layerId));
  const auto moved = editor->project();
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == beforeMove);
  QVERIFY(editor->redo());
  QVERIFY(editor->project() == moved);
  QTRY_VERIFY_WITH_TIMEOUT((tile = layerItem()), 5000);
  QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, center(tile));
  QQuickItem *duration = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (duration = findItem(
           window->contentItem(),
           [](QQuickItem *item) {
             return item->isVisible() &&
                    item->property("text").toString() ==
                        QStringLiteral("Zmie\u0144 czas zdj\u0119cia\u2026");
           })),
      5000);
  QVERIFY(duration->isEnabled());
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(duration));
  QTRY_VERIFY_WITH_TIMEOUT(window->activeFocusItem(), 5000);
  QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClick(window, Qt::Key_6);
  QTest::keyClick(window, Qt::Key_Return);
  QTRY_COMPARE_WITH_TIMEOUT(clipEndUs(editor->project().videoLayers[1][0]),
                            qint64(9000000), 5000);
  const auto resized = editor->project();
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("resized.png")));
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == moved);
  QVERIFY(editor->redo());
  QVERIFY(editor->project() == resized);
  QTRY_VERIFY_WITH_TIMEOUT((tile = layerItem()), 5000);
  tile->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(tile->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_F10, Qt::ShiftModifier);
  QQuickItem *remove = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (remove = findItem(window->contentItem(),
                         [](QQuickItem *item) {
                           return item->isVisible() &&
                                  item->property("text").toString() ==
                                      QStringLiteral(
                                          "Usu\u0144 klip z warstwy");
                         })),
      5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(remove));
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().videoLayers[1].empty(), 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == resized);
  QTRY_VERIFY_WITH_TIMEOUT((tile = layerItem()), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(tile));
  QTRY_COMPARE_WITH_TIMEOUT(editor->selectedVideoLayerClipId(),
                            QString::fromStdString(layerId), 5000);
  QTest::keyClick(window, Qt::Key_Escape);
  QTRY_VERIFY_WITH_TIMEOUT(editor->selectedVideoLayerClipId().isEmpty(), 5000);
  QVERIFY(editor->project() == resized);
  qInfo().noquote() << "Zrzuty okna R06:" << dir;
  window->close();
}
QTEST_MAIN(VideoLayersTest)
#include "tst_video_layers.moc"
