#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "core/Evaluate.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "preview/Thumbnails.h"
#include "preview/TimelineMedia.h"
#include "render/CpuFrame.h"
#include "storage/ProjectJson.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <filesystem>
#include <functional>
extern "C" {
#include <libswscale/swscale.h>
}

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(STILL_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString makePng(const QString &dir) {
  QImage image(641, 361, QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      image.setPixelColor(x, y,
                          x < 214   ? QColor(240, 0, 0, 255)
                          : x < 427 ? QColor(0, 240, 0, 128)
                                    : QColor(0, 0, 240, 0));
  const auto file = QDir(dir).filePath("alpha.png");
  return image.save(file, "PNG") ? file : QString();
}
QString makeJpeg(const QString &dir, const QString &extension) {
  QImage image(120, 80, QImage::Format_RGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      image.setPixelColor(x, y, y < 40 ? QColor(240, 0, 0) : QColor(0, 0, 240));
  QByteArray encoded;
  QBuffer buffer(&encoded);
  if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPG", 95))
    return {};
  const QByteArray exif =
      QByteArray::fromHex("ffe1002245786966000049492a00080000000100120103000100"
                          "00000600000000000000");
  encoded.insert(2, exif);
  const auto file = QDir(dir).filePath("rotated." + extension);
  QFile output(file);
  if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
      output.write(encoded) != encoded.size())
    return {};
  return file;
}
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
void import(EditorController &editor, const QList<QUrl> &urls) {
  editor.importUrls(urls);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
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
void seek(EditorController &editor, qint64 timeUs) {
  QVERIFY(editor.requestPreview(timeUs));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor.previewLoading() &&
          editor.frameRevision() == editor.documentRevision() &&
          editor.frameGeneration() == editor.requestGeneration(),
      30000);
  QVERIFY(!editor.previewImage().isNull());
}
void checkAlphaOnBlack(const QImage &image, int tolerance) {
  QVERIFY(!image.isNull());
  const auto sample = [&](double x) {
    return image.pixelColor(qRound(image.width() * x), image.height() / 2);
  };
  const auto red = sample(.16), green = sample(.50), black = sample(.84);
  QVERIFY2(red.red() > 200 && red.green() < tolerance && red.blue() < tolerance,
           qPrintable(red.name()));
  QVERIFY2(std::abs(green.green() - 120) < tolerance &&
               green.red() < tolerance && green.blue() < tolerance,
           qPrintable(green.name()));
  QVERIFY2(black.red() < tolerance && black.green() < tolerance &&
               black.blue() < tolerance,
           qPrintable(black.name()));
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
} // namespace

class StillImageTest : public QObject {
  Q_OBJECT
private slots:
  void readerContract();
  void pngLifecycle();
  void jpegOrientation_data();
  void jpegOrientation();
  void corrupt();
  void mixedExport();
  void photoOnlyExport();
  void legacyProject();
  void windowWorkflow();
};

void StillImageTest::readerContract() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = makePng(dir);
  QVERIFY(!png.isEmpty());
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(png.toStdWString()))));
  const auto first = reader.next();
  QCOMPARE(first.status, media::VideoReadStatus::Frame);
  QVERIFY(first.frame && first.frame->image);
  QCOMPARE(reader.next().status, media::VideoReadStatus::EndOfStream);
  const auto atZero = reader.seekByIndex(0);
  QCOMPARE(atZero.status, media::VideoReadStatus::Frame);
  QVERIFY(atZero.frame && atZero.frame->image);
  QCOMPARE(reader.seekByIndex(1).status, media::VideoReadStatus::EndOfStream);
  const auto boundary = reader.boundaryAfter(0);
  QCOMPARE(boundary.status, media::VideoReadStatus::Error);
  QVERIFY(!boundary.error.empty());
  const auto afterMissing = reader.boundaryAfter(1);
  QCOMPARE(afterMissing.status, media::VideoReadStatus::Error);
  QVERIFY(!afterMissing.error.empty());
}

