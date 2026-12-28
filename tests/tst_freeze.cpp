#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/ClipModel.h"
#include "preview/PreviewItem.h"
#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include <QProcess>
#include "app/EditorController.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "render/CaptionRaster.h"
#include <QDir>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QStandardPaths>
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
      QDir(QString::fromUtf8(FREEZE_OUTPUT_PATH))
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



static int numberInImage(const QImage &image) {
  if (image.size() != QSize(640, 360)) return -1;
  int result = 0;
  for (int bit = 0; bit < 8; ++bit)
    if (qGray(image.pixel(36 + 48 * bit, 320)) > 127) result |= 1 << bit;
  return result;
}

class FreezeTest : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
  void frame_data();
  void frame();
  void overlayCaptionTransform();
  void laterTracksFractional();
  void markedRange_data();
  void markedRange();
  void audio_data();
  void audio();
  void gpuLongFreeze();
  void windowWorkflow();
};

void FreezeTest::frame_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<bool>("reverse");
  QTest::newRow("CFR") << QStringLiteral("t17-numbered-30.mp4") << false;
  QTest::newRow("VFR") << QStringLiteral("t17-numbered-vfr.mp4") << false;
  QTest::newRow("CFR-reverse") << QStringLiteral("t17-numbered-30.mp4") << true;
}
void FreezeTest::frame() {
  QFETCH(QString, input);
  QFETCH(bool, reverse);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(input);
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(path), QUrl::fromLocalFile(fixture("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  if (reverse) QVERIFY(editor.setClipReversed(id, true));
  const auto initial = editor.project();
  QVERIFY(editor.openSource(sourceId(editor, 0)));
  QVERIFY(!editor.insertFreezeFrame(id, 2000000));
  QVERIFY(editor.project() == initial);
  editor.showFilm();
  QVERIFY(editor.selectClip(id));
  if (!reverse && !input.contains(QStringLiteral("vfr"))) {
    seek(editor, 0);
    QVERIFY(editor.insertFreezeFrame(id, 100000));
    QCOMPARE(projectEndUs(editor.project()), projectEndUs(initial) + qint64(100000));
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == initial);
    QVERIFY(editor.selectClip(id));
  }
  seek(editor, 1000000);
  const auto beforeNumber = numberInImage(editor.previewImage());
  seek(editor, 3000000);
  const auto laterNumber = numberInImage(editor.previewImage());
  seek(editor, 2000000);
  const auto heldNumber = numberInImage(editor.previewImage());
  QVERIFY(heldNumber > 0);
  const auto before = editor.project();
  QVERIFY(editor.requestPreview(3000000));
  QVERIFY(!editor.insertFreezeFrame(id, 2000000));
  QVERIFY(editor.project() == before);
  seek(editor, 2000000);
  QVERIFY(!editor.insertFreezeFrame(id, 99999));
  QVERIFY(!editor.insertFreezeFrame(id, 60000001));
  QVERIFY(!editor.insertFreezeFrame(QStringLiteral("invalid"), 2000000));
  QVERIFY(editor.project() == before);
  QVERIFY(editor.insertFreezeFrame(id, 2000000));
  const auto frozen = editor.project();
  QCOMPARE(projectEndUs(frozen), projectEndUs(before) + qint64(2000000));
  const auto laterSource = sourceId(editor, 1).toStdString();
  int shifted = 0;
  for (const auto &oldClip : before.clips) {
    if (oldClip.sourceId != laterSource ||
        (oldClip.track != TrackKind::Video && oldClip.track != TrackKind::Original))
      continue;
    const auto newClip = std::find_if(frozen.clips.begin(), frozen.clips.end(),
                                      [&](const Clip &clip) { return clip.id == oldClip.id; });
    QVERIFY(newClip != frozen.clips.end());
    QCOMPARE(newClip->startUs, oldClip.startUs + qint64(2000000));
    QVERIFY(newClip->linkId == oldClip.linkId);
    ++shifted;
  }
  QCOMPARE(shifted, 2);
  const auto hold = std::find_if(frozen.clips.begin(), frozen.clips.end(),
                                 [](const Clip &clip) { return clip.freezeFrame.has_value(); });
  QVERIFY(hold != frozen.clips.end());
  QCOMPARE(hold->startUs, qint64(2000000));
  QCOMPARE(clipEndUs(*hold), qint64(4000000));
  QVERIFY(!hold->linkId.has_value());
  const auto freezeId = QString::fromStdString(hold->id);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == frozen);
  const auto file = QDir(dir).filePath("freeze.montaz");
  document.saveFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == frozen, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  const std::vector<std::pair<int, int>> checks = {
      {30, beforeNumber}, {60, heldNumber}, {90, heldNumber},
      {119, heldNumber}, {120, heldNumber}, {150, laterNumber}};
  for (const auto &[frame, wanted] : checks) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    QCOMPARE(numberInImage(editor.previewImage()), wanted);
    qInfo() << "R11 preview" << input << reverse << frame << wanted;
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("freeze.mp4");
  const auto result = exporting::RenderJob(frozen, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, frozen.profile, r);
      });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    const auto check = std::find_if(checks.begin(), checks.end(),
                                    [&](const auto &entry) { return entry.first == count; });
    if (check != checks.end()) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      QCOMPARE(numberInImage(image), check->second);
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  if (!reverse && !input.contains(QStringLiteral("vfr"))) {
    QVERIFY(!editor.setFreezeFrameDuration(freezeId, 99999));
    QVERIFY(!editor.setFreezeFrameDuration(freezeId, 60000001));
    QVERIFY(editor.project() == frozen);
    QVERIFY(editor.setFreezeFrameDuration(freezeId, 60000000));
    QCOMPARE(projectEndUs(editor.project()), projectEndUs(before) + qint64(60000000));
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == frozen);
    QVERIFY(editor.setFreezeFrameDuration(freezeId, 3000000));
    QCOMPARE(projectEndUs(editor.project()), projectEndUs(before) + qint64(3000000));
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == frozen);
    QVERIFY(editor.selectClip(freezeId));
    seek(editor, 3000000);
    QVERIFY(editor.splitSelectedClip());
    const auto split = editor.project();
    QCOMPARE(std::count_if(split.clips.begin(), split.clips.end(),
                           [](const Clip &clip) { return clip.freezeFrame.has_value(); }), 2);
    seek(editor, 3500000);
    QCOMPARE(numberInImage(editor.previewImage()), heldNumber);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == frozen);
    QVERIFY(editor.selectClip(freezeId));
    QVERIFY(editor.copySelectedClip());
    seek(editor, 0);
    QVERIFY(editor.pasteClip());
    const auto copied = editor.project();
    QCOMPARE(std::count_if(copied.clips.begin(), copied.clips.end(),
                           [](const Clip &clip) { return clip.freezeFrame.has_value(); }), 2);
    seek(editor, 1000000);
    QCOMPARE(numberInImage(editor.previewImage()), heldNumber);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == frozen);
    QVERIFY(editor.selectClip(freezeId));
    QVERIFY(editor.removeSelectedClip(true));
    QCOMPARE(projectEndUs(editor.project()), projectEndUs(before));
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == frozen);
  }
  qInfo().noquote() << "R11 video:" << dir << input << "reverse" << reverse << "frames" << count;
}



