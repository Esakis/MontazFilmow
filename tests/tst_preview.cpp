#include "app/EditorController.h"
#include "core/Append.h"
#include "core/Evaluate.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "preview/FrameWorker.h"
#include "preview/PreviewItem.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QQuickItem>
#include <QQuickWindow>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QSignalSpy>
#include <QTest>
#include <QUuid>

#include <memory>
#include <optional>
#include <vector>

using namespace montaz;
using app::EditorController;
using app::SourceModel;

namespace {
QString fixture(const char *name)
{
    return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name));
}

bool red(const QColor &c) { return c.isValid() && c.alpha() == 255 && c.red() > 180 && c.green() < 65 && c.blue() < 65; }
bool blue(const QColor &c) { return c.isValid() && c.alpha() == 255 && c.blue() > 180 && c.red() < 65 && c.green() < 65; }
bool black(const QColor &c) { return c.isValid() && c.alpha() == 255 && c.red() < 20 && c.green() < 20 && c.blue() < 20; }
QColor center(const QImage &image)
{
    return image.isNull() ? QColor() : image.pixelColor(image.width() / 2, image.height() / 2);
}

std::shared_ptr<core::Project> projectAB()
{
    auto p = std::make_shared<core::Project>();
    for (const char *name : {"A.mp4", "B.mp4"}) {
        const auto result = media::probe(std::filesystem::path(fixture(name).toStdWString()));
        if (!result) return {};
        p->sources.push_back(result.source);
        const auto added = core::appendSource(*p, result.source.id);
        if (!added.ok()) return {};
        *p = *added.project;
    }
    return p;
}

std::optional<preview::FrameResult> awaitResult(preview::FrameWorker &worker, quint64 generation)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < 15000) {
        auto result = worker.takeResult();
        if (result && result->generation == generation) return result;
        QTest::qWait(10);
    }
    return {};
}

bool importAB(EditorController *controller)
{
    controller->importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(fixture("B.mp4"))});
    QElapsedTimer timer; timer.start();
    while (controller->importing() && timer.elapsed() < 30000) QTest::qWait(10);
    auto *model = controller->sourceModel();
    if (controller->importing() || model->rowCount() != 2) return false;
    for (int i = 0; i < 2; ++i) {
        const auto index = model->index(i, 0);
        if (model->data(index, SourceModel::StatusRole).toInt() != int(SourceModel::Ready)
            || !controller->appendSource(model->data(index, SourceModel::SourceIdRole).toString())) return false;
    }
    return controller->timelineDurationUs() == 10000000;
}

QColor windowPixel(QQuickWindow *window, QQuickItem *item, const QImage &shot)
{
    const QPointF point = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
    const qreal sx = qreal(shot.width()) / window->width();
    const qreal sy = qreal(shot.height()) / window->height();
    const QPoint pixel(qRound(point.x() * sx), qRound(point.y() * sy));
    return shot.rect().contains(pixel) ? shot.pixelColor(pixel) : QColor();
}
}

class PreviewTest : public QObject {
    Q_OBJECT
private slots:
    void workerBoundary();
    void workerGap();
    void workerLatest();
    void workerRevisionAndRecovery();
    void workerDelayedVideo();
    void workerVfrFrames();
    void windowAcceptance();
    void reopenAndClose();
};

void PreviewTest::workerBoundary()
{
    const auto project = projectAB(); QVERIFY(project);
    preview::FrameWorker worker;
    for (int i = 0; i < 2; ++i) {
        const qint64 time = i ? 5000000 : 4999999;
        const auto plan = core::evaluate(*project, time);
        QVERIFY(plan && plan->video);
        QCOMPARE(plan->video->clip.sourceId, project->sources[size_t(i)].id);
        QCOMPARE(plan->video->clip.sourceUs, i ? qint64(0) : qint64(4999999));
        media::VideoReader reference;
        const auto opened = reference.open(plan->video->clip.sourcePath, plan->video->clip.stream.index);
        QVERIFY2(bool(opened), opened.error.c_str());
        const auto decoded = reference.seek(plan->video->clip.sourceUs);
        QVERIFY2(decoded.status == media::VideoReadStatus::Frame && decoded.frame, decoded.error.c_str());
        QVERIFY(decoded.frame->presentationUs); QVERIFY(decoded.frame->presentationPts);
        QCOMPARE(*decoded.frame->presentationUs, i ? qint64(0) : qint64(4966666));
        worker.requestFrame({project, time, 7, quint64(i + 1)});
        const auto result = awaitResult(worker, quint64(i + 1));
        QVERIFY2(result, "Brak wyniku workera w 15 s");
        QCOMPARE(result->timeUs, time); QCOMPARE(result->revision, quint64(7));
        QVERIFY2(result->error.isEmpty(), qPrintable(result->error));
        const QColor c = center(result->image);
        qInfo() << "worker t=" << time << "źródło=" << QString::fromStdString(plan->video->clip.sourceId)
                << "sourceUs=" << plan->video->clip.sourceUs << "PTS=" << *decoded.frame->presentationPts
                << "PTS us=" << *decoded.frame->presentationUs << "RGB=" << c;
        QVERIFY2(i ? blue(c) : red(c), "Niepoprawne kanały obrazu workera");
    }
}