void StillImageTest::pngLifecycle() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = makePng(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  import(editor, {QUrl::fromLocalFile(png)});
  QCOMPARE(editor.sourceModel()->rowCount(), 1);
  const auto id = sourceId(editor, 0);
  QVERIFY(editor.appendSource(id));
  const auto initial = editor.project();
  QCOMPARE(videos(initial).size(), size_t(1));
  QCOMPARE(initial.clips.size(), size_t(1));
  QCOMPARE(clipEndUs(videos(initial)[0]), qint64(5000000));
  QVERIFY(initial.profile.width > 0 && initial.profile.width % 2 == 0);
  QVERIFY(initial.profile.height > 0 && initial.profile.height % 2 == 0);
  QVERIFY(initial.profile.fpsNum > 0 && initial.profile.fpsDen > 0);
  QVERIFY(initial.profile.fpsNum <= 120 * initial.profile.fpsDen);
  QCOMPARE(QDir::fromNativeSeparators(
               QString::fromStdWString(initial.sources[0].path.native())),
           QDir::fromNativeSeparators(png));
  const auto clip = QString::fromStdString(videos(initial)[0].id);
  QVERIFY(editor.selectClip(clip));
  QVERIFY(!editor.setStillDuration(clip, 0));
  QVERIFY(!editor.setStillDuration(clip, -1));
  QVERIFY(editor.project() == initial);
  QVERIFY(editor.setStillDuration(clip, 8000000));
  const auto extended = editor.project();
  QCOMPARE(clipEndUs(videos(extended)[0]), qint64(8000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == initial);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == extended);
  QVERIFY(editor.setStillDuration(clip, 2000000));
  QCOMPARE(clipEndUs(videos(editor.project())[0]), qint64(2000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == extended);
  editor.showFilm();
  for (qint64 t : {qint64(0), qint64(3233333), qint64(7966666)}) {
    seek(editor, t);
    checkAlphaOnBlack(editor.previewImage(), 20);
  }
  ProjectEvaluator eval(extended);
  const auto planned = eval.evaluate(7000000);
  QVERIFY(planned && planned->video);
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(png.toStdWString()))));
  const auto frame = media::readPlannedVideoFrame(reader, planned->video->clip);
  QVERIFY(frame.frame && frame.frame->image);
  const auto *av = frame.frame->image.get();
  auto *scale = sws_getContext(av->width, av->height, AVPixelFormat(av->format),
                               av->width, av->height, AV_PIX_FMT_RGBA,
                               SWS_POINT, nullptr, nullptr, nullptr);
  QVERIFY(scale);
  std::vector<unsigned char> rgba(size_t(av->width) * av->height * 4);
  uint8_t *dst[] = {rgba.data(), nullptr, nullptr, nullptr};
  int strides[] = {av->width * 4, 0, 0, 0};
  QCOMPARE(
      sws_scale(scale, av->data, av->linesize, 0, av->height, dst, strides),
      av->height);
  sws_freeContext(scale);
  const auto alpha = [&](int x) {
    return rgba[(size_t(av->height / 2) * av->width + x) * 4 + 3];
  };
  QCOMPARE(alpha(av->width / 6), 255);
  QVERIFY(std::abs(int(alpha(av->width / 2)) - 128) <= 1);
  QCOMPARE(alpha(av->width * 5 / 6), 0);
  const auto thumbnail = preview::readThumbnail(planned->video->clip);
  QVERIFY2(thumbnail.error.isEmpty(), qPrintable(thumbnail.error));
  QVERIFY(!thumbnail.image.isNull());
  const auto thumbRed = thumbnail.image.pixelColor(
      thumbnail.image.width() / 6, thumbnail.image.height() / 2);
  QVERIFY(thumbRed.red() > 160 && thumbRed.green() < 90);
  seek(editor, 3000000);
  QVERIFY(editor.splitSelectedClip());
  const auto split = editor.project();
  QCOMPARE(videos(split).size(), size_t(2));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == extended);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == split);
  qInfo().noquote() << "Syntetyczny PNG i wyniki R05:" << dir;
}

void StillImageTest::jpegOrientation_data() {
  QTest::addColumn<QString>("extension");
  QTest::newRow("jpg") << QStringLiteral("jpg");
  QTest::newRow("jpeg") << QStringLiteral("jpeg");
}
void StillImageTest::jpegOrientation() {
  QFETCH(QString, extension);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto file = makeJpeg(dir, extension);
  QVERIFY(!file.isEmpty());
  EditorController editor;
  import(editor, {QUrl::fromLocalFile(file)});
  QCOMPARE(editor.sourceModel()->rowCount(), 1);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  editor.showFilm();
  seek(editor, 1000000);
  const auto image = editor.previewImage();
  const auto left = image.pixelColor(280, 180);
  const auto right = image.pixelColor(360, 180);
  QVERIFY2(left.blue() > 180 && left.red() < 70, qPrintable(left.name()));
  QVERIFY2(right.red() > 180 && right.blue() < 70, qPrintable(right.name()));
}

