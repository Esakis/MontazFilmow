#include "ScrollIntoView.h"
#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CaptionRaster.h"
#include "render/CpuFrame.h"
#include <QDir>
#include <QFile>
#include <QImage>
#include <QProcess>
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
#include <tuple>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(TRANSITION_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
std::vector<Clip> videos(const Project &project) {
  std::vector<Clip> result;
  for (const auto &clip : project.clips)
    if (clip.track == TrackKind::Video)
      result.push_back(clip);
  std::sort(result.begin(), result.end(),
            [](const Clip &a, const Clip &b) { return a.startUs < b.startUs; });
  return result;
}
void prepare(EditorController &editor) {
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4")),
                     QUrl::fromLocalFile(fixture("B.mp4")),
                     QUrl::fromLocalFile(fixture("music.wav")),
                     QUrl::fromLocalFile(fixture("voice.mp3"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 4);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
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
void checkColor(const QColor &actual, int red, int green, int blue,
                int tolerance) {
  QVERIFY2(std::abs(actual.red() - red) <= tolerance &&
               std::abs(actual.green() - green) <= tolerance &&
               std::abs(actual.blue() - blue) <= tolerance,
           qPrintable(actual.name()));
}
void checkFrame(const QImage &frame, int kind, int index, int tolerance) {
  QVERIFY(!frame.isNull());
  if (kind == 2) {
    if (index <= 135) {
      checkColor(frame.pixelColor(320, 180), 250, 0, 0, tolerance);
    } else if (index >= 165) {
      checkColor(frame.pixelColor(320, 180), 0, 0, 250, tolerance);
    } else {
      const double progress = double(index - 135) / 30.;
      const int boundary = qRound(640 * (1. - progress));
      const int before = qMax(0, boundary - 50);
      const int after = qMin(639, boundary + 50);
      checkColor(frame.pixelColor(before, 180), 250, 0, 0, tolerance);
      checkColor(frame.pixelColor(after, 180), 0, 0, 250, tolerance);
    }
  } else if (kind == 4) {
    checkColor(frame.pixelColor(320, 180), index < 150 ? 250 : 0, 0,
               index < 150 ? 0 : 250, tolerance);
  } else {
    const double progress = std::clamp(double(index - 135) / 30., 0., 1.);
    checkColor(frame.pixelColor(320, 180), qRound(250 * (1. - progress)), 0,
               qRound(250 * progress), tolerance);
  }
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
QPoint center(QQuickItem *item) {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
      .toPoint();
}
} // namespace

class TransitionTest : public QObject {
  Q_OBJECT
private slots:
  void renderAndExport_data();
  void renderAndExport();
  void audioEnvelope();
  void validationAndEdits();
  void holdFrame();
  void blurEdge();
  void vfrTrimHold();
  void overlayAndCaption();
  void windowWorkflow();
  void full4kBlurWithCaption();
};

void TransitionTest::renderAndExport_data() {
  QTest::addColumn<int>("kind");
  QTest::newRow("crossfade") << 1;
  QTest::newRow("slide-left") << 2;
  QTest::newRow("blur-crossfade") << 3;
  QTest::newRow("audio-only") << 4;
}
void TransitionTest::renderAndExport() {
  QFETCH(int, kind);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  prepare(editor);
  const auto before = editor.project();
  const auto first = videos(before).front();
  const auto id = QString::fromStdString(first.id);
  QVERIFY(editor.setVideoTransition(id, kind, 1000000, true));
  const auto changed = editor.project();
  QCOMPARE(projectEndUs(changed), qint64(10000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == changed);
  for (const int index : {134, 135, 142, 150, 157, 165, 166}) {
    seek(editor, frameStartUs(index, Rate(30, 1)));
    checkFrame(editor.previewImage(), kind, index, 40);
    qInfo() << "R08 podglad rodzaj" << kind << "klatka" << index
            << editor.previewImage().pixelColor(320, 180);
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto path = QDir(dir).filePath("transition.mp4");
  const auto result =
      exporting::RenderJob(changed, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, changed.profile, r);
               });
  if (kind != 4) {
    QVERIFY(!result.plan.video.canCopy());
    QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
    QVERIFY(result.videoEncoderCalls > 0);
  }
  QCOMPARE(result.videoFrames, qint64(300));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(path.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 134 || count == 135 || count == 142 || count == 150 ||
        count == 157 || count == 165 || count == 166 || count == 299) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      checkFrame(image, kind, count, 52);
      qInfo() << "R08 eksport rodzaj" << kind << "klatka" << count
              << image.pixelColor(320, 180);
    }
    ++count;
  }
  QCOMPARE(count, 300);
  qInfo().noquote() << "Eksport przejscia R08:" << dir << "rodzaj" << kind;
}

