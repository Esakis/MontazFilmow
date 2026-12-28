#include "app/EditorController.h"
#include "cache/ProxyJob.h"
#include "core/Evaluate.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/AvSupport.h"
#include "media/VideoReader.h"
#include "preview/SourceResolver.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QUuid>
#include <atomic>
#include <cmath>
#include <mutex>
#include <numbers>
#include <thread>
#include <vector>

using namespace montaz;
namespace {
std::filesystem::path native(const QString &path) {
  return std::filesystem::path(path.toStdWString());
}
int number(const AVFrame &frame) {
  if (frame.format != AV_PIX_FMT_YUV420P || frame.width != 640 || frame.height != 360 || !frame.data[0])
    return -1;
  int result = 0;
  for (int bit = 0; bit < 8; ++bit) {
    int sum = 0;
    for (int y = 316; y < 325; ++y)
      for (int x = 32 + 48 * bit; x < 41 + 48 * bit; ++x)
        sum += frame.data[0][y * frame.linesize[0] + x];
    const int mean = sum / 81;
    if (mean > 180)
      result |= 1 << bit;
    else if (mean > 70)
      return -1;
  }
  return result;
}
int imageNumber(const QImage &image) {
  if (image.size() != QSize(640, 360))
    return -1;
  int result = 0;
  for (int bit = 0; bit < 8; ++bit) {
    int sum = 0;
    for (int y = 316; y < 325; ++y)
      for (int x = 32 + 48 * bit; x < 41 + 48 * bit; ++x)
        sum += qGray(image.pixel(x, y));
    const int mean = sum / 81;
    if (mean > 180)
      result |= 1 << bit;
    else if (mean > 70)
      return -1;
  }
  return result;
}
struct ObserverGuard {
  ~ObserverGuard() {
    media::setInputOpenObserver({});
  }
};
} // namespace

class ProxySwitchTest : public QObject {
  Q_OBJECT
private slots:
  void editingAndExport();
  void activeProxyK2();
  void windowWorkflow();
  void obsoleteWork();
};