void StillImageTest::corrupt() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto file = QDir(dir).filePath("corrupt.png");
  QFile broken(file);
  QVERIFY(broken.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(broken.write("not a png"), qint64(9));
  broken.close();
  EditorController editor;
  const auto before = editor.project();
  import(editor, {QUrl::fromLocalFile(file)});
  QCOMPARE(editor.sourceModel()->rowCount(), 1);
  const auto index = editor.sourceModel()->index(0, 0);
  QCOMPARE(
      editor.sourceModel()->data(index, app::SourceModel::StatusRole).toInt(),
      int(app::SourceModel::Failed));
  QVERIFY(!editor.sourceModel()
               ->data(index, app::SourceModel::ErrorRole)
               .toString()
               .isEmpty());
  QVERIFY(editor.project() == before);
}

void StillImageTest::mixedExport() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = makePng(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  import(editor,
         {QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(png),
          QUrl::fromLocalFile(fixture("B.mp4"))});
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  for (int i = 0; i < 2; ++i)
    QVERIFY2(editor.appendSource(sourceId(editor, i)),
             qPrintable(editor.appendError()));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto beforeChange = editor.project();
  const auto sequence = videos(beforeChange);
  QCOMPARE(sequence.size(), size_t(2));
  QVERIFY(
      editor.setStillDuration(QString::fromStdString(sequence[1].id), 8000000));
  const auto extended = editor.project();
  QCOMPARE(videos(extended)[1].startUs, qint64(5000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == beforeChange);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == extended);
  QVERIFY2(editor.appendSource(sourceId(editor, 2)),
           qPrintable(editor.appendError()));
  const auto changed = editor.project();
  const auto bClip = videos(changed)[2];
  QCOMPARE(bClip.startUs, qint64(13000000));
  QVERIFY(bClip.linkId.has_value());
  auto pairFor = [&](const Project &project) {
    return std::find_if(project.clips.begin(), project.clips.end(),
                        [&](const Clip &clip) {
                          return clip.track == TrackKind::Original &&
                                 clip.linkId == bClip.linkId;
                        });
  };
  const auto originalAudio = pairFor(changed);
  QVERIFY(originalAudio != changed.clips.end());
  const auto revision = editor.documentRevision();
  QVERIFY(editor.setStillDuration(QString::fromStdString(sequence[1].id),
                                  10000000));
  QCOMPARE(editor.documentRevision(), revision + 1);
  const auto longer = editor.project();
  QCOMPARE(videos(longer)[2].id, bClip.id);
  QCOMPARE(videos(longer)[2].startUs, qint64(15000000));
  const auto shiftedAudio = pairFor(longer);
  QVERIFY(shiftedAudio != longer.clips.end());
  QCOMPARE(shiftedAudio->id, originalAudio->id);
  QCOMPARE(shiftedAudio->startUs, qint64(15000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == changed);
  const auto projectFile = QDir(dir).filePath("synthetic.montaz");
  document.saveFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  QVERIFY(QFile::exists(projectFile));
  document.newDocument();
  QVERIFY(editor.project() != changed);
  document.openFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == changed,
                           30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  QCOMPARE(QDir::fromNativeSeparators(QString::fromStdWString(
               editor.project().sources[1].path.native())),
           QDir::fromNativeSeparators(png));
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::FullCpu;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto filename = QDir(dir).filePath("mixed.mp4");
  const auto result =
      exporting::RenderJob(editor.project(), settings)
          .run(std::filesystem::path(filename.toStdWString()),
               [&](const auto &path, const auto &render) {
                 return exporting::verifyOutput(path, changed.profile, render);
               });
  QCOMPARE(result.videoFrames, qint64(540));
  QVERIFY(result.videoEncoderCalls > 0);
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(filename.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 0 || count == 149 || count == 150 || count == 240 ||
        count == 389 || count == 390 || count == 539) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                   QImage::Format_ARGB32);
      if (count >= 150 && count <= 389) {
        checkAlphaOnBlack(image, 32);
      } else {
        const auto color = image.pixelColor(320, 180);
        if (count < 150)
          QVERIFY(color.red() > 160 && color.blue() < 90);
        else
          QVERIFY(color.blue() > 160 && color.red() < 90);
      }
      qInfo() << "Eksport R05 klatka" << count << image.pixelColor(320, 180);
    }
    ++count;
  }
  QCOMPARE(count, 540);
  qInfo().noquote() << "Eksport i projekt R05:" << dir;
}

void StillImageTest::legacyProject() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  import(editor, {QUrl::fromLocalFile(fixture("A.mp4"))});
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  const auto original = editor.project();
  const auto path = QDir(dir).filePath("legacy.montaz");
  QString error;
  const auto bytes = storage::ProjectJson::encode(original, path, &error);
  QVERIFY2(error.isEmpty(), qPrintable(error));
  QVERIFY(!bytes.contains("\"isStill\""));
  const auto decoded = storage::ProjectJson::decode(bytes, path);
  QVERIFY2(decoded.project.has_value(), qPrintable(decoded.error));
  QVERIFY(*decoded.project == original);
}

