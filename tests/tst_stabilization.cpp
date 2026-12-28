#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/ClipModel.h"
#include "preview/PreviewItem.h"
#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include <QProcess>
#include "app/EditorController.h"
#include "core/Project.h"
#include "core/Stabilization.h"
#include "storage/ProjectJson.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QPainter>
#include <QRandomGenerator>
#include <numeric>
#include <array>
#include <map>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
      QDir(QString::fromUtf8(STABILIZE_OUTPUT_PATH))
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




static QString makeJitterFixture(const QString &dir, bool irregular) {
  const auto pattern = QDir(dir).filePath("frame-%04d.png");
  QImage canvas(960, 600, QImage::Format_RGB32);
  QImage second(960, 600, QImage::Format_RGB32);
  for (int pass = 0; pass < 2; ++pass) {
    QImage &image = pass ? second : canvas;
    QPainter painter(&image);
    painter.fillRect(image.rect(), QColor(120, 120, 120));
    QRandomGenerator random(pass ? 0x1431f0u : 0x13ca72u);
    for (int y = 0; y < image.height(); y += 12)
      for (int x = 0; x < image.width(); x += 12) {
        const int gray = 55 + int(random.bounded(170u));
        painter.fillRect(x, y, 12, 12, QColor(gray, gray, gray));
        painter.setPen(QColor(35, 35, 35));
        painter.drawRect(x, y, 11, 11);
      }
    painter.fillRect(pass ? QRect(450, 260, 20, 20) : QRect(400, 260, 20, 20), QColor(255, 0, 255));
    painter.end();
  }
  QRandomGenerator jitter(0x14b72a91u);
  for (int n = 0; n < 120; ++n) {
    const bool afterCut = n >= 90;
    const int pan = n < 30 ? 0 : (std::min(n, 89) - 30) / 3;
    const int jitterX = n < 30 ? 0 : irregular ? int(jitter.bounded(11u)) - 5 : (n % 2 ? 5 : -5);
    const int jitterY = n < 30 ? 0 : irregular ? int(jitter.bounded(7u)) - 3 : (n % 2 ? -3 : 3);
    const auto &image = afterCut ? second : canvas;
    const auto frame = image.copy(80 + pan + jitterX, 100 + jitterY, 640, 360);
    if (!frame.save(QDir(dir).filePath(QStringLiteral("frame-%1.png").arg(n, 4, 10, QLatin1Char('0'))), "PNG"))
      return {};
  }
  const auto output = QDir(dir).filePath("jitter.mp4");
  QProcess ffmpeg;
  ffmpeg.start(QString::fromUtf8(FFMPEG_PATH),
      {"-v", "error", "-nostdin", "-framerate", "30", "-start_number", "0", "-i", pattern,
       "-f", "lavfi", "-i", "aevalsrc=0.1*sin(2*PI*440*t)|0.1*sin(2*PI*733*t):s=48000:d=4",
       "-map", "0:v:0", "-map", "1:a:0", "-t", "4", "-c:v", "libx264", "-preset", "ultrafast",
       "-crf", "8", "-pix_fmt", "yuv420p", "-c:a", "aac", output});
  if (!ffmpeg.waitForFinished(120000) || ffmpeg.exitCode() != 0) {
    qWarning().noquote() << ffmpeg.readAllStandardError();
    return {};
  }
  return output;
}
static QPointF marker(const QImage &image) {
  double sumX = 0., sumY = 0.;
  int count = 0;
  for (int y = 10; y < image.height() - 10; ++y)
    for (int x = 10; x < image.width() - 10; ++x) {
      const auto color = image.pixelColor(x, y);
      if (color.red() > 165 && color.blue() > 165 && color.green() < 90) {
        sumX += x; sumY += y; ++count;
      }
    }
  return count >= 30 ? QPointF(sumX / count, sumY / count) : QPointF(-1, -1);
}
static double jitterMetric(const std::vector<QPointF> &points) {
  double total = 0.;
  for (size_t i = 2; i < points.size(); ++i) {
    const auto delta = points[i] - 2 * points[i - 1] + points[i - 2];
    total += std::hypot(delta.x(), delta.y());
  }
  return points.size() > 2 ? total / (points.size() - 2) : 0.;
}
static double panDistance(const std::vector<QPointF> &points) {
  const double center = (points.size() - 1) / 2.;
  double numerator = 0., denominator = 0.;
  for (size_t i = 0; i < points.size(); ++i) {
    const double x = double(i) - center;
    numerator += x * points[i].x();
    denominator += x * x;
  }
  return denominator > 0. ? numerator / denominator * (points.size() - 1) : 0.;
}
static void edgeCheck(const QImage &image, const QString &label, const QString &dir,
                      const QImage *original = nullptr, const QImage *preEncode = nullptr,
                      bool encoded = false) {
  QVERIFY(!image.isNull());
  struct Edge { bool vertical; int fixed; const char *name; };
  const std::array<Edge, 4> edges = {{{false, 2, "top"}, {false, image.height() - 3, "bottom"},
                                      {true, 2, "left"}, {true, image.width() - 3, "right"}}};
  for (const auto &edge : edges) {
    const int length = edge.vertical ? image.height() : image.width();
    int dark = 0, longest = 0, run = 0, first = -1;
    for (int i = 2; i < length - 2; ++i) {
      const int x = edge.vertical ? edge.fixed : i;
      const int y = edge.vertical ? i : edge.fixed;
      if (qGray(image.pixel(x, y)) <= 15) {
        if (first < 0) first = i;
        ++dark;
        longest = std::max(longest, ++run);
      } else {
        run = 0;
      }
    }
    const int allowed = encoded ? std::max(4, length / 100) : 0;
    const bool valid = encoded ? longest <= 1 && dark <= allowed : dark == 0;
    qInfo() << "R14 edge" << label << edge.name << "dark pixels" << dark
            << "longest run" << longest << "encoded tolerance" << encoded;
    if (!valid) {
      const int x = edge.vertical ? edge.fixed : first;
      const int y = edge.vertical ? first : edge.fixed;
      QStringList neighborhood, rawNeighborhood, previewNeighborhood;
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
          neighborhood << QString::number(qGray(image.pixel(x + dx, y + dy)));
          if (original && original->size() == image.size())
            rawNeighborhood << QString::number(qGray(original->pixel(x + dx, y + dy)));
          if (preEncode && preEncode->size() == image.size())
            previewNeighborhood << QString::number(qGray(preEncode->pixel(x + dx, y + dy)));
        }
      qInfo() << "R14 uncovered-edge diagnostic" << label << "x" << x << "y" << y
              << "RGB" << image.pixelColor(x, y) << "gray" << qGray(image.pixel(x, y))
              << "3x3" << neighborhood << "raw 3x3" << rawNeighborhood
              << "stabilized preview 3x3" << previewNeighborhood;
      image.save(QDir(dir).filePath(QStringLiteral("edge-%1.png").arg(label)));
      if (original) original->save(QDir(dir).filePath(QStringLiteral("edge-%1-raw.png").arg(label)));
      if (preEncode) preEncode->save(QDir(dir).filePath(QStringLiteral("edge-%1-preview.png").arg(label)));
    }
    QVERIFY2(valid, qPrintable(label + QLatin1Char(' ') + QString::fromLatin1(edge.name)));
  }
}
class StabilizationTest : public QObject {
  Q_OBJECT
  QString dir_;
  QString source_;
  QString irregular_;
private slots:
  void initTestCase();
  void stabilizationAndExport();
  void irregularMotion();
  void frameLimit();
  void storageDedup();
  void gpuFallback();
  void cancellation();
  void editsAndLayers();
  void windowWorkflow();
};
void StabilizationTest::initTestCase() {
  QStandardPaths::setTestModeEnabled(true);
  dir_ = directory();
  QVERIFY(!dir_.isEmpty());
  const auto regularDir = QDir(dir_).filePath("regular");
  QVERIFY(QDir().mkpath(regularDir));
  source_ = makeJitterFixture(regularDir, false);
  QVERIFY2(!source_.isEmpty(), "synthetic jitter fixture generation failed");
  qInfo().noquote() << "R14 synthetic fixture:" << source_;
}

