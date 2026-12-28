#include "app/DocumentController.h"
#include "app/ClipModel.h"
#include "cache/CacheStore.h"
#include "preview/TimelineMedia.h"
#include "preview/SourceResolver.h"
#include "preview/PreviewItem.h"
#include <QFile>
#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include <QProcess>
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

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(REVERSE_OUTPUT_PATH))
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


class ReverseTest : public QObject {
  Q_OBJECT
private slots:
  void video_data();
  void video();
  void markedRange_data();
  void markedRange();
  void editing();
  void audio_data();
  void audio();
  void proxyPlayback();
  void gpuPlayback();
  void windowWorkflow();
};

void ReverseTest::video_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<int>("layer");
  QTest::newRow("CFR-V1") << QStringLiteral("t17-numbered-30.mp4") << 1;
  QTest::newRow("CFR-V2") << QStringLiteral("t17-numbered-30.mp4") << 2;
  QTest::newRow("CFR-V3") << QStringLiteral("t17-numbered-30.mp4") << 3;
  QTest::newRow("VFR-V1") << QStringLiteral("t17-numbered-vfr.mp4") << 1;
}
void ReverseTest::video() {
  QFETCH(QString, input);
  QFETCH(int, layer);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  const auto path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(input);
  editor.importUrls({QUrl::fromLocalFile(path), QUrl::fromLocalFile(fixture("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, layer == 1 ? 0 : 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  if (layer > 1)
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 0), layer, 0));
  editor.showFilm();
  const auto id = targetId(editor.project(), layer);
  QVERIFY(!id.isEmpty());
  const auto original = editor.project();
  QVERIFY(editor.setClipReversed(id, true));
  const auto reversed = editor.project();
  QVERIFY(reversed != original);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == original);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == reversed);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("reverse.mp4");
  const auto result = exporting::RenderJob(reversed, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, reversed.profile, r);
      });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reference;
  QVERIFY(bool(reference.open(std::filesystem::path(path.toStdWString()))));
  const auto duration = layer == 1 ? clipEndUs(*std::find_if(original.clips.begin(), original.clips.end(),
      [](const Clip &clip) { return clip.track == TrackKind::Video; }))
      : clipEndUs(original.videoLayers[layer - 2].front());
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 0 || count == 30 || count == 60 || count == 120 ||
        qint64(count) == result.videoFrames - 1) {
      seek(editor, frameStartUs(count, Rate(30, 1)));
      const auto preview = editor.previewImage();
      const auto source = input.contains(QStringLiteral("vfr"))
          ? reference.seek(duration - frameStartUs(count, Rate(30, 1)) - 1)
          : reference.seekByIndex(std::uint64_t(149 - count));
      QVERIFY2(source.frame.has_value(), source.error.c_str());
      const auto originalCpu = render::renderCpuFrame(*source.frame, 640, 360);
      const QImage expected(originalCpu.pixels.data(), originalCpu.width, originalCpu.height,
                            originalCpu.stride, QImage::Format_ARGB32);
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      for (int bit = 0; bit < 8; ++bit) {
        const int x = 36 + 48 * bit;
        QVERIFY2(std::abs(qGray(preview.pixel(x, 320)) - qGray(expected.pixel(x, 320))) < 65,
                 qPrintable(QStringLiteral("reference frame=%1 bit=%2").arg(count).arg(bit)));
        QVERIFY2(std::abs(qGray(preview.pixel(x, 320)) - qGray(frame.pixel(x, 320))) < 65,
                 qPrintable(QStringLiteral("frame=%1 bit=%2").arg(count).arg(bit)));
      }
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  qInfo().noquote() << "R10 reverse export:" << dir << input << "layer" << layer << "frames" << count;
}