void FreezeTest::overlayCaptionTransform() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  QImage png(640, 360, QImage::Format_ARGB32);
  png.fill(Qt::transparent);
  for (int y = 0; y < 70; ++y)
    for (int x = 0; x < 160; ++x)
      png.setPixelColor(x, y, QColor(0, 240, 0, 255));
  const auto overlay = QDir(dir).filePath("overlay.png");
  QVERIFY(png.save(overlay, "PNG"));
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(overlay)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.setVideoTransform(id, .2, 0., .5, 0.));
  editor.showFilm();
  seek(editor, 2000000);
  const auto original = editor.previewImage().copy();
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
  const auto withLayer = editor.project();
  QVERIFY(editor.selectClip(id));
  seek(editor, 2000000);
  QVERIFY(!editor.insertFreezeFrame(id, 2000000));
  QVERIFY(editor.project() == withLayer);
  QVERIFY(editor.undo());
  QVERIFY(editor.addCue(QStringLiteral("test"), QStringLiteral("1"), QStringLiteral("3")));
  const auto withCaption = editor.project();
  QVERIFY(editor.selectClip(id));
  seek(editor, 2000000);
  QVERIFY(!editor.insertFreezeFrame(id, 2000000));
  QVERIFY(editor.project() == withCaption);
  QVERIFY(editor.undo());
  QVERIFY(editor.selectClip(id));
  seek(editor, 2000000);
  QVERIFY(editor.insertFreezeFrame(id, 2000000));
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), original);
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
  const auto layer = targetId(editor.project(), 2);
  QVERIFY(editor.setStillDuration(layer, 7000000));
  seek(editor, 3000000);
  const auto withoutCaption = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  const auto green = withoutCaption.pixelColor(80, 35);
  QVERIFY(green.green() > 200 && green.red() < 30 && green.blue() < 30);
  QVERIFY(editor.addCue(QStringLiteral("R11"), QStringLiteral("2"), QStringLiteral("4")));
  seek(editor, 3000000);
  const auto preview = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  const auto mask = render::rasterizeCaptions(preview.size(), editor.project().cues);
  QVERIFY(!mask.isNull());
  int captionPixels = 0;
  for (int y = 0; y < mask.height(); ++y)
    for (int x = 0; x < mask.width(); ++x)
      if (mask.pixelColor(x, y).alpha() > 200 &&
          qGray(preview.pixel(x, y)) > qGray(withoutCaption.pixel(x, y)) + 50)
        ++captionPixels;
  QVERIFY(captionPixels > 20);
  const auto project = editor.project();
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("overlay-freeze.mp4");
  const auto result = exporting::RenderJob(project, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, project.profile, r);
      });
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0, exportedCaptionPixels = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 90) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      const auto color = frame.pixelColor(80, 35);
      QVERIFY(color.green() > 190 && color.red() < 45 && color.blue() < 45);
      for (int y = 0; y < mask.height(); ++y)
        for (int x = 0; x < mask.width(); ++x)
          if (mask.pixelColor(x, y).alpha() > 200 &&
              qGray(frame.pixel(x, y)) > qGray(withoutCaption.pixel(x, y)) + 40)
            ++exportedCaptionPixels;
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  QVERIFY(exportedCaptionPixels > 20);
  qInfo() << "R11 caption pixels preview" << captionPixels << "export" << exportedCaptionPixels;
  qInfo().noquote() << "R11 overlay and caption:" << dir;
}