void TransitionTest::audioEnvelope() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  prepare(editor);
  QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Music),
                                0));
  QVERIFY(editor.addAudioSource(sourceId(editor, 3), int(app::ClipModel::Voice),
                                0));
  const auto base = editor.project();
  const auto id = QString::fromStdString(videos(base)[0].id);
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  audio::AudioMixer noFadeBase(base), noFadeTransition(editor.project());
  const auto unmodified = noFadeBase.read(4 * 48000, 2 * 48000);
  const auto noFade = noFadeTransition.read(4 * 48000, 2 * 48000);
  QVERIFY(bool(unmodified) && bool(noFade));
  QCOMPARE(unmodified.samples.size(), noFade.samples.size());
  for (size_t i = 0; i < unmodified.samples.size(); ++i)
    QVERIFY(std::abs(unmodified.samples[i] - noFade.samples[i]) < 1e-7f);
  QVERIFY(editor.setVideoTransition(id, 4, 1000000, true));
  const auto changed = editor.project();
  auto mute = [](Project &p, std::initializer_list<TrackKind> tracks) {
    for (auto &track : p.tracks)
      if (std::find(tracks.begin(), tracks.end(), track.kind) != tracks.end())
        track.muted = true;
  };
  auto independentBase = base;
  auto independentChanged = changed;
  mute(independentBase, {TrackKind::Original});
  mute(independentChanged, {TrackKind::Original});
  audio::AudioMixer baseIndependent(independentBase),
      changedIndependent(independentChanged);
  const auto independentA = baseIndependent.read(4 * 48000, 2 * 48000);
  const auto independentB = changedIndependent.read(4 * 48000, 2 * 48000);
  QVERIFY(bool(independentA) && bool(independentB));
  QCOMPARE(independentA.samples.size(), independentB.samples.size());
  for (size_t i = 0; i < independentA.samples.size(); ++i)
    QVERIFY(std::abs(independentA.samples[i] - independentB.samples[i]) <
            1e-7f);
  auto onlyOriginal = changed;
  mute(onlyOriginal, {TrackKind::Music, TrackKind::Voice});
  audio::AudioMixer mixer(onlyOriginal);
  const auto pcm = mixer.read(0, 10 * 48000);
  QVERIFY2(bool(pcm), pcm.error.c_str());
  const auto reference440 = amplitude(pcm.samples, 3 * 48000, 4800, 440.);
  const auto reference880 = amplitude(pcm.samples, 7 * 48000, 4800, 880.);
  QVERIFY(reference440 > .02 && reference880 > .02);
  for (const auto &[ms, frequency, expected] :
       {std::tuple<int, double, double>{4550, 440., .8},
        {4750, 440., .4},
        {4900, 440., .1},
        {5000, 880., .1},
        {5200, 880., .5},
        {5400, 880., .9}}) {
    const auto value = amplitude(pcm.samples, ms * 48, 4800, frequency);
    const auto ratio =
        value / (frequency == 440. ? reference440 : reference880);
    QVERIFY2(std::abs(ratio - expected) < .20,
             qPrintable(QString::number(ratio)));
    qInfo() << "R08 audio ms" << ms << "Hz" << frequency << "stosunek" << ratio;
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto path = QDir(dir).filePath("audio-transition.mp4");
  const auto result =
      exporting::RenderJob(onlyOriginal, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, onlyOriginal.profile, r);
               });
  QCOMPARE(projectEndTime(onlyOriginal), projectEndTime(base));
  QCOMPARE(result.videoFrames,
           frameIndexAtOrAfter(projectEndTime(base), Rate(30, 1)));
  audio::AudioReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(path.toStdWString()))));
  QVERIFY(reader.hasAudio());
  const auto decoded = reader.read(0, 10 * 48000);
  QVERIFY2(bool(decoded), decoded.error.c_str());
  for (const auto &[ms, frequency] : {std::pair<int, double>{4550, 440.},
                                      {4750, 440.},
                                      {4900, 440.},
                                      {5000, 880.},
                                      {5200, 880.},
                                      {5400, 880.}}) {
    const auto wanted = amplitude(pcm.samples, ms * 48, 4800, frequency);
    const auto actual = amplitude(decoded.samples, ms * 48, 4800, frequency);
    QVERIFY(std::abs(actual - wanted) < .02);
    qInfo() << "R08 AAC ms" << ms << "wzorzec" << wanted << "odczyt" << actual;
  }
  qInfo().noquote() << "Audio przejscia R08:" << dir;
}

