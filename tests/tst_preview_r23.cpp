#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "cache/CacheStore.h"
#include "preview/PreviewItem.h"
#include "preview/TimelineMedia.h"
#include <QDir>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>

using namespace montaz;

class PreviewR23Test : public QObject {
    Q_OBJECT
private slots:
    void silentEnd_data();
    void silentEnd();
};

void PreviewR23Test::silentEnd_data()
{
    QTest::addColumn<bool>("forceCpu");
    QTest::newRow("cpu") << true;
    QTest::newRow("gpu") << false;
}

void PreviewR23Test::silentEnd()
{
    QFETCH(bool, forceCpu);
    if (!forceCpu && qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Brak żądania próby RTX");
    QStandardPaths::setTestModeEnabled(true);
    const auto dir = QDir(QString::fromUtf8(PREVIEW_R23_OUTPUT)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const auto file = QDir(dir).filePath("silent.mp4");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i",
        "color=c=red:s=320x180:r=30:d=5,drawbox=x=0:y=0:w=iw:h=ih:color=blue:t=fill:enable='gte(t,3)'",
        "-an", "-c:v", "libx264", "-pix_fmt", "yuv420p", file});
    QVERIFY(ffmpeg.waitForFinished(60000));
    QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
    auto *controller = window->findChild<app::EditorController *>();
    auto *view = window->findChild<preview::PreviewItem *>(QStringLiteral("previewItem"));
    QVERIFY(controller && view);
    cache::CacheStore::Options cacheOptions;
    cacheOptions.directory = QDir(dir).filePath("cache");
    cacheOptions.limitBytes = 500000000;
    controller->timelineMedia()->configureDiskCache(cacheOptions, false);
    view->setForceCpu(forceCpu);
    controller->importUrls({QUrl::fromLocalFile(file)});
    QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(), 30000);
    QCOMPARE(controller->sourceModel()->rowCount(), 1);
    const auto id = controller->sourceModel()->data(controller->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(controller->appendSource(id));
    controller->showFilm();
    controller->setPreviewQuality(app::EditorController::Full);
    qint64 presentedIndex = -1;
    quint64 presentedGeneration = 0;
    QObject::connect(controller, &app::EditorController::previewPresented, window,
        [&](const diagnostics::PreviewPresentation &p) {
            if (!p.frame.sourcePreview && p.frame.revision == controller->documentRevision()) {
                presentedIndex = p.frame.projectIndex;
                presentedGeneration = p.frame.generation;
            }
        });
    QVERIFY(controller->requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->frameGeneration() == controller->requestGeneration(), 30000);
    QVERIFY(controller->play());
    QTRY_VERIFY_WITH_TIMEOUT(presentedIndex >= 5, 10000);
    window->hide();
    QTest::qWait(300);
    controller->pause();
    QVERIFY(controller->requestPreview(1000000));
    const auto cancelledGeneration = controller->requestGeneration();
    QVERIFY(controller->requestPreview(3000000));
    QVERIFY(controller->requestGeneration() > cancelledGeneration);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->frameGeneration() == controller->requestGeneration()
        && controller->projectFrameIndex() == 90 && presentedIndex == 90, 30000);
    const auto before = view->surfaceCounters();
    QVERIFY(controller->play());
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(presentedIndex, qint64(149), 15000);
    auto *status = window->findChild<QQuickItem *>(QStringLiteral("previewStatus"));
    QVERIFY(status);
    const bool initialLoading = controller->previewLoading();
    const auto initialStatus = status->property("text").toString();
    const auto initialGeneration = controller->requestGeneration();
    const auto initial = window->grabWindow();
    QVERIFY(!initial.isNull());
    QVERIFY(initial.save(QDir(dir).filePath(forceCpu ? "cpu-first.png" : "gpu-first.png")));
    const auto scene = view->mapToScene(QPointF(view->width() / 2, view->height() / 2));
    const auto sample = [&](const QImage &shot) {
        const auto px = QPoint(qRound(scene.x() * shot.width() / window->width()),
                               qRound(scene.y() * shot.height() / window->height()));
        return shot.rect().contains(px) ? shot.pixelColor(px) : QColor();
    };
    const auto blue = [](const QColor &c) { return c.blue() > 170 && c.red() < 70 && c.green() < 70; };
    const auto initialPixel = sample(initial);
    qInfo() << "R23 first capture" << initialPixel << "loading" << initialLoading << "status" << initialStatus
            << "statusVisible" << status->isVisible() << "requested" << initialGeneration
            << "presented" << presentedGeneration << "evidence" << dir;
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->frameGeneration() == controller->requestGeneration()
        && presentedGeneration == controller->requestGeneration() && presentedIndex == 149, 30000);
    QCOMPARE(controller->projectFrameIndex(), qint64(149));
    const auto image = view->image();
    QVERIFY(!image.isNull());
    const auto center = image.pixelColor(image.width() / 2, image.height() / 2);
    QVERIFY2(blue(center), qPrintable(center.name()));
    if (!forceCpu) QVERIFY(view->surfaceCounters().presentedSurfaces > before.presentedSurfaces);
    else QCOMPARE(view->surfaceCounters().presentedSurfaces, before.presentedSurfaces);
    const auto shot = QDir(dir).filePath(forceCpu ? "cpu-end.png" : "gpu-end.png");
    const auto windowImage = window->grabWindow();
    QVERIFY(!windowImage.isNull());
    const auto visible = sample(windowImage);
    QVERIFY(windowImage.save(shot));
    if (!blue(visible) || (!blue(initialPixel) && !initialLoading)) {
        QTest::qWait(300);
        QVERIFY(window->grabWindow().save(QDir(dir).filePath(forceCpu ? "cpu-after-300ms.png" : "gpu-after-300ms.png")));
    }
    QVERIFY2(blue(initialPixel) || (initialLoading && initialStatus.contains(QStringLiteral("Wczytywanie"))),
             qPrintable(QStringLiteral("Pierwszy piksel %1, ładowanie %2, status %3").arg(initialPixel.name()).arg(initialLoading).arg(initialStatus)));
    QVERIFY2(blue(visible), qPrintable(visible.name()));
    qInfo() << "R23 silent end forceCpu" << forceCpu << "presented frame" << presentedIndex
            << "image pixel" << center << "window pixel" << visible << "shot" << shot;
}

QTEST_MAIN(PreviewR23Test)
#include "tst_preview_r23.moc"