void ProxySwitchTest::editingAndExport() {
  const QString dir = QDir(QString::fromUtf8(PROXY_SWITCH_OUTPUT_PATH))
                          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(dir));
  const QString source = QDir(dir).filePath("source.mp4");
  QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("t17-numbered-vfr.mp4"), source));
  cache::CacheStore::Options options;
  options.directory = QDir(dir).filePath("cache");
  options.limitBytes = 500000000;
  app::EditorController editor;
  editor.timelineMedia()->configureDiskCache(options, false);
  editor.importUrls({QUrl::fromLocalFile(source)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 1);
  const QString id = editor.sourceModel()
                         ->data(editor.sourceModel()->index(0, 0), app::SourceModel::SourceIdRole)
                         .toString();
  QVERIFY(editor.appendSource(id));
  QVERIFY(editor.openSource(id));
  const auto project = editor.project();
  const auto revision = editor.documentRevision();
  const bool undo = editor.canUndo(), redo = editor.canRedo();
  QSignalSpy changes(&editor, &app::EditorController::proxyChanged);
  QTRY_COMPARE_WITH_TIMEOUT(editor.proxyState(), int(preview::ProxyState::Missing), 30000);
  editor.createProxy();
  QCOMPARE(editor.proxyState(), int(preview::ProxyState::Building));
  QVERIFY(editor.requestSourceFrame(30));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.sourceFrameIndex() == 30, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(editor.proxyState() == int(preview::ProxyState::Ready) ||
                               editor.proxyState() == int(preview::ProxyState::Failed),
                           180000);
  QVERIFY2(editor.proxyState() == int(preview::ProxyState::Ready), qPrintable(editor.proxyError()));
  QVERIFY(changes.size() > 0);
  QVERIFY(editor.proxyCompleted() > 0);
  cache::CacheStore store(options);
  auto proxy = cache::ProxyJob::find(store, native(source));
  QVERIFY(proxy.has_value());
  QVERIFY(QFileInfo::exists(QString::fromStdWString(proxy->path.wstring())));
  QVERIFY(proxy->map.frames.size() > 40);
  QCOMPARE(editor.sourceTimeUs().toLongLong(), proxy->map.frames[30].sourceTimeUs);
  QCOMPARE(imageNumber(editor.previewImage()), 31);
  editor.useProxy();
  struct Sample {
    qint64 index;
    qint64 time;
    int number;
  };
  std::vector<Sample> samples;
  connect(&editor, &app::EditorController::previewFrameChanged, &editor, [&] {
    if (editor.playing() && editor.previewMode() == app::EditorController::Source &&
        editor.previewUsesProxy() && !editor.previewLoading() &&
        (samples.empty() || editor.sourceFrameIndex() > samples.back().index))
      samples.push_back({editor.sourceFrameIndex(), editor.sourceTimeUs().toLongLong(),
                         imageNumber(editor.previewImage())});
  });
  QVERIFY(editor.play());
  QTRY_VERIFY_WITH_TIMEOUT(editor.previewUsesProxy(), 30000);
  QTRY_VERIFY_WITH_TIMEOUT(samples.size() >= 10, 30000);
  editor.togglePlayback();
  QTRY_VERIFY_WITH_TIMEOUT(!editor.playing(), 10000);
  for (const auto &sample : samples) {
    QVERIFY(sample.index >= 0 && std::size_t(sample.index) < proxy->map.frames.size());
    QCOMPARE(sample.time, proxy->map.frames[std::size_t(sample.index)].sourceTimeUs);
    QCOMPARE(sample.number, int(sample.index + 1));
  }
  qInfo() << "Source proxy presentations" << samples.size() << "indices" << samples.front().index
          << samples.back().index;
  editor.showFilm();
  QVERIFY(editor.requestPreview(0));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.projectFrameIndex() == 0, 30000);
  std::vector<Sample> filmSamples;
  connect(&editor, &app::EditorController::previewFrameChanged, &editor, [&] {
    if (editor.playing() && editor.previewMode() == app::EditorController::Film &&
        editor.previewUsesProxy() && !editor.previewLoading() &&
        (filmSamples.empty() || editor.sourceFrameIndex() > filmSamples.back().index))
      filmSamples.push_back({editor.sourceFrameIndex(), editor.sourceTimeUs().toLongLong(),
                             imageNumber(editor.previewImage())});
  });
  QVERIFY(editor.play());
  QTRY_VERIFY_WITH_TIMEOUT(filmSamples.size() >= 10, 30000);
  editor.togglePlayback();
  QTRY_VERIFY_WITH_TIMEOUT(!editor.playing(), 10000);
  for (const auto &sample : filmSamples) {
    QVERIFY(sample.index >= 0 && std::size_t(sample.index) < proxy->map.frames.size());
    QCOMPARE(sample.time, proxy->map.frames[std::size_t(sample.index)].sourceTimeUs);
    QCOMPARE(sample.number, int(sample.index + 1));
  }
  qInfo() << "Film proxy presentations" << filmSamples.size() << "indices" << filmSamples.front().index
          << filmSamples.back().index;
  QVERIFY(editor.openSource(id));
  QTRY_VERIFY_WITH_TIMEOUT(editor.previewMode() == app::EditorController::Source, 10000);
  QVERIFY(editor.project() == project);
  QCOMPARE(editor.documentRevision(), revision);
  QCOMPARE(editor.canUndo(), undo);
  QCOMPARE(editor.canRedo(), redo);

  // Observe synchronous render openings on the rendering thread only.
  std::mutex mutex;
  std::vector<std::string> inputPaths, verificationPaths;
  std::atomic<bool> verifying{false};
  ObserverGuard guard;
  const auto renderThread = std::this_thread::get_id();
  media::setInputOpenObserver([&, renderThread](const std::string &path) {
    if (std::this_thread::get_id() != renderThread)
      return;
    std::lock_guard lock(mutex);
    (verifying.load() ? verificationPaths : inputPaths).push_back(path);
  });
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::FullCpu;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const QString output = QDir(dir).filePath("render.mp4");
  const auto result = exporting::RenderJob(editor.exportSnapshot(), settings)
                          .run(native(output), [&](const auto &file, const auto &r) {
                            struct VerifyGuard {
                              std::atomic<bool> &flag;
                              explicit VerifyGuard(std::atomic<bool> &f) : flag(f) {
                                flag = true;
                              }
                              ~VerifyGuard() {
                                flag = false;
                              }
                            } verifyGuard(verifying);
                            return exporting::verifyOutput(file, project.profile, r);
                          });
  media::setInputOpenObserver({});
  QVERIFY(result.videoFrames > 0);
  QVERIFY(result.videoEncoderCalls > 0);
  QVERIFY(!inputPaths.empty());
  for (const auto &path : inputPaths) {
    const QString opened = QString::fromUtf8(path.data(), int(path.size()));
    qInfo().noquote() << "Render input opened:" << opened;
    QCOMPARE(QFileInfo(opened).canonicalFilePath(), QFileInfo(source).canonicalFilePath());
  }
  for (const auto &path : verificationPaths) {
    const QString opened = QString::fromUtf8(path.data(), int(path.size()));
    qInfo().noquote() << "Verification input opened:" << opened;
    QVERIFY(QFileInfo(opened).absolutePath() == QFileInfo(output).absolutePath());
    QVERIFY(QFileInfo(opened).fileName().contains(QStringLiteral("partial")));
  }
  media::VideoReader input, rendered;
  QVERIFY(bool(input.open(native(source))));
  QVERIFY(bool(rendered.open(native(output))));
  core::ProjectEvaluator evaluator(project);
  for (int n : {0, 10, 30, 60, 90}) {
    if (n >= result.videoFrames)
      continue;
    const auto plan = evaluator.evaluateFrame(n);
    QVERIFY(plan && plan->video);
    const auto expected = media::readPlannedVideoFrame(input, plan->video->clip);
    const auto actual = rendered.seekByIndex(n);
    QVERIFY(expected.frame && expected.frame->image && actual.frame && actual.frame->image);
    const int expectedNumber = number(*expected.frame->image);
    QVERIFY(expectedNumber > 0);
    QCOMPARE(number(*actual.frame->image), expectedNumber);
  }
  const QString proxyPath = QString::fromStdWString(proxy->path.wstring());
  const qint64 time40 = proxy->map.frames[40].sourceTimeUs;
  proxy.reset();
  QVERIFY(QFile::remove(proxyPath)); // Only the generated copy inside this test directory.
  std::vector<Sample> fallback;
  connect(&editor, &app::EditorController::previewFrameChanged, &editor, [&] {
    if (editor.playing() && !editor.previewUsesProxy() && !editor.previewLoading() &&
        (fallback.empty() || editor.sourceFrameIndex() > fallback.back().index))
      fallback.push_back({editor.sourceFrameIndex(), editor.sourceTimeUs().toLongLong(),
                          imageNumber(editor.previewImage())});
  });
  QVERIFY(editor.play());
  QTRY_VERIFY_WITH_TIMEOUT(fallback.size() >= 10, 30000);
  QVERIFY(!editor.previewUsesProxy());
  editor.togglePlayback();
  QTRY_VERIFY_WITH_TIMEOUT(!editor.playing(), 10000);
  for (const auto &frame : fallback) {
    QVERIFY(frame.index >= 0);
    QCOMPARE(frame.number, int(frame.index + 1));
  }
  qInfo() << "Proxy removed during playback, fallback original frames" << fallback.size() << "state"
          << editor.proxyState() << "indices" << fallback.front().index << fallback.back().index;
  QVERIFY(editor.requestSourceFrame(40));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.sourceFrameIndex() == 40, 30000);
  QVERIFY(!editor.previewUsesProxy());
  QCOMPARE(editor.sourceTimeUs().toLongLong(), time40);
  QCOMPARE(imageNumber(editor.previewImage()), 41);
  QVERIFY(editor.project() == project);
  QCOMPARE(editor.documentRevision(), revision);
  QCOMPARE(editor.canUndo(), undo);
  QCOMPARE(editor.canRedo(), redo);
  qInfo().noquote() << "T57 pliki:" << dir;
}
void ProxySwitchTest::activeProxyK2() {
  for (const QString name : {QStringLiteral("t17-numbered-60.mp4"), QStringLiteral("t17-numbered-vfr.mp4")}) {
    const QString dir = QDir(QString::fromUtf8(PROXY_SWITCH_OUTPUT_PATH))
                            .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString a = dir + "/first.mp4", source = dir + "/source.mp4";
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("t17-numbered-30.mp4"), a));
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(name), source));
    cache::CacheStore::Options options;
    options.directory = dir + "/cache";
    app::EditorController c;
    c.timelineMedia()->configureDiskCache(options, false);
    c.importUrls({QUrl::fromLocalFile(a), QUrl::fromLocalFile(source)});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    auto id = [&](int row) {
      return c.sourceModel()->data(c.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
    };
    QVERIFY(c.appendSource(id(0)));
    const auto start = c.timelineDurationUs();
    QVERIFY(c.appendSource(id(1)));
    QCOMPARE(c.project().profile.fpsNum, std::int64_t(30));
    QVERIFY(c.openSource(id(1)));
    QTRY_COMPARE_WITH_TIMEOUT(c.proxyState(), int(preview::ProxyState::Missing), 30000);
    c.createProxy();
    QTRY_VERIFY_WITH_TIMEOUT(c.proxyState() == int(preview::ProxyState::Ready) ||
                                 c.proxyState() == int(preview::ProxyState::Failed),
                             180000);
    QVERIFY2(c.proxyState() == int(preview::ProxyState::Ready), qPrintable(c.proxyError()));
    c.useProxy();
    QVERIFY(c.play());
    QTRY_VERIFY_WITH_TIMEOUT(c.previewUsesProxy(), 30000);
    c.togglePlayback();
    QTRY_VERIFY_WITH_TIMEOUT(!c.playing(), 10000);
    QVERIFY(c.requestSourceFrame(0));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex() == 0, 30000);
    for (int i = 1; i <= 60; ++i) {
      QVERIFY(c.stepFrame(1));
      QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex() == i, 15000);
      QVERIFY(!c.previewUsesProxy());
      QCOMPARE(imageNumber(c.previewImage()), i + 1);
    }
    QVERIFY(c.markSourceIn());
    QVERIFY(c.stepFrame(1));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex() == 61, 15000);
    QVERIFY(c.markSourceOut());
    QCOMPARE(imageNumber(c.previewImage()), 62);
    QVERIFY(!c.previewUsesProxy());
    c.showFilm();
    QVERIFY(c.requestPreview(start));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex() == 150, 30000);
    QVERIFY(c.stepFrame(1));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex() == 151, 15000);
    QVERIFY(!c.previewUsesProxy());
    qInfo() << "K2 exact original 60 steps and project step" << name << "evidence" << dir;
  }
}