void TransitionTest::holdFrame() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto original = fixture("t17-numbered-30.mp4");
  const auto second = QDir(dir).filePath("numbered-b.mp4");
  QVERIFY(QFile::copy(original, second));
  EditorController editor;
  editor.importUrls(
      {QUrl::fromLocalFile(original), QUrl::fromLocalFile(second)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  editor.showFilm();
  const auto id = QString::fromStdString(videos(editor.project())[0].id);
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  media::VideoReader reference;
  QVERIFY(bool(reference.open(std::filesystem::path(original.toStdWString()))));
  const auto referenceImage = [&](int index) {
    const auto r = reference.seekByIndex(index);
    if (!r.frame)
      return QImage();
    const auto cpu = render::renderCpuFrame(*r.frame, 640, 360);
    return QImage(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                  QImage::Format_ARGB32)
        .copy();
  };
  const auto a142 = referenceImage(142), a149 = referenceImage(149);
  const auto b0 = referenceImage(0), b7 = referenceImage(7);
  QVERIFY(!a142.isNull() && !a149.isNull() && !b0.isNull() && !b7.isNull());
  const auto compareBits = [&](const QImage &observed, int index,
                               int tolerance) {
    const auto &a = index == 142 ? a142 : a149;
    const auto &b = index == 142 ? b0 : b7;
    const double progress = double(index - 135) / 30.;
    for (int bit = 0; bit < 8; ++bit) {
      const int x = 36 + 48 * bit;
      const int expected = qRound(qGray(a.pixel(x, 320)) * (1. - progress) +
                                  qGray(b.pixel(x, 320)) * progress);
      const int actual = qGray(observed.pixel(x, 320));
      QVERIFY2(
          std::abs(actual - expected) <= tolerance,
          qPrintable(QStringLiteral("index=%1 bit=%2 actual=%3 expected=%4")
                         .arg(index)
                         .arg(bit)
                         .arg(actual)
                         .arg(expected)));
    }
  };
  for (int index : {142, 157}) {
    seek(editor, frameStartUs(index, Rate(30, 1)));
    compareBits(editor.previewImage(), index, 30);
  }
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto path = QDir(dir).filePath("held.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(path.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QCOMPARE(result.videoFrames, qint64(300));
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
      compareBits(frame, count, 45);
    }
    ++count;
  }
  QCOMPARE(count, 300);
  qInfo().noquote() << "Przytrzymanie klatek R08:" << dir;
}