void ReverseTest::markedRange_data() {
  QTest::addColumn<QString>("input");
  QTest::newRow("CFR") << QStringLiteral("t17-numbered-30.mp4");
  QTest::newRow("VFR") << QStringLiteral("t17-numbered-vfr.mp4");
}
void ReverseTest::markedRange() {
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
  const auto project = editor.project();
  const auto video = std::find_if(project.clips.begin(), project.clips.end(),
                                  [](const Clip &clip) { return clip.track == TrackKind::Video; });
  QVERIFY(video != project.clips.end());
  QVERIFY(video->frameRange.has_value());
  const auto range = *video->frameRange;
  QCOMPARE(range.in.presentationIndex, std::uint64_t(30));
  QCOMPARE(range.out.presentationIndex, std::uint64_t(89));
  const auto id = QString::fromStdString(video->id);
  QVERIFY(editor.setClipReversed(id, true));
  editor.showFilm();
  media::VideoReader reference;
  QVERIFY(bool(reference.open(std::filesystem::path(path.toStdWString()))));
  for (int frame : {0, 1, 15, 30, 45}) {
    const auto offset = frameStartUs(frame, Rate(30, 1));
    QVERIFY(offset < range.durationUs());
    const auto expected = input.contains(QStringLiteral("vfr"))
        ? reference.seek(range.end.timeUs - offset - 1)
        : reference.seekByIndex(std::uint64_t(89 - frame));
    QVERIFY2(expected.frame.has_value(), expected.error.c_str());
    QVERIFY(expected.frame->presentationIndex >= 30 && expected.frame->presentationIndex <= 89);
    const auto cpu = render::renderCpuFrame(*expected.frame, 640, 360);
    const QImage original(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
    seek(editor, offset);
    int actualIndex = 0;
    int expectedIndex = 0;
    for (int bit = 0; bit < 8; ++bit) {
      const int x = 36 + 48 * bit;
      if (qGray(editor.previewImage().pixel(x, 320)) > 127) actualIndex |= (1 << bit);
      if (qGray(original.pixel(x, 320)) > 127) expectedIndex |= (1 << bit);
    }
    qInfo() << "R10 diagnostyka" << input << frame << "offset" << offset
            << "range" << range.in.timeUs << range.end.timeUs
            << "reference" << expected.frame->presentationIndex << "kod" << expectedIndex
            << "preview kod" << actualIndex;
    for (int bit = 0; bit < 8; ++bit) {
      const int x = 36 + 48 * bit;
      QVERIFY2(std::abs(qGray(original.pixel(x, 320)) - qGray(editor.previewImage().pixel(x, 320))) < 65,
               qPrintable(QStringLiteral("range frame=%1 bit=%2").arg(frame).arg(bit)));
    }
    qInfo() << "R10 I/O" << input << "frame" << frame << "expected source index"
            << expected.frame->presentationIndex;
  }
  qInfo().noquote() << "R10 I/O:" << dir;
}
void ReverseTest::editing() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  {
    EditorController stillEditor;
    const auto png = picture(dir);
    QVERIFY(!png.isEmpty());
    stillEditor.importUrls({QUrl::fromLocalFile(png)});
    QTRY_VERIFY_WITH_TIMEOUT(!stillEditor.importing(), 30000);
    QVERIFY(stillEditor.appendSource(sourceId(stillEditor, 0)));
    const auto stillBefore = stillEditor.project();
    QVERIFY(!stillEditor.setClipReversed(targetId(stillBefore, 1), true));
    QVERIFY(stillEditor.project() == stillBefore);
  }
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")),
                     QUrl::fromLocalFile(fixture("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  editor.showFilm();
  const auto id = targetId(editor.project(), 1);
  const auto initial = editor.project();
  QVERIFY(!editor.setClipReversed(QStringLiteral("invalid-id"), true));
  QVERIFY(editor.project() == initial);
  QVERIFY(editor.setClipReversed(id, true));
  QVERIFY(editor.setTransformKeyframe(id, 0, -.2, 0., .5, 0.));
  QVERIFY(editor.setTransformKeyframe(id, 5000000, .2, 0., .5, 0.));
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  const auto changed = editor.project();
  const auto file = QDir(dir).filePath("reverse.montaz");
  document.saveFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == changed, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  seek(editor, 1000000);
  const auto image1 = editor.previewImage().copy();
  seek(editor, 3000000);
  const auto image3 = editor.previewImage().copy();
  QVERIFY(editor.selectClip(id));
  seek(editor, 2000000);
  QVERIFY(editor.splitSelectedClip());
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), image1);
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), image3);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 0);
  QVERIFY(editor.pasteClip());
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), image1);
  seek(editor, 6000000);
  QCOMPARE(editor.previewImage(), image1);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.beginTrim(id, EditorController::TrimStart));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
  QVERIFY(editor.dragTrim(1000000));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
  QVERIFY2(editor.trimState().value("error").toString().isEmpty(),
           qPrintable(editor.trimState().value("error").toString()));
  QVERIFY(editor.commitTrim());
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
  const auto trimmed = editor.project();
  const auto clip = std::find_if(trimmed.clips.begin(), trimmed.clips.end(),
                                 [&](const Clip &c) { return c.id == id.toStdString(); });
  QVERIFY(clip != trimmed.clips.end());
  QCOMPARE(clip->startUs, qint64(1000000));
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), image3);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  qInfo().noquote() << "R10 zapis i edycja:" << dir;
}
void ReverseTest::audio_data() {
  QTest::addColumn<QString>("codec");
  QTest::newRow("PCM") << QStringLiteral("pcm_s16le");
  QTest::newRow("AAC") << QStringLiteral("aac");
}
void ReverseTest::audio() {
  QFETCH(QString, codec);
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
  QCOMPARE(ffmpeg.exitCode(), 0);
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(input), QUrl::fromLocalFile(fixture("music.wav")),
                     QUrl::fromLocalFile(fixture("voice.mp3"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  const auto before = editor.project();
  const auto original = std::find_if(before.clips.begin(), before.clips.end(),
                                     [](const Clip &clip) { return clip.track == TrackKind::Original; });
  QVERIFY(original != before.clips.end());
  const auto audioId = QString::fromStdString(original->id);
  QVERIFY(editor.setClipRate(id, 2, 1));
  const auto fast = editor.project();
  QVERIFY(!editor.setClipReversed(id, true));
  QVERIFY(editor.project() == fast);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.setClipReversed(audioId, true));
  const auto reversed = editor.project();
  const auto reversedAudio = std::find_if(reversed.clips.begin(), reversed.clips.end(),
                                          [&](const Clip &clip) { return clip.id == original->id; });
  QVERIFY(reversedAudio != reversed.clips.end() && reversedAudio->reversed);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.setClipReversed(id, true));
  audio::AudioMixer forward(before), backward(reversed);
  const auto rms = [](const std::vector<float> &samples, int channel) {
    double sum = 0.;
    for (size_t i = size_t(channel); i < samples.size(); i += 2)
      sum += double(samples[i]) * samples[i];
    return std::sqrt(sum / (samples.size() / 2));
  };
  for (int first : {24000, 72000, 120000, 168000, 216000}) {
    constexpr int frames = 4800;
    const auto source = forward.read(240000 - first - frames, frames);
    const auto reverse = backward.read(first, frames);
    QVERIFY2(bool(source), source.error.c_str());
    QVERIFY2(bool(reverse), reverse.error.c_str());
    for (int channel = 0; channel < 2; ++channel) {
      const auto expected = rms(source.samples, channel);
      const auto actual = rms(reverse.samples, channel);
      QVERIFY2(expected > .003 && std::abs(actual - expected) < .008,
               qPrintable(QStringLiteral("sample=%1 channel=%2 expected=%3 actual=%4")
                              .arg(first).arg(channel).arg(expected).arg(actual)));
      double squaredError = 0.;
      for (int i = 0; i < frames; ++i) {
        const double difference = reverse.samples[size_t(2 * i + channel)] -
            source.samples[size_t(2 * (frames - 1 - i) + channel)];
        squaredError += difference * difference;
      }
      const double sampleError = std::sqrt(squaredError / frames);
      QVERIFY2(sampleError < .02,
               qPrintable(QStringLiteral("reverse PCM sample error=%1").arg(sampleError)));
      qInfo() << "R10 PCM" << codec << first << channel << expected << actual
              << "sample RMS error" << sampleError;
    }
  }
  editor.showFilm();
  QVERIFY(editor.selectClip(id));
  seek(editor, 2000000);
  QVERIFY(editor.splitSelectedClip());
  audio::AudioMixer split(editor.project());
  const auto beforeSplit = backward.read(90000, 12000);
  const auto afterSplit = split.read(90000, 12000);
  QVERIFY(bool(beforeSplit) && bool(afterSplit));
  QCOMPARE(beforeSplit.samples.size(), afterSplit.samples.size());
  double splitError = 0.;
  for (size_t i = 0; i < beforeSplit.samples.size(); ++i)
    splitError = std::max(splitError, std::abs(double(beforeSplit.samples[i] - afterSplit.samples[i])));
  QVERIFY2(splitError < .001, qPrintable(QStringLiteral("PCM split error=%1").arg(splitError)));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == reversed);
  QVERIFY(editor.beginTrim(id, EditorController::TrimStart));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
  QVERIFY(editor.dragTrim(1000000));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
  QVERIFY2(editor.trimState().value("error").toString().isEmpty(),
           qPrintable(editor.trimState().value("error").toString()));
  QVERIFY(editor.commitTrim());
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
  audio::AudioMixer trimmed(editor.project());
  const auto originalAfterTrim = backward.read(72000, 4800);
  const auto actualAfterTrim = trimmed.read(72000, 4800);
  QVERIFY(bool(originalAfterTrim) && bool(actualAfterTrim));
  QCOMPARE(originalAfterTrim.samples.size(), actualAfterTrim.samples.size());
  double trimError = 0.;
  for (size_t i = 0; i < originalAfterTrim.samples.size(); ++i)
    trimError = std::max(trimError, std::abs(double(originalAfterTrim.samples[i] - actualAfterTrim.samples[i])));
  QVERIFY2(trimError < .001, qPrintable(QStringLiteral("PCM trim error=%1").arg(trimError)));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == reversed);
  QVERIFY(editor.unlinkClip(id));
  const auto detached = editor.project();
  QVERIFY(editor.setClipReversed(id, false));
  const auto separated = editor.project();
  const auto stillReversed = std::find_if(separated.clips.begin(), separated.clips.end(),
                                          [&](const Clip &clip) { return clip.id == original->id; });
  QVERIFY(stillReversed != separated.clips.end() && stillReversed->reversed);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == detached);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == reversed);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("audio-reverse.mp4");
  const auto result = exporting::RenderJob(reversed, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, reversed.profile, r);
      });
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  audio::AudioReader decoder;
  QVERIFY(bool(decoder.open(std::filesystem::path(output.toStdWString()))));
  QVERIFY(decoder.hasAudio());
  const auto decoded = decoder.read(0, 240000);
  QVERIFY2(bool(decoded), decoded.error.c_str());
  QCOMPARE(decoded.samples.size(), size_t(480000));
  for (int first : {24000, 72000, 120000, 168000, 216000}) {
    const auto expected = backward.read(first, 4800);
    QVERIFY(bool(expected));
    const auto begin = decoded.samples.begin() + 2 * first;
    const std::vector<float> segment(begin, begin + 9600);
    for (int channel = 0; channel < 2; ++channel)
      QVERIFY(std::abs(rms(segment, channel) - rms(expected.samples, channel)) < .012);
  }
  QVERIFY(editor.addAudioSource(sourceId(editor, 1), int(app::ClipModel::Music), 0));
  QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Voice), 0));
  auto independentReversed = editor.project();
  QVERIFY(editor.setClipReversed(id, false));
  auto independentForward = editor.project();
  for (auto *project : {&independentForward, &independentReversed})
    for (auto &track : project->tracks)
      if (track.kind == TrackKind::Original)
        track.muted = true;
  audio::AudioMixer independentA(independentForward), independentB(independentReversed);
  const auto independentBefore = independentA.read(24000, 48000);
  const auto independentAfter = independentB.read(24000, 48000);
  QVERIFY(bool(independentBefore) && bool(independentAfter));
  QVERIFY(independentBefore.samples == independentAfter.samples);
  qInfo().noquote() << "R10 audio:" << dir << codec;
}