void PreviewTest::workerGap()
{
    auto p = projectAB(); QVERIFY(p);
    for (auto &clip : p->clips) if (clip.startUs == 5000000) clip.startUs += 1000000;
    const auto plan = core::evaluate(*p, 5500000); QVERIFY(plan && !plan->video);
    preview::FrameWorker worker;
    worker.requestFrame({p, 5500000, 1, 1});
    const auto result = awaitResult(worker, 1); QVERIFY(result);
    QCOMPARE(result->timeUs, qint64(5500000)); QVERIFY2(result->error.isEmpty(), qPrintable(result->error));
    QVERIFY(!result->image.isNull());
    QCOMPARE(result->image.size(), QSize(p->profile.width, p->profile.height));
    QVERIFY(black(center(result->image)));
}

void PreviewTest::workerRevisionAndRecovery()
{
    const auto ab = projectAB(); QVERIFY(ab);
    auto ba = std::make_shared<core::Project>();
    for (const int index : {1, 0}) {
        ba->sources.push_back(ab->sources[size_t(index)]);
        const auto appended = core::appendSource(*ba, ba->sources.back().id);
        QVERIFY2(appended.ok(), appended.error.c_str());
        *ba = *appended.project;
    }
    preview::FrameWorker worker;
    worker.requestFrame({ab, 1000000, 10, 201});
    auto result = awaitResult(worker, 201); QVERIFY(result && result->error.isEmpty());
    QVERIFY(red(center(result->image)));
    worker.requestFrame({ba, 1000000, 11, 202});
    result = awaitResult(worker, 202); QVERIFY(result && result->error.isEmpty());
    QCOMPARE(result->revision, quint64(11)); QCOMPARE(result->timeUs, qint64(1000000));
    QVERIFY(blue(center(result->image)));

    auto broken = std::make_shared<core::Project>(*ab);
    broken->sources[0].path = std::filesystem::path(fixture("missing-preview-t15.mp4").toStdWString());
    worker.requestFrame({broken, 1000000, 12, 203});
    result = awaitResult(worker, 203); QVERIFY(result); QVERIFY(!result->error.isEmpty());
    worker.requestFrame({broken, 1000000, 12, 204});
    worker.requestFrame({ba, 1000000, 13, 205});
    result = awaitResult(worker, 205); QVERIFY(result);
    QCOMPARE(result->revision, quint64(13)); QVERIFY(result->error.isEmpty());
    QVERIFY(blue(center(result->image)));
    QTest::qWait(500);
    const auto late = worker.takeResult();
    QVERIFY2(!late || (late->revision == 13 && late->generation == 205 && late->error.isEmpty()),
             "Błąd poprzedniej rewizji zastąpił poprawny obraz");
}