void TransitionTest::blurEdge() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto original = fixture("t17-numbered-30.mp4");
  const auto second = QDir(dir).filePath("numbered-b.mp4");
  QVERIFY(QFile::copy(original, second));
  EditorController editor;
  editor.importUrls(
      {QUrl::fromLocalFile(original), QUrl::fromLocalFile(second)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  editor.showFilm();
  const auto id = QString::fromStdString(videos(editor.project())[0].id);
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  seek(editor, 5000000);
  const auto sharp =
      editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(editor.setVideoTransition(id, 3, 1000000, false));
  seek(editor, 5000000);
  const auto blurred =
      editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  QCOMPARE(sharp.size(), blurred.size());
  qint64 changed = 0;
  for (int y = 0; y < sharp.height(); ++y)
    for (int x = 0; x < sharp.width(); ++x)
      changed +=
          std::abs(qGray(sharp.pixel(x, y)) - qGray(blurred.pixel(x, y)));
  QVERIFY(changed > 100000);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("blur.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(output.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  qint64 distanceBlur = 0, distanceSharp = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 150) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      for (int y = 0; y < frame.height(); ++y)
        for (int x = 0; x < frame.width(); ++x) {
          const int value = qGray(frame.pixel(x, y));
          distanceBlur += std::abs(value - qGray(blurred.pixel(x, y)));
          distanceSharp += std::abs(value - qGray(sharp.pixel(x, y)));
        }
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  QVERIFY(distanceBlur < distanceSharp);
  qInfo() << "R08 rozmycie roznica" << changed << "blad do rozmycia"
          << distanceBlur << "blad do ostrego" << distanceSharp;
  qInfo().noquote() << "Rozmycie R08:" << dir;
}

void TransitionTest::validationAndEdits() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  prepare(editor);
  const auto base = editor.project();
  const auto list = videos(base);
  const auto id = QString::fromStdString(list[0].id);
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.setVideoTransition(id, -1, 1000000, true));
  QVERIFY(!editor.setVideoTransition(id, 5, 1000000, true));
  QVERIFY(!editor.setVideoTransition(id, 1, 99999, true));
  QVERIFY(!editor.setVideoTransition(id, 1, 5000001, true));
  QVERIFY(!editor.setVideoTransition(QString::fromStdString(list[1].id), 1,
                                     1000000, true));
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.project() == base);
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, true));
  const auto changed = editor.project();
  QCOMPARE(changed.videoTransitions.size(), size_t(1));
  QCOMPARE(changed.videoTransitions[0].fromId, list[0].id);
  QCOMPARE(changed.videoTransitions[0].toId, list[1].id);
  QCOMPARE(changed.videoTransitions[0].durationUs, qint64(1000000));
  QVERIFY(changed.videoTransitions[0].fadeAudio);
  const auto file = QDir(dir).filePath("transition.montaz");
  document.saveFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == changed,
                           30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  QVERIFY(editor.beginMove(QString::fromStdString(list[1].id)));
  QVERIFY(editor.updateMove(6000000, false, {}));
  QVERIFY(editor.commitMove());
  const auto moved = editor.project();
  QVERIFY(moved.videoTransitions.empty());
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == moved);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  QVERIFY(editor.selectClip(QString::fromStdString(list[1].id)));
  QVERIFY(editor.removeSelectedClip(false));
  QVERIFY(editor.project().videoTransitions.empty());
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  QVERIFY(editor.setVideoTransition(id, 0, 0, false));
  QVERIFY(editor.project().videoTransitions.empty());
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  qInfo().noquote() << "Projekt i historia R08:" << dir;
}