void FreezeTest::laterTracksFractional() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(png)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 4000000));
  QVERIFY(editor.addCue(QStringLiteral("later"), QStringLiteral("4"), QStringLiteral("4.5")));
  const auto before = editor.project();
  QCOMPARE(before.videoLayers[0].size(), size_t(1));
  QCOMPARE(before.cues.size(), size_t(1));
  const auto id = targetId(before, 1);
  QVERIFY(editor.selectClip(id));
  editor.showFilm();
  seek(editor, frameStartUs(31, Rate(30, 1)));
  const auto wanted = numberInImage(editor.previewImage());
  QVERIFY(editor.insertFreezeFrame(id, 2000000));
  const auto changed = editor.project();
  const auto hold = std::find_if(changed.clips.begin(), changed.clips.end(),
                                 [](const Clip &clip) { return clip.freezeFrame.has_value(); });
  QVERIFY(hold != changed.clips.end());
  QCOMPARE(hold->freezeFrame->source.frame.presentationIndex, std::uint64_t(31));
  QCOMPARE(changed.videoLayers[0][0].startUs, before.videoLayers[0][0].startUs + qint64(2000000));
  QCOMPARE(changed.cues[0].startUs, before.cues[0].startUs + qint64(2000000));
  QCOMPARE(changed.cues[0].endUs, before.cues[0].endUs + qint64(2000000));
  seek(editor, 2000000);
  QCOMPARE(numberInImage(editor.previewImage()), wanted);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == changed);
  qInfo() << "R11 fractional PTS source index" << hold->freezeFrame->source.frame.presentationIndex
          << "later layer" << before.videoLayers[0][0].startUs << changed.videoLayers[0][0].startUs
          << "caption" << before.cues[0].startUs << changed.cues[0].startUs;
}
void FreezeTest::markedRange_data() {
  QTest::addColumn<QString>("input");
  QTest::newRow("CFR") << QStringLiteral("t17-numbered-30.mp4");
  QTest::newRow("VFR") << QStringLiteral("t17-numbered-vfr.mp4");
}
void FreezeTest::markedRange() {
  QFETCH(QString, input);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(input);
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(path)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  QVERIFY(editor.openSource(sourceId(editor, 0)));
  QVERIFY(editor.requestSourceFrame(30));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.sourceFrameIndex() == 30 &&
                           editor.canMarkSourceFrame(), 30000);
  QVERIFY(editor.markSourceIn());
  QVERIFY(editor.requestSourceFrame(89));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.sourceFrameIndex() == 89 &&
                           editor.canMarkSourceFrame(), 30000);
  QVERIFY(editor.markSourceOut());
  QTRY_VERIFY_WITH_TIMEOUT(editor.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
  QVERIFY2(editor.appendSourceRange(), qPrintable(editor.appendError()));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  editor.showFilm();
  seek(editor, 1000000);
  const auto laterNumber = numberInImage(editor.previewImage());
  seek(editor, 500000);
  const auto heldNumber = numberInImage(editor.previewImage());
  const auto before = editor.project();
  QVERIFY(editor.insertFreezeFrame(id, 2000000));
  const auto project = editor.project();
  const auto hold = std::find_if(project.clips.begin(), project.clips.end(),
                                 [](const Clip &clip) { return clip.freezeFrame.has_value(); });
  QVERIFY(hold != project.clips.end());
  QVERIFY(hold->freezeFrame->source.frame.presentationIndex >= 30 &&
          hold->freezeFrame->source.frame.presentationIndex <= 89);
  const std::vector<std::pair<int, int>> checks = {
      {15, heldNumber}, {45, heldNumber}, {74, heldNumber},
      {75, heldNumber}, {90, laterNumber}};
  for (const auto &[frame, wanted] : checks) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    QCOMPARE(numberInImage(editor.previewImage()), wanted);
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("range-freeze.mp4");
  const auto result = exporting::RenderJob(project, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, project.profile, r);
      });
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    const auto check = std::find_if(checks.begin(), checks.end(),
                                    [&](const auto &entry) { return entry.first == count; });
    if (check != checks.end()) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      QCOMPARE(numberInImage(image), check->second);
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  qInfo() << "R11 I/O" << input << "held index" << hold->freezeFrame->source.frame.presentationIndex
          << "duration before" << projectEndUs(before) << "frames" << count;
  qInfo().noquote() << "R11 I/O export:" << dir;
}
void FreezeTest::audio_data() {
  QTest::addColumn<QString>("codec");
  QTest::addColumn<bool>("reverse");
  QTest::newRow("PCM") << QStringLiteral("pcm_s16le") << false;
  QTest::newRow("AAC") << QStringLiteral("aac") << false;
  QTest::newRow("PCM-reverse") << QStringLiteral("pcm_s16le") << true;
  QTest::newRow("AAC-reverse") << QStringLiteral("aac") << true;
}
void FreezeTest::audio() {
  QFETCH(QString, codec);
  QFETCH(bool, reverse);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto input = QDir(dir).filePath(codec == "aac" ? "stereo.mp4" : "stereo.mkv");
  QProcess ffmpeg;
  ffmpeg.start(QString::fromUtf8(FFMPEG_PATH),
      {"-v", "error", "-nostdin", "-i", fixture("t17-numbered-30.mp4"),
       "-f", "lavfi", "-i",
       "aevalsrc=0.12*(0.2+0.15*t)*sin(2*PI*440*t)|0.10*(1-0.15*t)*sin(2*PI*730*t):s=48000:d=5",
       "-map", "0:v:0", "-map", "1:a:0", "-c:v", "copy", "-c:a", codec, "-shortest", input});
  QVERIFY(ffmpeg.waitForFinished(60000));
  QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(input), QUrl::fromLocalFile(fixture("music.wav")),
                     QUrl::fromLocalFile(fixture("voice.mp3"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  if (reverse) QVERIFY(editor.setClipReversed(id, true));
  editor.showFilm();
  seek(editor, 2000000);
  const auto before = editor.project();
  QVERIFY(editor.insertFreezeFrame(id, 2000000));
  const auto frozen = editor.project();
  audio::AudioMixer original(before), changed(frozen);
  const auto compare = [&](int wantedStart, int actualStart) {
    const auto wanted = original.read(wantedStart, 4800);
    const auto actual = changed.read(actualStart, 4800);
    QVERIFY2(bool(wanted), wanted.error.c_str());
    QVERIFY2(bool(actual), actual.error.c_str());
    QCOMPARE(wanted.samples.size(), actual.samples.size());
    double peak = 0.;
    for (size_t i = 0; i < wanted.samples.size(); ++i)
      peak = std::max(peak, std::abs(double(wanted.samples[i] - actual.samples[i])));
    QVERIFY2(peak < .001, qPrintable(QStringLiteral("freeze PCM difference=%1").arg(peak)));
    qInfo() << "R11 PCM" << codec << wantedStart << actualStart << "max difference" << peak;
  };
  compare(24000, 24000);
  compare(120000, 216000);
  const auto silence = changed.read(100800, 86400);
  QVERIFY2(bool(silence), silence.error.c_str());
  for (const float sample : silence.samples) QVERIFY(std::abs(sample) < 1e-6f);
  QVERIFY(editor.addAudioSource(sourceId(editor, 1), int(app::ClipModel::Music), 0));
  QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Voice), 0));
  const auto withTracks = editor.project();
  QVERIFY(editor.undo());
  QVERIFY(editor.undo());
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.addAudioSource(sourceId(editor, 1), int(app::ClipModel::Music), 0));
  QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Voice), 0));
  auto tracksBefore = editor.project();
  auto tracksAfter = withTracks;
  for (auto *project : {&tracksBefore, &tracksAfter})
    for (auto &track : project->tracks)
      if (track.kind == TrackKind::Original) track.muted = true;
  audio::AudioMixer independentBefore(tracksBefore), independentAfter(tracksAfter);
  const auto a = independentBefore.read(0, 7 * 48000);
  const auto b = independentAfter.read(0, 7 * 48000);
  QVERIFY(bool(a) && bool(b));
  QVERIFY(a.samples == b.samples);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("audio-freeze.mp4");
  const auto result = exporting::RenderJob(frozen, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, frozen.profile, r);
      });
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  audio::AudioReader decoder;
  QVERIFY(bool(decoder.open(std::filesystem::path(output.toStdWString()))));
  QVERIFY(decoder.hasAudio());
  const auto decoded = decoder.read(0, 7 * 48000);
  QVERIFY2(bool(decoded), decoded.error.c_str());
  QCOMPARE(decoded.samples.size(), size_t(7 * 48000 * 2));
  double silentPeak = 0.;
  for (int i = 110000; i < 185000; ++i)
    for (int channel = 0; channel < 2; ++channel)
      silentPeak = std::max(silentPeak, std::abs(double(decoded.samples[size_t(i * 2 + channel)])));
  QVERIFY2(silentPeak < .01, qPrintable(QStringLiteral("AAC freeze silence peak=%1").arg(silentPeak)));
  for (const int first : {24000, 216000, 288000}) {
    const auto expected = changed.read(first, 4800);
    QVERIFY2(bool(expected), expected.error.c_str());
    for (int channel = 0; channel < 2; ++channel) {
      double expectedPower = 0., actualPower = 0.;
      for (int i = 0; i < 4800; ++i) {
        const double reference = expected.samples[size_t(i * 2 + channel)];
        const double actual = decoded.samples[size_t((first + i) * 2 + channel)];
        expectedPower += reference * reference;
        actualPower += actual * actual;
      }
      const auto expectedRms = std::sqrt(expectedPower / 4800.);
      const auto actualRms = std::sqrt(actualPower / 4800.);
      QVERIFY(expectedRms > .003 && std::abs(expectedRms - actualRms) < .012);
      qInfo() << "R11 AAC output" << codec << first << channel << expectedRms << actualRms;
    }
  }
  qInfo().noquote() << "R11 audio:" << dir << codec << "AAC silence peak" << silentPeak;
}