void ProxySwitchTest::windowWorkflow() {
  const QString dir = QDir(QString::fromUtf8(PROXY_SWITCH_OUTPUT_PATH))
                          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(dir));
  const QString source = dir + "/B.mp4";
  QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("B.mp4"), source));
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(w);
  w->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(w, 5000));
  w->requestActivate();
  QVERIFY(QTest::qWaitForWindowActive(w, 5000));
  auto *c = w->findChild<app::EditorController *>();
  QVERIFY(c);
  cache::CacheStore::Options options;
  options.directory = dir + "/cache";
  c->timelineMedia()->configureDiskCache(options, false);
  c->importUrls({QUrl::fromLocalFile(source)});
  QTRY_VERIFY_WITH_TIMEOUT(!c->importing(), 30000);
  QCOMPARE(c->sourceModel()->rowCount(), 1);
  const auto id =
      c->sourceModel()->data(c->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
  QVERIFY(c->appendSource(id));
  QVERIFY(c->openSource(id));
  QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(), int(preview::ProxyState::Missing), 30000);
  std::function<QQuickItem *(QQuickItem *, const QString &)> find;
  find = [&](QQuickItem *x, const QString &n) -> QQuickItem * {
    if (!x)
      return nullptr;
    if (x->objectName() == n && x->isVisible())
      return x;
    for (auto *child : x->childItems())
      if (auto *found = find(child, n))
        return found;
    return nullptr;
  };
  auto named = [&](const char *n) { return find(w->contentItem(), QString::fromLatin1(n)); };
  auto click = [&](QQuickItem *x) {
    if (!x || !x->isEnabled())
      return false;
    QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier,
                      x->mapToScene(QPointF(x->width() / 2, x->height() / 2)).toPoint());
    return true;
  };
  auto menu = [&](const char *action) {
    if (!click(named("proxyMenuButton")))
      return false;
    QTest::qWait(100);
    auto *item = named(action);
    return click(item);
  };
  QVERIFY(w->grabWindow().save(dir + "/01-missing.png"));
  QVERIFY(menu("createProxyButton"));
  QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(), int(preview::ProxyState::Building), 10000);
  QVERIFY(c->requestSourceFrame(30));
  QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex() == 30, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(c->proxyState() == int(preview::ProxyState::Ready) ||
                               c->proxyState() == int(preview::ProxyState::Failed),
                           180000);
  QVERIFY2(c->proxyState() == int(preview::ProxyState::Ready), qPrintable(c->proxyError()));
  QVERIFY(c->proxyCompleted() > 0);
  QVERIFY(w->grabWindow().save(dir + "/02-ready.png"));
  QVERIFY(menu("useProxyButton"));
  QVERIFY(click(named("playPauseButton")));
  QTRY_VERIFY_WITH_TIMEOUT(
      c->playing() && c->previewUsesProxy() && c->audioDiagnostics().playedDeviceFrames > 0, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(c->audioDiagnostics().lastAcceptedPcm.size() > 0, 10000);
  const auto audio = c->audioDiagnostics();
  const auto f = audio.deviceFormat;
  double re = 0, im = 0;
  QVERIFY(f.bytesPerFrame() > 0 && f.sampleRate() > 0);
  const int n = audio.lastAcceptedPcm.size() / f.bytesPerFrame();
  QVERIFY(n > 0);
  for (int i = 0; i < n; ++i) {
    const double v = f.normalizedSampleValue(audio.lastAcceptedPcm.constData() + i * f.bytesPerFrame());
    const double phase = 2 * std::numbers::pi * 880 * i / f.sampleRate();
    re += v * std::cos(phase);
    im -= v * std::sin(phase);
  }
  const double amp = 2 * std::hypot(re, im) / n;
  QVERIFY(amp > 0.005);
  qInfo() << "Original B audio 880 Hz amplitude" << amp << "frames" << n;
  QVERIFY(w->grabWindow().save(dir + "/03-proxy-playing.png"));
  QVERIFY(click(named("playPauseButton")));
  QTRY_VERIFY_WITH_TIMEOUT(!c->playing(), 10000);
  QVERIFY(menu("useOriginalButton"));
  QVERIFY(click(named("playPauseButton")));
  QTRY_VERIFY_WITH_TIMEOUT(c->playing() && !c->previewUsesProxy() && !c->previewLoading(), 30000);
  QVERIFY(click(named("playPauseButton")));
  QTRY_VERIFY_WITH_TIMEOUT(!c->playing(), 10000);
  QVERIFY(menu("useAutomaticProxyButton"));
  c->setPreviewQuality(app::EditorController::Auto);
  QVERIFY(c->requestSourceFrame(0));
  QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex() == 0, 30000);
  const auto baseline = c->previewMetrics();
  QVERIFY(click(named("playPauseButton")));
  QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->audioDiagnostics().positionUs >= 100000, 10000);
  QTest::qSleep(350);
  QTRY_VERIFY_WITH_TIMEOUT(c->audioDiagnostics().positionUs >= 3000000, 45000);
  QTRY_VERIFY_WITH_TIMEOUT(c->previewUsesProxy(), 10000);
  const auto metrics = c->previewMetrics();
  const auto expected = metrics.expectedPlaybackFrames - baseline.expectedPlaybackFrames,
             lost = metrics.skippedPlaybackFrames - baseline.skippedPlaybackFrames;
  QVERIFY(expected > 1);
  QVERIFY(lost * 100 > (expected - 1) * 5);
  QVERIFY(w->grabWindow().save(dir + "/04-auto-proxy.png"));
  qInfo() << "Auto proxy after induced stall" << c->audioDiagnostics().positionUs << "T32"
          << c->previewMetrics().expectedPlaybackFrames << c->previewMetrics().skippedPlaybackFrames
          << "evidence" << dir;
  QVERIFY(click(named("playPauseButton")));
  QTRY_VERIFY_WITH_TIMEOUT(!c->playing(), 10000);
  w->close();
}