void TransitionTest::vfrTrimHold() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto vfr = fixture("t17-numbered-vfr.mp4");
  EditorController editor;
  editor.importUrls(
      {QUrl::fromLocalFile(vfr), QUrl::fromLocalFile(fixture("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  QVERIFY(editor.openSource(sourceId(editor, 0)));
  QVERIFY(editor.requestSourceFrame(30));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() &&
                               editor.sourceFrameIndex() == 30 &&
                               editor.canMarkSourceFrame(),
                           30000);
  QVERIFY(editor.markSourceIn());
  QVERIFY(editor.requestSourceFrame(89));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() &&
                               editor.sourceFrameIndex() == 89 &&
                               editor.canMarkSourceFrame(),
                           30000);
  QVERIFY(editor.markSourceOut());
  QTRY_VERIFY_WITH_TIMEOUT(
      editor.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
  QVERIFY2(editor.appendSourceRange(), qPrintable(editor.appendError()));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  const auto list = videos(editor.project());
  QCOMPARE(list.size(), size_t(2));
  const auto id = QString::fromStdString(list[0].id);
  QVERIFY(list[0].frameRange.has_value());
  QCOMPARE(list[0].frameRange->out.presentationIndex, std::uint64_t(89));
  QVERIFY(!editor.setVideoTransition(id, 1, 5000000, false));
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  const auto cut = clipEndTime(list[0]);
  const auto index = frameIndexAtOrAfter(cut, Rate(30, 1)) + 1;
  const auto time = frameStartUs(index, Rate(30, 1));
  const double preciseCut =
      double(cut.wholeUs) +
      double(cut.fraction.numerator()) / cut.fraction.denominator();
  const double progress = (double(time) - (preciseCut - 500000.)) / 1000000.;
  QVERIFY(progress > .5 && progress < .6);
  media::VideoReader referenceA, referenceB;
  QVERIFY(bool(referenceA.open(std::filesystem::path(vfr.toStdWString()))));
  QVERIFY(bool(
      referenceB.open(std::filesystem::path(fixture("B.mp4").toStdWString()))));
  const auto held = referenceA.seekByIndex(89);
  const auto outside = referenceA.seekByIndex(90);
  const auto incoming = referenceB.seekByIndex(0);
  QVERIFY(held.frame && outside.frame && incoming.frame);
  const auto heldCpu = render::renderCpuFrame(*held.frame, 640, 360);
  const auto outCpu = render::renderCpuFrame(*outside.frame, 640, 360);
  const auto bCpu = render::renderCpuFrame(*incoming.frame, 640, 360);
  const QImage a(heldCpu.pixels.data(), heldCpu.width, heldCpu.height,
                 heldCpu.stride, QImage::Format_ARGB32);
  const QImage outsideImage(outCpu.pixels.data(), outCpu.width, outCpu.height,
                            outCpu.stride, QImage::Format_ARGB32);
  const QImage b(bCpu.pixels.data(), bCpu.width, bCpu.height, bCpu.stride,
                 QImage::Format_ARGB32);
  QVERIFY(std::abs(qGray(a.pixel(36, 320)) -
                   qGray(outsideImage.pixel(36, 320))) > 150);
  const auto verify = [&](const QImage &observed, int tolerance) {
    for (int bit = 0; bit < 8; ++bit) {
      const int x = 36 + 48 * bit;
      const int expected = qRound(qGray(a.pixel(x, 320)) * (1. - progress) +
                                  qGray(b.pixel(x, 320)) * progress);
      const int actual = qGray(observed.pixel(x, 320));
      QVERIFY2(std::abs(actual - expected) <= tolerance,
               qPrintable(QStringLiteral("VFR bit=%1 actual=%2 expected=%3")
                              .arg(bit)
                              .arg(actual)
                              .arg(expected)));
    }
  };
  editor.showFilm();
  seek(editor, time);
  verify(editor.previewImage(), 32);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("vfr-trim.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(output.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == index) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      verify(image, 48);
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  qInfo() << "R08 VFR I/O 30-89, utrzymana 89, pomiar klatka" << index << "p"
          << progress;
  qInfo().noquote() << "VFR R08:" << dir;
}

void TransitionTest::overlayAndCaption() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  QImage png(640, 360, QImage::Format_ARGB32);
  png.fill(Qt::transparent);
  for (int y = 0; y < 70; ++y)
    for (int x = 0; x < 160; ++x)
      png.setPixelColor(x, y, QColor(0, 240, 0, 255));
  const auto path = QDir(dir).filePath("corner.png");
  QVERIFY(png.save(path, "PNG"));
  EditorController editor;
  prepare(editor);
  editor.importUrls({QUrl::fromLocalFile(path)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 5);
  const auto id = QString::fromStdString(videos(editor.project())[0].id);
  QVERIFY(editor.setVideoTransition(id, 1, 1000000, false));
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 4), 2, 0));
  const auto layerId =
      QString::fromStdString(editor.project().videoLayers[0][0].id);
  QVERIFY(editor.setStillDuration(layerId, 10000000));
  seek(editor, 5000000);
  const auto noCaption =
      editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  checkColor(noCaption.pixelColor(80, 35), 0, 240, 0, 30);
  checkColor(noCaption.pixelColor(320, 180), 125, 0, 125, 40);
  QVERIFY(editor.addCue("R08", "4", "6"));
  seek(editor, 5000000);
  const auto preview =
      editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  const auto mask =
      render::rasterizeCaptions(preview.size(), editor.project().cues);
  QVERIFY(!mask.isNull());
  int captionPixels = 0;
  for (int y = 0; y < mask.height(); ++y)
    for (int x = 0; x < mask.width(); ++x)
      if (mask.pixelColor(x, y).alpha() > 200 &&
          qGray(preview.pixel(x, y)) > qGray(noCaption.pixel(x, y)) + 50)
        ++captionPixels;
  QVERIFY(captionPixels > 20);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("overlay-caption.mp4");
  const auto project = editor.project();
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(output.toStdWString()),
               [&](const auto &file, const auto &r) {
                 return exporting::verifyOutput(file, project.profile, r);
               });
  QVERIFY(!result.plan.video.canCopy());
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0, exportedCaptionPixels = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 150) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                         QImage::Format_ARGB32);
      checkColor(frame.pixelColor(80, 35), 0, 240, 0, 45);
      checkColor(frame.pixelColor(320, 180), 125, 0, 125, 50);
      for (int y = 0; y < mask.height(); ++y)
        for (int x = 0; x < mask.width(); ++x)
          if (mask.pixelColor(x, y).alpha() > 200 &&
              qGray(frame.pixel(x, y)) > qGray(noCaption.pixel(x, y)) + 40)
            ++exportedCaptionPixels;
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  QVERIFY(exportedCaptionPixels > 20);
  qInfo() << "R08 napis piksele podglad" << captionPixels << "eksport"
          << exportedCaptionPixels;
  qInfo().noquote() << "Warstwa i napis R08:" << dir;
}