void PreviewTest::workerDelayedVideo()
{
    const QString dir = QDir(QString::fromUtf8(PREVIEW_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("video-delayed.mp4"));
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-itsoffset", "1", "-i", fixture("A.mp4"), "-i", fixture("music.wav"), "-map", "0:v:0", "-map", "1:a:0", "-c:v", "copy", "-c:a", "aac", "-t", "5", "-movie_timescale", "15360", "-video_track_timescale", "15360", "-use_editlist", "1", path});
    QVERIFY(ffmpeg.waitForStarted(10000));
    if (!ffmpeg.waitForFinished(60000)) { ffmpeg.kill(); static_cast<void>(ffmpeg.waitForFinished(5000)); QFAIL("FFmpeg przekroczył limit czasu"); }
    QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
    const auto probe = media::probe(std::filesystem::path(path.toStdWString()));
    QVERIFY2(bool(probe), probe.error.c_str());
    QCOMPARE(probe.source.ptsOriginUs, qint64(0));
    bool videoStart = false, audioStart = false;
    for (const auto &stream : probe.source.streams) {
        if (stream.kind == core::StreamKind::Video) { QVERIFY(stream.startUs); QCOMPARE(*stream.startUs, qint64(1000000)); videoStart = true; }
        if (stream.kind == core::StreamKind::Audio) { QVERIFY(stream.startUs); QCOMPARE(*stream.startUs, qint64(0)); audioStart = true; }
    }
    QVERIFY(videoStart && audioStart);
    auto project = std::make_shared<core::Project>();
    project->sources.push_back(probe.source);
    const auto appended = core::appendSource(*project, probe.source.id);
    QVERIFY2(appended.ok(), appended.error.c_str()); *project = *appended.project;
    preview::FrameWorker worker;
    for (int i = 0; i < 2; ++i) {
        const qint64 time = i ? 1000000 : 999999;
        worker.requestFrame({project, time, 30, quint64(301 + i)});
        const auto result = awaitResult(worker, quint64(301 + i));
        QVERIFY(result); QVERIFY2(result->error.isEmpty(), qPrintable(result->error));
        QVERIFY(!result->image.isNull());
        QCOMPARE(result->image.size(), QSize(project->profile.width, project->profile.height));
        QVERIFY(i ? red(center(result->image)) : black(center(result->image)));
        qInfo() << "delayed video time" << time << "RGB" << center(result->image);
    }
}

void PreviewTest::workerVfrFrames()
{
    const auto path = std::filesystem::path(fixture("seek-vfr.mp4").toStdWString());
    const auto probe = media::probe(path);
    QVERIFY2(bool(probe), probe.error.c_str());
    auto project = std::make_shared<core::Project>();
    project->sources.push_back(probe.source);
    const auto appended = core::appendSource(*project, probe.source.id);
    QVERIFY2(appended.ok(), appended.error.c_str()); *project = *appended.project;
    media::VideoReader sequential;
    const auto opened = sequential.open(path);
    QVERIFY2(bool(opened), opened.error.c_str());
    std::vector<media::VideoFrame> frames;
    while (true) {
        auto read = sequential.next();
        if (read.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(read.status == media::VideoReadStatus::Frame && read.frame && read.frame->presentationUs, read.error.c_str());
        frames.push_back(*read.frame);
    }
    QCOMPARE(frames.size(), size_t(120));
    size_t longGap = 0;
    for (size_t i = 0; i + 1 < frames.size(); ++i)
        if (*frames[i + 1].presentationUs - *frames[i].presentationUs > 50000) { longGap = i; break; }
    QVERIFY(longGap > 0);
    preview::FrameWorker worker;
    quint64 generation = 401;
    for (const size_t index : {longGap, size_t(35), size_t(65), size_t(95)}) {
        const qint64 start = *frames[index].presentationUs;
        const qint64 end = *frames[index + 1].presentationUs;
        const qint64 target = start + (end - start) / 2;
        const auto plan = core::evaluate(*project, target); QVERIFY(plan && plan->video);
        const auto expected = render::renderCpuFrame(*plan, frames[index]);
        const QImage view(expected.pixels.data(), expected.width, expected.height, expected.stride, QImage::Format_RGB32);
        const auto expectedImage = view.copy(); QVERIFY(!expectedImage.isNull());
        worker.requestFrame({project, target, 40, generation});
        const auto result = awaitResult(worker, generation++);
        QVERIFY(result); QVERIFY2(result->error.isEmpty(), qPrintable(result->error));
        QVERIFY(!result->image.isNull());
        QCOMPARE(result->image, expectedImage);
        qInfo() << "VFR index" << index << "target" << target << "PTS us" << start << "next" << end;
    }
}

void PreviewTest::workerLatest()
{
    auto p = projectAB(); QVERIFY(p);
    preview::FrameWorker worker;
    for (quint64 i = 1; i <= 100; ++i)
        worker.requestFrame({p, i % 2 ? 1000000 : 6000000, 1, i});
    auto result = awaitResult(worker, 100); QVERIFY(result);
    QCOMPARE(result->revision, quint64(1)); QCOMPARE(result->timeUs, qint64(6000000));
    QVERIFY2(result->error.isEmpty(), qPrintable(result->error)); QVERIFY(blue(center(result->image)));
    worker.requestFrame({p, 1000000, 1, 101});
    worker.requestFrame({p, 6000000, 2, 102});
    result = awaitResult(worker, 102); QVERIFY(result);
    QCOMPARE(result->revision, quint64(2)); QCOMPARE(result->timeUs, qint64(6000000));
    QVERIFY(blue(center(result->image)));
    QTest::qWait(500);
    const auto late = worker.takeResult();
    QVERIFY2(!late || (late->revision == 2 && late->generation == 102 && blue(center(late->image))),
             "Spóźniona odpowiedź zastąpiła nowszą rewizję");
}

void PreviewTest::windowAcceptance()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
    QVERIFY2(importAB(controller), "Nie udało się zaimportować i dodać A+B");
    auto *previewItem = window->findChild<preview::PreviewItem *>();
    QVERIFY2(previewItem && previewItem->isVisible(), "Brak widocznego PreviewItem w Main.qml");
    auto *ruler = window->findChild<QQuickItem *>(QStringLiteral("timelineRuler"));
    auto *viewport = window->findChild<QQuickItem *>(QStringLiteral("timelineViewport"));
    auto *timeline = window->findChild<QQuickItem *>(QStringLiteral("timeline"));
    auto *cursor = window->findChild<QQuickItem *>(QStringLiteral("timelineCursor"));
    auto *timecode = window->findChild<QQuickItem *>(QStringLiteral("previewTimecode"));
    QVERIFY(ruler && viewport && timeline && cursor && timecode);
    const qreal pps = timeline->property("pixelsPerSecond").toReal(); QVERIFY(pps > 0);
    const QString output = QDir(QString::fromUtf8(PREVIEW_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output)); qInfo().noquote() << "Zrzuty widocznego okna:" << output;
    for (int i = 0; i < 2; ++i) {
        const qint64 time = i ? 5000000 : 4999999;
        const auto plan = core::evaluate(controller->project(), time);
        QVERIFY(plan && plan->video);
        media::VideoReader reference;
        const auto opened = reference.open(plan->video->clip.sourcePath, plan->video->clip.stream.index);
        QVERIFY2(bool(opened), opened.error.c_str());
        const auto decoded = reference.seek(plan->video->clip.sourceUs);
        QVERIFY(decoded.status == media::VideoReadStatus::Frame && decoded.frame && decoded.frame->presentationPts && decoded.frame->presentationUs);
        QCOMPARE(*decoded.frame->presentationUs, i ? qint64(0) : qint64(4966666));
        QVERIFY(controller->requestPreview(time));
        const quint64 generation = controller->requestGeneration();
        QTRY_COMPARE_WITH_TIMEOUT(previewItem->frameGeneration(), generation, 15000);
        QCOMPARE(controller->responseTimeUs(), time); QCOMPARE(controller->frameTimeUs(), time);
        QCOMPARE(previewItem->frameTimeUs(), time);
        QTest::qWait(300);
        const QImage shot = window->grabWindow(); QVERIFY(!shot.isNull());
        const QColor imageColor = center(previewItem->image());
        const QColor visible = windowPixel(window, previewItem, shot);
        qInfo() << "granica okna=" << time << "źródło=" << QString::fromStdString(plan->video->clip.sourceId)
                << "sourceUs=" << plan->video->clip.sourceUs << "PTS=" << *decoded.frame->presentationPts
                << "PTS us=" << *decoded.frame->presentationUs << "obraz=" << imageColor << "okno=" << visible;
        QVERIFY(i ? blue(imageColor) : red(imageColor)); QVERIFY(i ? blue(visible) : red(visible));
        QVERIFY(shot.save(QDir(output).filePath(i ? QStringLiteral("B.png") : QStringLiteral("A.png"))));
    }
    // Kliknięcia w rzeczywistą podziałkę są osobnym warunkiem, nie zastępuje ich API.
    for (int i = 0; i < 2; ++i) {
        const qreal seconds = i ? 5.2 : 4.8;
        const QPoint pos = ruler->mapToScene(QPointF(seconds * pps - viewport->property("contentX").toReal(), ruler->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(pos));
        const quint64 before = controller->requestGeneration();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pos);
        QTRY_VERIFY_WITH_TIMEOUT(controller->requestGeneration() > before, 5000);
        const qint64 requested = controller->requestedTimeUs();
        QVERIFY(i ? requested >= 5000000 : requested < 5000000);
        QTRY_COMPARE_WITH_TIMEOUT(controller->frameGeneration(), controller->requestGeneration(), 15000);
        QCOMPARE(controller->frameTimeUs(), requested);
        QCOMPARE(previewItem->frameTimeUs(), requested);
        const qint64 secondsWhole = requested / 1000000;
        const QString expectedCode = QStringLiteral("%1:%2:%3.%4")
            .arg(secondsWhole / 3600, 2, 10, QLatin1Char('0'))
            .arg(secondsWhole / 60 % 60, 2, 10, QLatin1Char('0'))
            .arg(secondsWhole % 60, 2, 10, QLatin1Char('0'))
            .arg(requested % 1000000, 6, 10, QLatin1Char('0'));
        QTRY_COMPARE_WITH_TIMEOUT(timecode->property("text").toString(), expectedCode, 5000);
        QVERIFY(cursor->isVisible());
        const qreal expectedX = qreal(requested) * pps / 1000000 - viewport->property("contentX").toReal();
        QVERIFY(qAbs(cursor->property("positionX").toReal() - expectedX) < 0.1);
        QVERIFY(qAbs((cursor->x() + cursor->width() / 2) - expectedX) < 1.0);
        QTest::qWait(300);
        const QImage shot = window->grabWindow(); QVERIFY(!shot.isNull());
        const QColor imageColor = center(previewItem->image());
        const QColor visible = windowPixel(window, previewItem, shot);
        qInfo() << "klik" << i << "czas=" << requested << "generacja=" << controller->frameGeneration()
                << "obraz=" << imageColor << "okno=" << visible;
        QVERIFY(i ? blue(imageColor) : red(imageColor)); QVERIFY(i ? blue(visible) : red(visible));
    }
    for (int i = 0; i < 100; ++i) QVERIFY(controller->requestPreview(i % 2 ? 6000000 : 1000000));
    const quint64 generation = controller->requestGeneration();
    const quint64 revision = controller->documentRevision();
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameGeneration(), generation, 15000);
    QTRY_COMPARE_WITH_TIMEOUT(previewItem->frameGeneration(), generation, 5000);
    QTest::qWait(500);
    QCOMPARE(controller->responseTimeUs(), qint64(6000000)); QCOMPARE(controller->responseGeneration(), generation);
    QCOMPARE(controller->frameTimeUs(), qint64(6000000)); QCOMPARE(controller->frameGeneration(), generation);
    QCOMPARE(controller->frameRevision(), revision); QCOMPARE(previewItem->frameRevision(), revision);
    QVERIFY(blue(center(previewItem->image())));
    const QImage finalShot = window->grabWindow(); QVERIFY(!finalShot.isNull());
    QVERIFY(blue(windowPixel(window, previewItem, finalShot)));
    qInfo() << "100 żądań: czas=" << controller->frameTimeUs() << "generacja=" << generation
            << "rewizja=" << revision << "RGB=" << center(previewItem->image());
    QVERIFY(controller->requestPreview(1000000));
    const auto sourceId = controller->sourceModel()->data(controller->sourceModel()->index(1, 0), SourceModel::SourceIdRole).toString();
    QVERIFY(controller->appendSource(sourceId));
    QVERIFY(controller->documentRevision() > revision);
    QVERIFY(controller->requestPreview(6000000));
    const quint64 newGeneration = controller->requestGeneration();
    const quint64 newRevision = controller->documentRevision();
    QTRY_COMPARE_WITH_TIMEOUT(previewItem->frameGeneration(), newGeneration, 15000);
    QTest::qWait(500);
    QCOMPARE(controller->responseTimeUs(), qint64(6000000));
    QCOMPARE(controller->responseGeneration(), newGeneration);
    QCOMPARE(controller->responseRevision(), newRevision);
    QCOMPARE(previewItem->frameRevision(), newRevision);
    QVERIFY(blue(center(previewItem->image())));
    const QImage afterRevision = window->grabWindow(); QVERIFY(!afterRevision.isNull());
    QVERIFY(blue(windowPixel(window, previewItem, afterRevision)));
    window->close();
}

void PreviewTest::reopenAndClose()
{
    for (int pass = 0; pass < 3; ++pass) {
        QElapsedTimer elapsed; elapsed.start();
        {
            QQmlApplicationEngine engine;
            engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
            QCOMPARE(engine.rootObjects().size(), 1);
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
            QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
            auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
            QVERIFY(importAB(controller));
            if (pass != 1) for (int i = 0; i < 100; ++i) QVERIFY(controller->requestPreview(i % 2 ? 6000000 : 1000000));
            elapsed.restart(); window->close();
        }
        qInfo() << "Zamknięcie próba" << pass << "ms=" << elapsed.elapsed();
        QVERIFY2(elapsed.elapsed() < 10000, "Zamknięcie trwało ponad 10 s");
    }
}

QTEST_MAIN(PreviewTest)
#include "tst_preview.moc"