void FreezeTest::gpuLongFreeze() {
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
    QSKIP("Proba GPU wymaga MONTAZ_TEST_RTX=1");
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  auto *previewItem = window->findChild<preview::PreviewItem *>(QStringLiteral("previewItem"));
  QVERIFY(editor && previewItem);
  editor->importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  QVERIFY(editor->setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor->project(), 1);
  QVERIFY(editor->selectClip(id));
  editor->showFilm();
  seek(*editor, 2000000);
  const auto held = numberInImage(editor->previewImage());
  QVERIFY(held > 0);
  QVERIFY(editor->insertFreezeFrame(id, 10000000));
  seek(*editor, 2000000);
  QTRY_VERIFY_WITH_TIMEOUT(previewItem->gpuDiagnostics().device.decoder != gpu::Support::Unchecked, 60000);
  QVERIFY2(previewItem->gpuDiagnostics().hardwareEligible, qPrintable(previewItem->gpuDiagnostics().reason));
  const auto baseline = previewItem->surfaceCounters();
  QVERIFY(editor->play());
  QTRY_VERIFY_WITH_TIMEOUT(previewItem->surfaceCounters().presentedSurfaces >= baseline.presentedSurfaces + 3 &&
                           previewItem->frameTimeUs() >= 3000000, 30000);
  QCOMPARE(previewItem->surfaceCounters().fullReadbacks, baseline.fullReadbacks);
  const auto firstImage = previewItem->image();
  QCOMPARE(numberInImage(firstImage), held);
  const auto afterFirst = previewItem->surfaceCounters();
  QCOMPARE(afterFirst.fullReadbacks, baseline.fullReadbacks + 1);
  QTRY_VERIFY_WITH_TIMEOUT(previewItem->frameTimeUs() >= 10000000, 30000);
  QCOMPARE(previewItem->surfaceCounters().fullReadbacks, afterFirst.fullReadbacks);
  const auto laterImage = previewItem->image();
  QCOMPARE(numberInImage(laterImage), held);
  const auto afterLater = previewItem->surfaceCounters();
  QCOMPARE(afterLater.fullReadbacks, afterFirst.fullReadbacks + 1);
  QVERIFY(afterLater.presentedSurfaces > afterFirst.presentedSurfaces);
  QTRY_VERIFY_WITH_TIMEOUT(previewItem->frameTimeUs() >= 12500000, 30000);
  const auto resumed = previewItem->image();
  QVERIFY(numberInImage(resumed) != held);
  const auto finalCounts = previewItem->surfaceCounters();
  QCOMPARE(finalCounts.fullReadbacks, afterLater.fullReadbacks + 1);
  qInfo() << "R11 GPU held" << held << "resumed" << numberInImage(resumed)
          << "surfaces" << baseline.presentedSurfaces << afterFirst.presentedSurfaces
          << afterLater.presentedSurfaces << finalCounts.presentedSurfaces
          << "test readbacks" << finalCounts.fullReadbacks - baseline.fullReadbacks
          << "status" << previewItem->gpuStatus();
  editor->pause();
  window->close();
}
void FreezeTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  editor->importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  QVERIFY(editor->setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor->project(), 1);
  QVERIFY(editor->selectClip(id));
  editor->showFilm();
  seek(*editor, 2000000);
  auto *button = named(window, QStringLiteral("freezeFrameButton"));
  QVERIFY(button && button->isEnabled());
  QVERIFY(testui::scrollIntoView(window, button));
  QTest::mouseMove(window, center(button));
  QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
  QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("freezeFrameDuration")), 5000);
  for (const auto &name : {QStringLiteral("freezeFrameDuration"), QStringLiteral("freezeFrameApply"),
                           QStringLiteral("freezeFrameCancel")}) {
    auto *item = named(window, name);
    QVERIFY2(item, qPrintable(name));
    const QRectF bounds(item->mapToScene(QPointF()), QSizeF(item->width(), item->height()));
    QVERIFY2(QRectF(QPointF(), QSizeF(window->size())).contains(bounds), qPrintable(name));
  }
  auto *duration = named(window, QStringLiteral("freezeFrameDuration"));
  duration->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(duration->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClick(window, Qt::Key_1);
  QTest::keyClick(window, Qt::Key_Comma);
  QTest::keyClick(window, Qt::Key_5);
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("freeze-dialog.png")));
  auto *apply = named(window, QStringLiteral("freezeFrameApply"));
  QVERIFY(apply && apply->isEnabled());
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(apply));
  QTRY_VERIFY_WITH_TIMEOUT(projectEndUs(editor->project()) == qint64(6500000), 5000);
  QCOMPARE(projectEndUs(editor->project()), qint64(6500000));
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("freeze-timeline.png")));
  const auto frozen = editor->project();
  const auto hold = std::find_if(frozen.clips.begin(), frozen.clips.end(),
                                 [](const Clip &clip) { return clip.freezeFrame.has_value(); });
  QVERIFY(hold != frozen.clips.end());
  QVERIFY(editor->selectClip(QString::fromStdString(hold->id)));
  QTRY_VERIFY_WITH_TIMEOUT((button = named(window, QStringLiteral("freezeFrameButton"))) &&
                           button->isEnabled(), 5000);
  QTest::mouseMove(window, center(button));
  QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
  QTRY_VERIFY_WITH_TIMEOUT((duration = named(window, QStringLiteral("freezeFrameDuration"))), 5000);
  duration->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(duration->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClick(window, Qt::Key_2);
  QTest::keyClick(window, Qt::Key_Period);
  QTest::keyClick(window, Qt::Key_5);
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("freeze-resize.png")));
  apply = named(window, QStringLiteral("freezeFrameApply"));
  QVERIFY(apply && apply->isEnabled());
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(apply));
  QTRY_COMPARE_WITH_TIMEOUT(projectEndUs(editor->project()), qint64(7500000), 5000);
  qInfo().noquote() << "R11 window:" << dir;
  window->close();
}
QTEST_MAIN(FreezeTest)
#include "tst_freeze.moc"