void TransitionTest::windowWorkflow() {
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
  prepare(*editor);
  const auto list = videos(editor->project());
  QVERIFY(editor->selectClip(QString::fromStdString(list[0].id)));
  seek(*editor, 4500000);
  auto *transitionButton = named(window, QStringLiteral("videoTransitionButton"));
  QVERIFY(transitionButton);
  auto *flickable = testui::scrollViewport(transitionButton);
  QVERIFY(flickable);
  auto openDialog = [&]() {
    auto *button = named(window, QStringLiteral("videoTransitionButton"));
    QVERIFY(button && button->isEnabled());
    QVERIFY(testui::scrollIntoView(window, button));
    QTest::mouseMove(window, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(
        named(window, QStringLiteral("videoTransitionKind")), 5000);
  };
  auto choose = [&](int kind) {
    auto *combo = named(window, QStringLiteral("videoTransitionKind"));
    QVERIFY(combo);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(combo));
    QTest::keyClick(window, Qt::Key_Home);
    for (int i = 0; i < kind; ++i)
      QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(combo->property("currentIndex").toInt(), kind,
                              5000);
  };
  openDialog();
  if (QTest::currentTestFailed())
    return;
  for (const auto &name : {QStringLiteral("videoTransitionKind"),
                           QStringLiteral("videoTransitionDuration"),
                           QStringLiteral("videoTransitionAudio"),
                           QStringLiteral("videoTransitionApply"),
                           QStringLiteral("videoTransitionCancel")}) {
    auto *item = named(window, name);
    QVERIFY2(item, qPrintable(name));
    const QRectF rect(item->mapToScene(QPointF()),
                      QSizeF(item->width(), item->height()));
    QVERIFY2(QRectF(QPointF(), QSizeF(window->size())).contains(rect),
             qPrintable(name));
  }
  choose(2);
  if (QTest::currentTestFailed())
    return;
  auto *duration = named(window, QStringLiteral("videoTransitionDuration"));
  auto *audio = named(window, QStringLiteral("videoTransitionAudio"));
  QVERIFY(duration && audio && audio->isEnabled());
  duration->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(duration->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClick(window, Qt::Key_1);
  QTest::keyClick(window, Qt::Key_Period);
  QTest::keyClick(window, Qt::Key_2);
  if (!audio->property("checked").toBool())
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(audio));
  QVERIFY(audio->property("checked").toBool());
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("dialog.png")));
  auto *apply = named(window, QStringLiteral("videoTransitionApply"));
  QVERIFY(apply);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(apply));
  QTRY_COMPARE_WITH_TIMEOUT(editor->project().videoTransitions.size(),
                            size_t(1), 5000);
  QCOMPARE(editor->project().videoTransitions[0].kind, 2);
  QCOMPARE(editor->project().videoTransitions[0].durationUs, qint64(1200000));
  QVERIFY(editor->project().videoTransitions[0].fadeAudio);
  QQuickItem *tile = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (tile = findItem(window->contentItem(),
                       [&](QQuickItem *item) {
                         return item->isVisible() &&
                                item->objectName() ==
                                    QStringLiteral("timelineClip") &&
                                item->property("clipId").toString() ==
                                    QString::fromStdString(list[0].id);
                       })),
      5000);
  QQuickItem *durationLabel = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (durationLabel = findItem(tile,
                                [](QQuickItem *item) {
                                  return item->isVisible() &&
                                         item->property("text").toString() ==
                                             QStringLiteral("5 s");
                                })),
      5000);
  auto *marker = findItem(tile, [](QQuickItem *item) {
    return item->isVisible() &&
           item->property("color").value<QColor>() == QColor("#8ce0d4") &&
           item->height() <= 6.1 && item->width() <= 18.1;
  });
  QVERIFY(marker);
  const QRectF labelRect(
      durationLabel->mapToScene(QPointF()),
      QSizeF(durationLabel->width(), durationLabel->height()));
  const QRectF markerRect(marker->mapToScene(QPointF()),
                          QSizeF(marker->width(), marker->height()));
  QVERIFY(!labelRect.intersects(markerRect));
  seek(*editor, 5000000);
  checkFrame(editor->previewImage(), 2, 150, 40);
  QTest::qWait(150);
  QVERIFY(window->grabWindow().save(QDir(dir).filePath("transition.png")));
  openDialog();
  if (QTest::currentTestFailed())
    return;
  choose(4);
  if (QTest::currentTestFailed())
    return;
  audio = named(window, QStringLiteral("videoTransitionAudio"));
  QVERIFY(audio && !audio->isEnabled());
  apply = named(window, QStringLiteral("videoTransitionApply"));
  QVERIFY(apply);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(apply));
  QTRY_COMPARE_WITH_TIMEOUT(editor->project().videoTransitions[0].kind, 4,
                            5000);
  openDialog();
  if (QTest::currentTestFailed())
    return;
  choose(0);
  if (QTest::currentTestFailed())
    return;
  apply = named(window, QStringLiteral("videoTransitionApply"));
  QVERIFY(apply);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(apply));
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().videoTransitions.empty(), 5000);
  auto *reverseButton = named(window, QStringLiteral("clipReverseButton"));
  QVERIFY(reverseButton);
  reverseButton->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(reverseButton->hasActiveFocus(), 5000);
  for (int step = 0; step < 12 && !transitionButton->hasActiveFocus(); ++step)
    QTest::keyClick(window, Qt::Key_Tab);
  QVERIFY(transitionButton->hasActiveFocus());
  const QRectF keyboardRect(transitionButton->mapToScene(QPointF()),
                            QSizeF(transitionButton->width(), transitionButton->height()));
  const QRectF keyboardViewport(flickable->mapToScene(QPointF()),
                                QSizeF(flickable->width(), flickable->height()));
  QVERIFY(keyboardViewport.contains(keyboardRect));
  QTest::keyClick(window, Qt::Key_Space);
  QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("videoTransitionKind")), 5000);
  auto *cancel = named(window, QStringLiteral("videoTransitionCancel"));
  QVERIFY(cancel);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(cancel));
  qInfo() << "R10 keyboard scroll and transition button" << keyboardRect;
  qInfo().noquote() << "Zrzuty okna R08:" << dir;
  window->close();
}