void StillImageTest::photoOnlyExport() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = makePng(dir);
  QVERIFY(!png.isEmpty());
  EditorController editor;
  import(editor, {QUrl::fromLocalFile(png)});
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  QVERIFY(editor.setStillDuration(
      QString::fromStdString(videos(editor.project())[0].id), 1000000));
  const auto project = editor.project();
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::FullCpu;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto file = QDir(dir).filePath("photo-only.mp4");
  bool verifierCalled = false;
  const auto result =
      exporting::RenderJob(project, settings)
          .run(std::filesystem::path(file.toStdWString()),
               [&](const auto &path, const auto &render) {
                 verifierCalled = true;
                 return exporting::verifyOutput(path, project.profile, render);
               });
  QVERIFY(verifierCalled);
  QCOMPARE(result.plan.audio.mode, exporting::ExportMode::Omit);
  QCOMPARE(result.audioSamples, qint64(0));
  QCOMPARE(result.videoFrames, qint64(30));
  const auto probe = media::probe(std::filesystem::path(file.toStdWString()));
  QVERIFY2(bool(probe), probe.error.c_str());
  QVERIFY(std::none_of(
      probe.source.streams.begin(), probe.source.streams.end(),
      [](const Stream &s) { return s.kind == StreamKind::Audio; }));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(file.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto frame = reader.next();
    if (frame.status == media::VideoReadStatus::EndOfStream)
      break;
    QVERIFY2(frame.frame.has_value(), frame.error.c_str());
    const auto cpu = render::renderCpuFrame(*frame.frame, 640, 360);
    const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride,
                       QImage::Format_ARGB32);
    checkAlphaOnBlack(image, 32);
    ++count;
  }
  QCOMPARE(count, 30);
  qInfo().noquote() << "Eksport bez audio R05:" << dir;
}

void StillImageTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = makePng(dir);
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
  import(*editor, {QUrl::fromLocalFile(png)});
  QCOMPARE(editor->sourceModel()->rowCount(), 1);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  QVERIFY(editor->setProjectProfile(640, 360, 30, 1, false));
  const auto clip = videos(editor->project())[0];
  QVERIFY(editor->selectClip(QString::fromStdString(clip.id)));
  editor->showFilm();
  seek(*editor, 1000000);
  QQuickItem *field = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (field = findItem(window->contentItem(),
                        [](QQuickItem *item) {
                          return item->objectName() ==
                                     QStringLiteral("stillDurationField") &&
                                 item->isVisible();
                        })),
      5000);
  field->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClick(window, Qt::Key_8);
  QTest::keyClick(window, Qt::Key_Period);
  QTest::keyClick(window, Qt::Key_5);
  QTest::keyClick(window, Qt::Key_Return);
  QTRY_COMPARE_WITH_TIMEOUT(clipEndUs(videos(editor->project())[0]),
                            qint64(8500000), 5000);
  seek(*editor, 8000000);
  checkAlphaOnBlack(editor->previewImage(), 20);
  auto *media = editor->timelineMedia();
  QVERIFY(media);
  QTRY_VERIFY_WITH_TIMEOUT(media->requestCount() > 0 &&
                               media->cacheBytes() > 0 &&
                               media->pendingRequestCount() == 0,
                           30000);
  auto *tile = findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == QStringLiteral("timelineClip") &&
           item->isVisible() &&
           item->property("clipId").toString() ==
               QString::fromStdString(clip.id);
  });
  QVERIFY(tile);
  QTest::qWait(150);
  const auto screen = window->grabWindow();
  QVERIFY(!screen.isNull());
  QVERIFY(screen.save(QDir(dir).filePath("window.png")));
  const qreal factorX = qreal(screen.width()) / window->width();
  const qreal factorY = qreal(screen.height()) / window->height();
  const auto topLeft = tile->mapToScene(QPointF());
  const QRect area(qRound(topLeft.x() * factorX), qRound(topLeft.y() * factorY),
                   qRound(tile->width() * factorX),
                   qRound(tile->height() * factorY));
  int red = 0;
  for (int y = qMax(0, area.top());
       y <= qMin(screen.height() - 1, area.bottom()); ++y)
    for (int x = qMax(0, area.left());
         x <= qMin(screen.width() - 1, area.right()); ++x) {
      const auto color = screen.pixelColor(x, y);
      if (color.red() > 160 && color.green() < 90 && color.blue() < 90)
        ++red;
    }
  QVERIFY(red > 20);
  qInfo().noquote() << "Zrzut i miniatury R05:" << dir << "czerwone piksele"
                    << red;
  window->close();
}
QTEST_MAIN(StillImageTest)
#include "tst_still_image.moc"