void StabilizationTest::stabilizationAndExport() {
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(source_)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 1);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  editor.showFilm();
  const auto before = editor.project();
  std::map<int, QImage> rawEdges;
  for (int frame : {0, 35, 60, 84, 89, 90, 119}) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    rawEdges.emplace(frame, editor.previewImage().copy());
  }
  std::vector<QPointF> raw;
  for (int frame = 35; frame <= 84; ++frame) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    const auto position = marker(editor.previewImage());
    QVERIFY2(position.x() >= 0, qPrintable(QStringLiteral("baseline frame %1").arg(frame)));
    raw.push_back(position);
    if (frame == 35 || frame == 60 || frame == 84)
      edgeCheck(editor.previewImage(), QStringLiteral("raw-preview-%1").arg(frame), dir_);
  }
  audio::AudioMixer originalAudio(before);
  const auto pcmBefore = originalAudio.read(0, 4 * 48000);
  QVERIFY2(bool(pcmBefore), pcmBefore.error.c_str());
  const auto revision = editor.documentRevision();
  std::vector<int> progress;
  connect(&editor, &EditorController::stabilizationChanged, &editor, [&] {
    progress.push_back(editor.stabilizationProgress());
  });
  QVERIFY(editor.stabilizeClip(id, 1.));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
  QVERIFY(!progress.empty());
  QCOMPARE(editor.stabilizationProgress(), 100);
  QVERIFY(std::is_sorted(progress.begin(), progress.end()));
  qInfo() << "R14 analysis progress notifications" << progress.size() << "final" << progress.back();
  const auto stabilized = editor.project();
  QVERIFY(stabilized != before);
  QCOMPARE(editor.documentRevision(), revision + 1);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == stabilized);
  std::vector<QPointF> filtered;
  for (int frame = 35; frame <= 84; ++frame) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    const auto image = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
    const auto position = marker(image);
    QVERIFY2(position.x() >= 0, qPrintable(QStringLiteral("stabilized preview frame %1").arg(frame)));
    filtered.push_back(position);
    if (frame == 35 || frame == 60 || frame == 84)
      edgeCheck(image, QStringLiteral("stabilized-preview-%1").arg(frame), dir_, &rawEdges.at(frame));
  }
  const double rawJitter = jitterMetric(raw), filteredJitter = jitterMetric(filtered);
  const double rawPan = panDistance(raw);
  const double filteredPan = panDistance(filtered);
  qInfo() << "R14 preview jitter mean second difference pixels" << rawJitter << "->" << filteredJitter
          << "pan pixels" << rawPan << "->" << filteredPan;
  QVERIFY(rawJitter > 5.);
  QVERIFY2(filteredJitter < rawJitter * .8,
           qPrintable(QStringLiteral("jitter raw=%1 stabilized=%2").arg(rawJitter).arg(filteredJitter)));
  QVERIFY2(rawPan * filteredPan > 0. && std::abs(filteredPan) > std::abs(rawPan) * .3 &&
               std::abs(filteredPan) < std::abs(rawPan) * 2.5,
           qPrintable(QStringLiteral("pan raw=%1 stabilized=%2").arg(rawPan).arg(filteredPan)));
  seek(editor, frameStartUs(10, Rate(30, 1)));
  const auto static10 = marker(editor.previewImage());
  seek(editor, frameStartUs(20, Rate(30, 1)));
  const auto static20 = marker(editor.previewImage());
  QVERIFY(static10.x() >= 0 && static20.x() >= 0);
  QVERIFY(std::hypot(static10.x() - static20.x(), static10.y() - static20.y()) < 4.);
  seek(editor, frameStartUs(89, Rate(30, 1)));
  const auto beforeCut = marker(editor.previewImage());
  seek(editor, frameStartUs(90, Rate(30, 1)));
  const auto afterCut = marker(editor.previewImage());
  QVERIFY(beforeCut.x() >= 0 && afterCut.x() >= 0);
  QVERIFY(std::abs(afterCut.x() - beforeCut.x()) > 15.);
  edgeCheck(editor.previewImage(), QStringLiteral("stabilized-preview-90"), dir_, &rawEdges.at(90));
  std::map<int, QImage> preEncodedEdges;
  for (int frame : {0, 89, 90, 119}) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    preEncodedEdges.emplace(frame, editor.previewImage().copy());
    edgeCheck(preEncodedEdges.at(frame), QStringLiteral("pre-encode-%1").arg(frame), dir_, &rawEdges.at(frame));
  }
  audio::AudioMixer stabilizedAudio(stabilized);
  const auto pcmAfter = stabilizedAudio.read(0, 4 * 48000);
  QVERIFY2(bool(pcmAfter), pcmAfter.error.c_str());
  QVERIFY(pcmAfter.samples == pcmBefore.samples);
  const auto projectFile = QDir(dir_).filePath("stabilized.montaz");
  document.saveFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(projectFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == stabilized, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir_).filePath("stabilized.mp4");
  const auto result = exporting::RenderJob(stabilized, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, stabilized.profile, r);
      });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  QCOMPARE(result.videoFrames, qint64(120));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  std::vector<QPointF> encoded;
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if ((count >= 35 && count <= 84) || count == 0 || count == 89 || count == 90 || count == 119) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      if (count >= 35 && count <= 84) {
        const auto position = marker(frame);
        QVERIFY2(position.x() >= 0, qPrintable(QStringLiteral("export frame %1").arg(count)));
        encoded.push_back(position);
        const auto &reference = filtered[size_t(count - 35)];
        QVERIFY(std::hypot(position.x() - reference.x(), position.y() - reference.y()) < 3.);
      }
      if (count == 0 || count == 89 || count == 90 || count == 119)
        edgeCheck(frame, QStringLiteral("export-%1").arg(count), dir_, &rawEdges.at(count), &preEncodedEdges.at(count), true);
    }
    ++count;
  }
  QCOMPARE(count, 120);
  const auto encodedJitter = jitterMetric(encoded);
  QVERIFY(encodedJitter < rawJitter * .8);
  qInfo() << "R14 exported jitter" << encodedJitter << "preview" << filteredJitter;
  audio::AudioReader decoder;
  QVERIFY(bool(decoder.open(std::filesystem::path(output.toStdWString()))));
  QVERIFY(decoder.hasAudio());
  const auto decodedAudio = decoder.read(0, 4 * 48000);
  QVERIFY2(bool(decodedAudio), decodedAudio.error.c_str());
  QCOMPARE(decodedAudio.samples.size(), pcmBefore.samples.size());
  for (int channel = 0; channel < 2; ++channel) {
    double beforePower = 0., afterPower = 0.;
    for (size_t i = size_t(channel); i < pcmBefore.samples.size(); i += 2) {
      beforePower += double(pcmBefore.samples[i]) * pcmBefore.samples[i];
      afterPower += double(decodedAudio.samples[i]) * decodedAudio.samples[i];
    }
    const auto n = double(pcmBefore.samples.size() / 2);
    QVERIFY(std::abs(std::sqrt(beforePower / n) - std::sqrt(afterPower / n)) < .012);
  }
  qInfo().noquote() << "R14 output:" << dir_;
}