static int numberInImage(const QImage &image) {
  if (image.size() != QSize(640, 360)) return -1;
  int result = 0;
  for (int bit = 0; bit < 8; ++bit)
    if (qGray(image.pixel(36 + 48 * bit, 320)) > 127) result |= 1 << bit;
  return result;
}
void ReverseTest::proxyPlayback() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto path = QDir(dir).filePath("source.mp4");
  QVERIFY(QFile::copy(fixture("t17-numbered-vfr.mp4"), path));
  cache::CacheStore::Options options;
  options.directory = QDir(dir).filePath("cache");
  options.limitBytes = 500000000;
  EditorController editor;
  editor.timelineMedia()->configureDiskCache(options, false);
  editor.importUrls({QUrl::fromLocalFile(path)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  const auto source = sourceId(editor, 0);
  QVERIFY(editor.appendSource(source));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  QVERIFY(editor.setClipReversed(targetId(editor.project(), 1), true));
  QVERIFY(editor.openSource(source));
  QTRY_COMPARE_WITH_TIMEOUT(editor.proxyState(), int(preview::ProxyState::Missing), 30000);
  editor.createProxy();
  QTRY_VERIFY_WITH_TIMEOUT(editor.proxyState() == int(preview::ProxyState::Ready) ||
                           editor.proxyState() == int(preview::ProxyState::Failed), 180000);
  QVERIFY2(editor.proxyState() == int(preview::ProxyState::Ready), qPrintable(editor.proxyError()));
  editor.useProxy();
  editor.showFilm();
  seek(editor, 0);
  struct Sample { qint64 source; int image; };
  std::vector<Sample> samples;
  connect(&editor, &EditorController::previewFrameChanged, &editor, [&] {
    if (editor.playing() && editor.previewUsesProxy() && !editor.previewLoading() &&
        (samples.empty() || editor.sourceFrameIndex() != samples.back().source))
      samples.push_back({editor.sourceFrameIndex(), numberInImage(editor.previewImage())});
  });
  QVERIFY(editor.play());
  QTRY_VERIFY_WITH_TIMEOUT(samples.size() >= 8, 30000);
  editor.pause();
  for (const auto &sample : samples) {
    QCOMPARE(sample.image, int(sample.source + 1));
    qInfo() << "R10 proxy source" << sample.source << "number" << sample.image;
  }
  QVERIFY(samples.front().source > samples.back().source);
  qInfo().noquote() << "R10 proxy:" << dir;
}
void ReverseTest::gpuPlayback() {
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
  QVERIFY(editor->setClipReversed(targetId(editor->project(), 1), true));
  QTRY_VERIFY_WITH_TIMEOUT(previewItem->gpuDiagnostics().device.decoder != gpu::Support::Unchecked, 60000);
  QVERIFY2(previewItem->gpuDiagnostics().hardwareEligible, qPrintable(previewItem->gpuDiagnostics().reason));
  editor->showFilm();
  QVERIFY(editor->play());
  QTRY_VERIFY_WITH_TIMEOUT(previewItem->surfaceCounters().presentedSurfaces >= 5, 30000);
  QCOMPARE(previewItem->surfaceCounters().fullReadbacks, std::uint64_t(0));
  const auto count = previewItem->surfaceCounters().presentedSurfaces;
  const auto source = editor->sourceFrameIndex();
  const auto image = previewItem->image();
  QCOMPARE(numberInImage(image), int(source + 1));
  editor->pause();
  QTRY_VERIFY_WITH_TIMEOUT(!editor->playing() && !editor->previewLoading(), 30000);
  qInfo() << "R10 GPU surfaces" << count << "source" << source << "number" << numberInImage(image)
          << "status" << previewItem->gpuStatus();
  window->close();
}
void ReverseTest::windowWorkflow() {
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
  editor->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  QVERIFY(editor->addVideoLayerClip(sourceId(*editor, 0), 2, 0));
  QVERIFY(editor->addVideoLayerClip(sourceId(*editor, 0), 3, 0));
  const auto id = targetId(editor->project(), 1);
  QVERIFY(editor->selectClip(id));
  QQuickItem *button = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT((button = named(window, QStringLiteral("clipReverseButton"))) && button->isEnabled(), 5000);
  const QRectF bounds(button->mapToScene(QPointF()), QSizeF(button->width(), button->height()));
  QVERIFY(QRectF(QPointF(), QSizeF(window->size())).contains(bounds));
  const auto before = editor->project();
  qInfo() << "R10 UI geometry" << bounds << "checked" << button->property("checked")
          << "dir" << dir;
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("reverse-before.png")));
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
  qInfo() << "R10 UI after click checked" << button->property("checked")
          << "error" << editor->property("reverseEditError");
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() != before, 5000);
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("reverse-ui.png")));
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() == before, 5000);
  for (int layer : {2, 3}) {
    const auto layerId = targetId(editor->project(), layer);
    QVERIFY(editor->selectVideoLayerClip(layerId));
    QTRY_VERIFY_WITH_TIMEOUT((button = named(window, QStringLiteral("clipReverseButton"))) &&
                             button->isEnabled(), 5000);
    const auto layerBefore = editor->project();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project() != layerBefore, 5000);
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(QStringLiteral("reverse-ui-v%1.png").arg(layer))));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project() == layerBefore, 5000);
  }
  qInfo().noquote() << "R10 zrzut:" << dir;
  window->close();
}
QTEST_MAIN(ReverseTest)
#include "tst_reverse.moc"