void ProxySwitchTest::obsoleteWork() {
  const QString dir = QDir(QString::fromUtf8(PROXY_SWITCH_OUTPUT_PATH))
                          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(dir));
  const QString first = dir + "/large.mp4", second = dir + "/B.mp4";
  QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("t18-numbered-1080p60.mp4"), first));
  QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("B.mp4"), second));
  cache::CacheStore::Options options;
  options.directory = dir + "/cache";
  app::EditorController c;
  c.timelineMedia()->configureDiskCache(options, false);
  c.importUrls({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
  QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
  QCOMPARE(c.sourceModel()->rowCount(), 2);
  auto id = [&](int row) {
    return c.sourceModel()->data(c.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
  };
  QVERIFY(c.openSource(id(0)));
  QTRY_COMPARE_WITH_TIMEOUT(c.proxyState(), int(preview::ProxyState::Missing), 30000);
  c.createProxy();
  QCOMPARE(c.proxyState(), int(preview::ProxyState::Building));
  QVERIFY(c.openSource(id(1)));
  QTRY_COMPARE_WITH_TIMEOUT(c.proxyState(), int(preview::ProxyState::Missing), 30000);
  QTest::qWait(500);
  QCOMPARE(c.proxyState(), int(preview::ProxyState::Missing));
  cache::CacheStore cache(options);
  QVERIFY(!cache::ProxyJob::find(cache, native(first)));
  qInfo() << "Obsolete generation cancelled when source changed" << dir;
}

QTEST_MAIN(ProxySwitchTest)
#include "tst_proxy_switch.moc"