void StabilizationTest::irregularMotion() {
  const auto irregularDir = QDir(dir_).filePath("irregular");
  QVERIFY(QDir().mkpath(irregularDir));
  irregular_ = makeJitterFixture(irregularDir, true);
  QVERIFY2(!irregular_.isEmpty(), "irregular jitter fixture generation failed");
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(irregular_)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  editor.showFilm();
  std::vector<QPointF> raw;
  for (int frame = 35; frame <= 84; ++frame) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    const auto position = marker(editor.previewImage());
    QVERIFY2(position.x() >= 0, qPrintable(QStringLiteral("irregular raw frame=%1").arg(frame)));
    raw.push_back(position);
  }
  QVERIFY(editor.stabilizeClip(id, 1.));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
  std::vector<QPointF> stabilized;
  for (int frame = 35; frame <= 84; ++frame) {
    seek(editor, frameStartUs(frame, Rate(30, 1)));
    const auto position = marker(editor.previewImage());
    QVERIFY2(position.x() >= 0, qPrintable(QStringLiteral("irregular filtered frame=%1").arg(frame)));
    stabilized.push_back(position);
  }
  const auto beforeJitter = jitterMetric(raw), afterJitter = jitterMetric(stabilized);
  const auto beforePan = panDistance(raw), afterPan = panDistance(stabilized);
  qInfo() << "R14 irregular seed 0x14b72a91 jitter" << beforeJitter << "->" << afterJitter
          << "pan" << beforePan << "->" << afterPan;
  QVERIFY(beforeJitter > 3.);
  QVERIFY(afterJitter < beforeJitter * .9);
  QVERIFY(beforePan * afterPan > 0. && std::abs(afterPan) > std::abs(beforePan) * .3 &&
          std::abs(afterPan) < std::abs(beforePan) * 2.5);
}