void TransitionTest::full4kBlurWithCaption() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  QStringList files;
  for (const auto &color : {QStringLiteral("red"), QStringLiteral("blue")}) {
    const auto path = QDir(dir).filePath(color + QStringLiteral(".mp4"));
    QProcess encoder;
    encoder.start(
        QString::fromUtf8(FFMPEG_PATH),
        {"-v",
         "error",
         "-nostdin",
         "-n",
         "-f",
         "lavfi",
         "-i",
         QStringLiteral("color=c=%1:size=3840x2160:rate=30:duration=1")
             .arg(color),
         "-an",
         "-c:v",
         "libx264",
         "-preset",
         "ultrafast",
         "-pix_fmt",
         "yuv420p",
         "-g",
         "30",
         "-bf",
         "0",
         "-t",
         "1",
         path});
    QVERIFY(encoder.waitForStarted(30000));
    QVERIFY(encoder.waitForFinished(180000));
    QVERIFY2(encoder.exitStatus() == QProcess::NormalExit &&
                 encoder.exitCode() == 0,
             encoder.readAllStandardError().constData());
    files << path;
  }
  EditorController editor;
  editor.importUrls(
      {QUrl::fromLocalFile(files[0]), QUrl::fromLocalFile(files[1])});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  QVERIFY(editor.setProjectProfile(3840, 2160, 30, 1, false));
  editor.setPreviewQuality(EditorController::Full);
  QVERIFY(editor.addCue("4K R08", "0.5", "1.5"));
  const auto id = QString::fromStdString(videos(editor.project())[0].id);
  QVERIFY(editor.setVideoTransition(id, 3, 500000, false));
  editor.showFilm();
  QVERIFY(editor.requestPreview(1000000));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading(), 60000);
  QVERIFY2(editor.previewError().isEmpty(), qPrintable(editor.previewError()));
  QCOMPARE(editor.frameGeneration(), editor.requestGeneration());
  QCOMPARE(editor.frameRevision(), editor.documentRevision());
  QCOMPARE(editor.presentedPreviewQuality(), EditorController::Full);
  const auto image = editor.previewImage();
  QCOMPARE(image.size(), QSize(3840, 2160));
  const auto middle = image.pixelColor(1920, 1080);
  checkColor(middle, 125, 0, 125, 45);
  const auto mask =
      render::rasterizeCaptions(image.size(), editor.project().cues);
  QVERIFY(!mask.isNull());
  int captionPixels = 0;
  for (int y = image.height() / 2; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      if (mask.pixelColor(x, y).alpha() > 200 && qGray(image.pixel(x, y)) > 180)
        ++captionPixels;
  QVERIFY(captionPixels > 100);
  qInfo() << "R08 4K piksele napisu" << captionPixels;
  QVERIFY(image.save(QDir(dir).filePath("preview-4k.png")));
  qInfo() << "R08 pelna 4K, rozmycie, napis; pixel" << middle;
  qInfo().noquote() << "4K R08:" << dir;
}
QTEST_MAIN(TransitionTest)
#include "tst_transition.moc"