void StabilizationTest::storageDedup() {
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(source_)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  for (int i = 0; i < 10; ++i) QVERIFY(editor.appendSource(sourceId(editor, 0)));
  auto one = editor.project();
  auto curve = std::make_shared<core::StabilizationCurve>();
  curve->streamIndex = 0;
  curve->sourceIn = core::PreciseTimeUs{0, {}};
  curve->sourceOut = core::PreciseTimeUs{4000000, {}};
  curve->strength = .8;
  curve->samples.reserve(50000);
  for (int i = 0; i < 50000; ++i)
    curve->samples.push_back(core::StabilizationSample{qint64(i) * 80, 0., 0., 1.});
  QVERIFY(curve->isValid());
  auto first = std::find_if(one.clips.begin(), one.clips.end(),
                            [](const Clip &clip) { return clip.track == TrackKind::Video; });
  QVERIFY(first != one.clips.end());
  QCOMPARE(first->streamIndex, curve->streamIndex);
  first->stabilization.curve = curve;
  auto ten = one;
  int count = 0;
  for (auto &clip : ten.clips)
    if (clip.track == TrackKind::Video) { clip.stabilization.curve = curve; ++count; }
  QCOMPARE(count, 10);
  const auto file = QDir(dir_).filePath("many-stabilized-copies.montaz");
  QString oneError, tenError;
  const auto encodedOne = storage::ProjectJson::encode(one, file, &oneError);
  QVERIFY2(!encodedOne.isEmpty(), qPrintable(oneError));
  const auto encodedTen = storage::ProjectJson::encode(ten, file, &tenError);
  QVERIFY2(!encodedTen.isEmpty(), qPrintable(tenError));
  qInfo() << "R14 50000-point curve serialized once vs ten references bytes"
          << encodedOne.size() << encodedTen.size();
  QVERIFY2(encodedTen.size() <= encodedOne.size() + 65536,
           qPrintable(QStringLiteral("one=%1 ten=%2").arg(encodedOne.size()).arg(encodedTen.size())));
  const auto decoded = storage::ProjectJson::decode(encodedTen, file);
  QVERIFY2(bool(decoded) && decoded.project.has_value(), qPrintable(decoded.error));
  QVERIFY(*decoded.project == ten);
  const core::StabilizationCurve *shared = nullptr;
  int restored = 0;
  for (const auto &clip : decoded.project->clips) {
    if (clip.track != TrackKind::Video) continue;
    QVERIFY(clip.stabilization.curve);
    if (!shared) shared = clip.stabilization.curve.get();
    QCOMPARE(clip.stabilization.curve.get(), shared);
    ++restored;
  }
  QCOMPARE(restored, 10);
  QCOMPARE(shared->samples.size(), size_t(50000));
  const auto json = QJsonDocument::fromJson(encodedTen).object();
  const auto table = json.value(QStringLiteral("stabilizations")).toArray();
  QCOMPARE(table.size(), 1);
  for (const QJsonValue invalid : {QJsonValue(-1), QJsonValue(1), QJsonValue(1.5),
                                   QJsonValue(QStringLiteral("bad")), QJsonValue(QJsonValue::Null)}) {
    auto modified = json;
    auto clips = modified.value(QStringLiteral("clips")).toArray();
    bool replaced = false;
    for (qsizetype i = 0; i < clips.size(); ++i) {
      auto clip = clips[i].toObject();
      if (!clip.contains(QStringLiteral("stabilization"))) continue;
      clip.insert(QStringLiteral("stabilization"), invalid);
      clips[i] = clip;
      replaced = true;
      break;
    }
    QVERIFY(replaced);
    modified.insert(QStringLiteral("clips"), clips);
    const auto rejected = storage::ProjectJson::decode(QJsonDocument(modified).toJson(QJsonDocument::Compact), file);
    QVERIFY(!rejected.project.has_value());
    QVERIFY(!rejected.error.isEmpty());
  }
  auto legacy = json;
  legacy.remove(QStringLiteral("stabilizations"));
  auto clips = legacy.value(QStringLiteral("clips")).toArray();
  for (qsizetype i = 0; i < clips.size(); ++i) {
    auto clip = clips[i].toObject();
    if (!clip.contains(QStringLiteral("stabilization"))) continue;
    clip.insert(QStringLiteral("stabilization"), table[0]);
    clips[i] = clip;
  }
  legacy.insert(QStringLiteral("clips"), clips);
  const auto legacyDecoded = storage::ProjectJson::decode(QJsonDocument(legacy).toJson(QJsonDocument::Compact), file);
  QVERIFY2(bool(legacyDecoded) && legacyDecoded.project.has_value(), qPrintable(legacyDecoded.error));
  QVERIFY(*legacyDecoded.project == ten);
  qInfo() << "R14 malformed stabilization references rejected; inline legacy accepted";
  QFile output(file);
  QVERIFY(output.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QCOMPARE(output.write(encodedTen), qint64(encodedTen.size()));
  output.close();
  qInfo().noquote() << "R14 shared stabilization project:" << file;
}
void StabilizationTest::frameLimit() {
  core::StabilizationCurve curve;
  curve.streamIndex = 0;
  curve.sourceOut = core::PreciseTimeUs{100000, {}};
  curve.samples.assign(core::maxStabilizationFrames, core::StabilizationSample{});
  QVERIFY(curve.isValid());
  curve.samples.push_back(core::StabilizationSample{});
  QVERIFY(!curve.isValid());
  const auto source = QDir(dir_).filePath("limit-100001.mp4");
  QProcess ffmpeg;
  ffmpeg.start(QString::fromUtf8(FFMPEG_PATH),
      {"-v", "error", "-nostdin", "-f", "lavfi", "-i", "color=c=gray:s=16x16:r=30",
       "-frames:v", "100001", "-c:v", "libx264", "-preset", "ultrafast", "-threads", "2",
       "-g", "300", "-pix_fmt", "yuv420p", "-an", source});
  QVERIFY(ffmpeg.waitForFinished(180000));
  QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
  QProcess probe;
  const auto ffprobe = QFileInfo(QString::fromUtf8(FFMPEG_PATH)).dir().filePath("ffprobe.exe");
  probe.start(ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_entries", "stream=nb_frames",
                        "-of", "default=nw=1:nk=1", source});
  QVERIFY(probe.waitForFinished(30000));
  QCOMPARE(probe.exitCode(), 0);
  QCOMPARE(probe.readAllStandardOutput().trimmed().toLongLong(), qint64(100001));
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(source)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  const bool started = editor.stabilizeClip(id, 1.);
  if (started) QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 300000);
  QVERIFY2(!editor.stabilizationError().isEmpty(), "expected analysis limit error");
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  qInfo() << "R14 100000 valid / 100001 invalid; actual source frames 100001 analysis error"
          << editor.stabilizationError();
}
void StabilizationTest::cancellation() {
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  const auto still = picture(dir_);
  QVERIFY(!still.isEmpty());
  editor.importUrls({QUrl::fromLocalFile(source_), QUrl::fromLocalFile(still)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  const auto id = targetId(editor.project(), 1);
  const auto stillSource = sourceId(editor, 1).toStdString();
  const auto initial = editor.project();
  const auto stillClip = std::find_if(initial.clips.begin(), initial.clips.end(), [&](const Clip &clip) {
    return clip.track == TrackKind::Video && clip.sourceId == stillSource;
  });
  QVERIFY(stillClip != initial.clips.end());
  QVERIFY(editor.selectClip(id));
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.stabilizeClip(id, -.01));
  QVERIFY(!editor.stabilizeClip(id, 1.01));
  QVERIFY(!editor.stabilizeClip(id, std::numeric_limits<double>::quiet_NaN()));
  QVERIFY(!editor.stabilizeClip(QStringLiteral("not-a-clip"), 1.));
  QVERIFY(!editor.stabilizeClip(QString::fromStdString(stillClip->id), .5));
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.stabilizeClip(id, 0.));
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.stabilizeClip(id, 1.));
  editor.cancelStabilization();
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.stabilizeClip(id, 1.));
  QVERIFY(document.dirty());
  document.newDocument();
  document.resolveUnsaved(app::DocumentController::Discard);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY(editor.project().clips.empty());
  qInfo() << "R14 cancellation and document replacement preserved atomic state";
}
void StabilizationTest::editsAndLayers() {
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(source_), QUrl::fromLocalFile(fixture("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  editor.showFilm();
  QVERIFY(editor.stabilizeClip(id, .8));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
  const auto stabilized = editor.project();
  seek(editor, frameStartUs(89, Rate(30, 1)));
  const auto frame89 = editor.previewImage().copy();
  seek(editor, 2000000);
  const auto frame60 = editor.previewImage().copy();
  QVERIFY(editor.insertFreezeFrame(id, 1000000));
  seek(editor, 2500000);
  QCOMPARE(editor.previewImage(), frame60);
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), frame60);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == stabilized);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.beginTrim(id, EditorController::TrimStart));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value(QStringLiteral("loading")).toBool(), 30000);
  QVERIFY(editor.dragTrim(1000000));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value(QStringLiteral("loading")).toBool(), 30000);
  QVERIFY2(editor.trimState().value(QStringLiteral("error")).toString().isEmpty(),
           qPrintable(editor.trimState().value(QStringLiteral("error")).toString()));
  QVERIFY(editor.commitTrim());
  QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
  const auto trimmed = editor.project();
  const auto trimmedClip = std::find_if(trimmed.clips.begin(), trimmed.clips.end(),
                                        [&](const Clip &clip) { return clip.id == id.toStdString(); });
  QVERIFY(trimmedClip != trimmed.clips.end());
  QCOMPARE(trimmedClip->startUs, qint64(1000000));
  seek(editor, 2000000);
  QCOMPARE(editor.previewImage(), frame60);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == stabilized);
  QVERIFY(editor.setClipReversed(id, true));
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), frame89);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == stabilized);
  QVERIFY(editor.setClipRate(id, 2, 1));
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), frame60);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == stabilized);
  QVERIFY(editor.setVideoTransform(id, .1, -.1, .7, 0.));
  QVERIFY(editor.setTransformKeyframe(id, 0, -.2, 0., .6, 0.));
  QVERIFY(editor.setTransformKeyframe(id, 4000000, .2, 0., .6, 0.));
  const auto animated = editor.project();
  seek(editor, 1000000);
  const auto frame1 = editor.previewImage().copy();
  seek(editor, 3000000);
  const auto frame3 = editor.previewImage().copy();
  QVERIFY(editor.selectClip(id));
  seek(editor, 2000000);
  QVERIFY(editor.splitSelectedClip());
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), frame1);
  seek(editor, 3000000);
  QCOMPARE(editor.previewImage(), frame3);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == animated);
  QVERIFY(editor.selectClip(id));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 0);
  QVERIFY(editor.pasteClip());
  seek(editor, 1000000);
  QCOMPARE(editor.previewImage(), frame1);
  seek(editor, 5000000);
  QCOMPARE(editor.previewImage(), frame1);
  const auto copied = editor.project();
  const auto copyFile = QDir(dir_).filePath("copied-stabilization.montaz");
  document.saveFile(QUrl::fromLocalFile(copyFile));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  EditorController reopenedEditor;
  app::DocumentController reopenedDocument;
  reopenedDocument.setEditor(&reopenedEditor);
  reopenedDocument.openFile(QUrl::fromLocalFile(copyFile));
  QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopenedEditor.project() == copied, 30000);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == animated);
  QVERIFY(editor.clearClipStabilization(id));
  const auto cleared = editor.project();
  QVERIFY(cleared != animated);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == animated);
  QVERIFY(editor.setClipReversed(id, true));
  const auto reversedBeforeAnalysis = editor.project();
  QVERIFY(editor.stabilizeClip(id, .65));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
  QVERIFY(editor.project() != reversedBeforeAnalysis);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == reversedBeforeAnalysis);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == animated);
  QVERIFY(editor.setClipRate(id, 2, 1));
  const auto fastBeforeAnalysis = editor.project();
  QVERIFY(editor.stabilizeClip(id, .65));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
  QVERIFY(editor.project() != fastBeforeAnalysis);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == fastBeforeAnalysis);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == animated);
  for (const int lane : {2, 3}) {
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 0), lane, 5000000));
    const auto layer = targetId(editor.project(), lane);
    QVERIFY(editor.selectVideoLayerClip(layer));
    const auto beforeLayer = editor.project();
    std::vector<QPointF> rawLayer;
    for (int frame = 35; frame <= 54; ++frame) {
      seek(editor, 5000000 + frameStartUs(frame, Rate(30, 1)));
      const auto position = marker(editor.previewImage());
      QVERIFY(position.x() >= 0);
      rawLayer.push_back(position);
    }
    QVERIFY(editor.stabilizeClip(layer, .7));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
    QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
    const auto afterLayer = editor.project();
    QVERIFY(afterLayer != beforeLayer);
    std::vector<QPointF> filteredLayer;
    for (int frame = 35; frame <= 54; ++frame) {
      seek(editor, 5000000 + frameStartUs(frame, Rate(30, 1)));
      const auto position = marker(editor.previewImage());
      QVERIFY(position.x() >= 0);
      filteredLayer.push_back(position);
    }
    qInfo() << "R14 V" << lane << "jitter" << jitterMetric(rawLayer) << "->" << jitterMetric(filteredLayer);
    QVERIFY(jitterMetric(rawLayer) > 5.);
    QVERIFY(jitterMetric(filteredLayer) < jitterMetric(rawLayer) * .85);
    if (lane == 3) {
      exporting::RenderSettings settings;
      settings.mode = exporting::RenderMode::Automatic;
      settings.encoder.preference = exporting::EncoderPreference::Cpu;
      const auto output = QDir(dir_).filePath("stabilized-layer.mp4");
      const auto result = exporting::RenderJob(afterLayer, settings).run(
          std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
            return exporting::verifyOutput(file, afterLayer.profile, r);
          });
      QVERIFY(!result.plan.video.canCopy());
      media::VideoReader reader;
      QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
      int count = 0;
      for (;;) {
        const auto decoded = reader.next();
        if (decoded.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
        if (count >= 185 && count <= 204) {
          const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
          const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
          const auto position = marker(frame);
          const auto expected = filteredLayer[size_t(count - 185)];
          QVERIFY(position.x() >= 0 && std::hypot(position.x() - expected.x(), position.y() - expected.y()) < 3.);
        }
        ++count;
      }
      QCOMPARE(qint64(count), result.videoFrames);
    }
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == beforeLayer);
  }
  qInfo() << "R14 split, copy, reverse, rate, transform, animation and V2/V3 history passed";
}


void StabilizationTest::gpuFallback() {
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
    QSKIP("Proba NVENC wymaga MONTAZ_TEST_RTX=1");
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(source_)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.selectClip(id));
  editor.showFilm();
  QVERIFY(editor.stabilizeClip(id, 1.));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.stabilizing(), 180000);
  QVERIFY2(editor.stabilizationError().isEmpty(), qPrintable(editor.stabilizationError()));
  seek(editor, 2000000);
  const auto expected = marker(editor.previewImage());
  QVERIFY(expected.x() >= 0);
  const auto project = editor.project();
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::FullRender;
  settings.encoder.preference = exporting::EncoderPreference::Nvidia;
  settings.tryD3D11Nvenc = true;
  const auto output = QDir(dir_).filePath("stabilized-nvenc.mp4");
  const auto result = exporting::RenderJob(project, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, project.profile, r);
      });
  QCOMPARE(result.videoEncoder.route, exporting::VideoEncodeRoute::NvencRam);
  QVERIFY2(result.videoEncoder.fallbackReason.find("Stabilizacja") != std::string::npos,
           result.videoEncoder.fallbackReason.c_str());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 60) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      const auto actual = marker(frame);
      QVERIFY(actual.x() >= 0 && std::hypot(actual.x() - expected.x(), actual.y() - expected.y()) < 3.);
      edgeCheck(frame, QStringLiteral("nvenc-60"), dir_, nullptr, nullptr, true);
    }
    ++count;
  }
  QCOMPARE(count, 120);
  qInfo() << "R14 NVENC RAM route" << int(result.videoEncoder.route)
          << "reason" << QString::fromStdString(result.videoEncoder.fallbackReason) << "frames" << count;
}
void StabilizationTest::windowWorkflow() {
  const auto longSource = QDir(dir_).filePath("ui-long.mp4");
  QProcess ffmpeg;
  ffmpeg.start(QString::fromUtf8(FFMPEG_PATH),
               {"-v", "error", "-nostdin", "-stream_loop", "9", "-i", source_,
                "-map", "0", "-c", "copy", "-t", "40", longSource});
  QVERIFY(ffmpeg.waitForFinished(60000));
  QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  editor->importUrls({QUrl::fromLocalFile(longSource)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  QVERIFY(editor->setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor->project(), 1);
  QVERIFY(editor->selectClip(id));
  editor->showFilm();
  seek(*editor, 1000000);
  const auto before = editor->project();
  const auto revision = editor->documentRevision();
  auto *strength = named(window, QStringLiteral("stabilizationStrength"));
  QVERIFY(strength && strength->isEnabled());
  QVERIFY(testui::scrollIntoView(window, strength));
  const auto initialStrength = strength->property("value").toDouble();
  strength->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(strength->hasActiveFocus(), 5000);
  const auto frameBeforeKey = editor->projectFrameIndex();
  QTest::keyClick(window, Qt::Key_Right);
  QTRY_VERIFY_WITH_TIMEOUT(strength->property("value").toDouble() > initialStrength, 5000);
  QTest::qWait(250);
  QCOMPARE(editor->projectFrameIndex(), frameBeforeKey);
  QVERIFY(editor->project() == before);
  QCOMPARE(editor->documentRevision(), revision);
  QVERIFY(window->grabWindow().save(QDir(dir_).filePath("ui-ready.png")));
  const auto click = [&](const QString &name) {
    QQuickItem *button = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((button = named(window, name)) && button->isEnabled(), 5000);
    if (testui::scrollViewport(button))
      QVERIFY2(testui::scrollIntoView(window, button), qPrintable(name));
    const QRectF bounds(button->mapToScene(QPointF()), QSizeF(button->width(), button->height()));
    QVERIFY2(QRectF(QPointF(), QSizeF(window->size())).contains(bounds), qPrintable(name));
    QTest::mouseMove(window, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(button));
  };
  click(QStringLiteral("stabilizationButton"));
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(editor->stabilizing(), 5000);
  QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("stabilizationCancel")), 5000);
  QVERIFY(window->grabWindow().save(QDir(dir_).filePath("ui-running.png")));
  click(QStringLiteral("stabilizationCancel"));
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(!editor->stabilizing(), 180000);
  QVERIFY(editor->project() == before);
  QCOMPARE(editor->documentRevision(), revision);
  click(QStringLiteral("stabilizationButton"));
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(!editor->stabilizing(), 180000);
  QVERIFY2(editor->stabilizationError().isEmpty(), qPrintable(editor->stabilizationError()));
  const auto after = editor->project();
  QVERIFY(after != before);
  QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("stabilizationClear")), 5000);
  auto *clear = named(window, QStringLiteral("stabilizationClear"));
  QVERIFY(testui::scrollIntoView(window, clear));
  seek(*editor, 1000000);
  QVERIFY(window->grabWindow().save(QDir(dir_).filePath("ui-done.png")));
  click(QStringLiteral("stabilizationClear"));
  if (QTest::currentTestFailed()) return;
  QVERIFY(editor->project() == before);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == after);
  qInfo().noquote() << "R14 UI:" << dir_;
  window->close();
}
QTEST_MAIN(StabilizationTest)
#include "tst_stabilization.moc"
