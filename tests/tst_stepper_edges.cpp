#include "app/EditorController.h"
#include "preview/PreviewItem.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <vector>

using montaz::app::EditorController;
using montaz::app::SourceModel;

namespace {
QString tempDir()
{
    return QDir(QString::fromUtf8(STEPPER_EDGES_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
}

bool generate(const QStringList &args)
{
    QProcess process;
    process.start(QString::fromUtf8(FFMPEG_PATH), args);
    if (!process.waitForStarted(10000)) return false;
    if (!process.waitForFinished(120000)) { process.kill(); static_cast<void>(process.waitForFinished(5000)); return false; }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        qWarning().noquote() << QString::fromUtf8(process.readAllStandardError()); return false;
    }
    return true;
}

bool importOne(EditorController &controller, const QString &path)
{
    controller.importUrls({QUrl::fromLocalFile(path)});
    QElapsedTimer timer; timer.start();
    while (controller.importing() && timer.elapsed() < 30000) QTest::qWait(10);
    auto *model = controller.sourceModel();
    if (controller.importing() || model->rowCount() != 1) return false;
    const auto index = model->index(0, 0);
    if (model->data(index, SourceModel::StatusRole).toInt() != int(SourceModel::Ready)) return false;
    const QString id = model->data(index, SourceModel::SourceIdRole).toString();
    return !QUuid(id).isNull() && controller.openSource(id);
}

int encodedNumber(const QImage &image)
{
    if (image.size() != QSize(1920, 1080) && image.size() != QSize(640, 360)) return -1;
    int number = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = 316; y < 325; ++y)
            for (int x = 32 + 48 * bit; x < 41 + 48 * bit; ++x)
                sum += image.pixelColor(x, y).red();
        const int mean = sum / 81;
        if (mean > 180) number |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return number;
}

bool scrollbarsMatch(QQuickItem *screen, bool horizontal, bool vertical)
{
    QList<QQuickItem *> pending{screen};
    int found = 0;
    while (!pending.isEmpty()) {
        auto *item = pending.takeLast(); pending.append(item->childItems());
        if (!item->inherits("QQuickScrollBar")) continue;
        const int orientation = item->property("orientation").toInt();
        if (orientation != int(Qt::Horizontal) && orientation != int(Qt::Vertical)) return false;
        const bool needed = orientation == int(Qt::Horizontal) ? horizontal : vertical;
        if (item->property("policy").toInt() != int(needed ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff)) return false;
        ++found;
    }
    return found == 2;
}
}

class StepperEdgesTest : public QObject {
    Q_OBJECT
private slots:
    void fullResolutionAndQueuedSteps();
    void duplicatePtsHaveDistinctImages();
    void sourceSwitchDuringPendingDecode();
    void largeImageWindowPan();
    void editableFocusDoesNotControlPlayback();
    void warmedK2Presentation1080();
    void warmedK2CachedPair1080();
};

void StepperEdgesTest::fullResolutionAndQueuedSteps()
{
    const QString dir = tempDir(); QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("moving-4k.mp4"));
    QVERIFY2(generate({"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "testsrc2=size=3840x2160:rate=30:duration=0.4", "-frames:v", "12", "-an", "-c:v", "libx264", "-preset", "ultrafast", "-threads", "2", "-crf", "30", "-pix_fmt", "yuv420p", "-g", "12", "-bf", "2", path}), "Nie udało się utworzyć próbki 4K");
    EditorController controller;
    QVERIFY(importOne(controller, path));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(0), 30000);
    QVERIFY2(controller.previewError().isEmpty(), qPrintable(controller.previewError()));
    QVERIFY(!controller.previewImage().isNull());
    QCOMPARE(controller.previewImage().size(), QSize(3840, 2160));

    const QList<qint64> expected{1, 2, 3, 2, 1, 2, 3, 2, 3};
    QList<qint64> observed;
    bool sizesValid = true;
    QObject::connect(&controller, &EditorController::previewFrameChanged, &controller, [&] {
        const auto i = controller.sourceFrameIndex();
        if (i >= 0 && (observed.isEmpty() || observed.back() != i)) observed.push_back(i);
        if (controller.previewImage().isNull() || controller.previewImage().size() != QSize(3840, 2160)) sizesValid = false;
    });
    for (int direction : {1, 1, 1, -1, -1, 1, 1, -1, 1}) QVERIFY(controller.stepFrame(direction));
    QTRY_VERIFY_WITH_TIMEOUT(observed.size() >= expected.size(), 60000);
    QCOMPARE(observed, expected);
    QVERIFY(sizesValid);
    QVERIFY2(controller.previewError().isEmpty(), qPrintable(controller.previewError()));

    QVERIFY(controller.requestSourceFrame(11));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(11), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameCount(), qint64(12), 30000);
    static_cast<void>(controller.stepFrame(1)); static_cast<void>(controller.stepFrame(1));
    QTest::qWait(300);
    QCOMPARE(controller.sourceFrameIndex(), qint64(11));
    QVERIFY(controller.stepFrame(-1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(10), 30000);
    QCOMPARE(controller.previewImage().size(), QSize(3840, 2160));
    qInfo() << "4K source: 12 klatek, oryginał 3840x2160, kolejka mieszana i granica OK;" << dir;
}

void StepperEdgesTest::duplicatePtsHaveDistinctImages()
{
    const QString dir = tempDir(); QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("duplicate.mkv"));
    QVERIFY(generate({"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "testsrc2=size=128x72:rate=10:duration=1", "-vf", "setpts=if(eq(N\\,2)\\,1\\,N)/(10*TB)", "-fps_mode", "passthrough", "-c:v", "ffv1", "-enc_time_base", "1:1000", path}));
    EditorController controller;
    QVERIFY(importOne(controller, path));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(0), 30000);
    QVERIFY(controller.stepFrame(1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(1), 30000);
    QVERIFY(controller.sourcePts().isValid());
    const qint64 firstPts = controller.sourcePts().toLongLong();
    const QImage first = controller.previewImage(); QVERIFY(!first.isNull());
    QVERIFY(controller.stepFrame(1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(2), 30000);
    QCOMPARE(controller.sourcePts().toLongLong(), firstPts);
    const QImage second = controller.previewImage(); QVERIFY(!second.isNull());
    QVERIFY2(first != second, "Dwa różne obrazy o tym samym PTS zlały się w jedną klatkę");
    QVERIFY(controller.stepFrame(-1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(1), 30000);
    QCOMPARE(controller.sourcePts().toLongLong(), firstPts);
    QCOMPARE(controller.previewImage(), first);
    QVERIFY(controller.stepFrame(1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(2), 30000);
    QCOMPARE(controller.previewImage(), second);
    QVERIFY2(controller.previewError().isEmpty(), qPrintable(controller.previewError()));
    qInfo() << "Powtórzony PTS" << firstPts << "indeksy 1 i 2: różne obrazy, kroki w obie strony OK";
}

void StepperEdgesTest::sourceSwitchDuringPendingDecode()
{
    const QString dir = tempDir(); QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("switch-4k.mp4"));
    QVERIFY(generate({"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "testsrc2=size=3840x2160:rate=30:duration=0.4", "-frames:v", "12", "-an", "-c:v", "libx264", "-preset", "ultrafast", "-threads", "2", "-crf", "30", "-pix_fmt", "yuv420p", "-g", "12", "-bf", "2", path}));
    const QString referencePath = QDir(dir).filePath(QStringLiteral("frame-4.png"));
    QVERIFY(generate({"-v", "error", "-nostdin", "-n", "-i", path, "-vf", "select=eq(n\\,4),scale=in_color_matrix=bt709:out_color_matrix=bt709,format=rgb24", "-frames:v", "1", referencePath}));
    const QImage reference(referencePath); QCOMPARE(reference.size(), QSize(3840, 2160));
    EditorController controller;
    const QString numbered = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t17-numbered-30.mp4"));
    controller.importUrls({QUrl::fromLocalFile(path), QUrl::fromLocalFile(numbered)});
    QElapsedTimer timer; timer.start();
    while (controller.importing() && timer.elapsed() < 30000) QTest::qWait(10);
    QVERIFY(!controller.importing());
    auto *model = controller.sourceModel(); QCOMPARE(model->rowCount(), 2);
    const QString first = model->data(model->index(0, 0), SourceModel::SourceIdRole).toString();
    const QString second = model->data(model->index(1, 0), SourceModel::SourceIdRole).toString();
    QVERIFY(!QUuid(first).isNull() && !QUuid(second).isNull() && first != second);
    QVERIFY(controller.openSource(first));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(0), 30000);
    const QImage firstImage = controller.previewImage();
    QCOMPARE(firstImage.size(), QSize(3840, 2160));
    QVERIFY(controller.requestSourceFrame(8));
    const quint64 abandonedGeneration = controller.requestGeneration();
    // Bez przetwarzania zdarzeń GUI: odpowiedź poprzedniego żądania nie mogła zostać dostarczona.
    QVERIFY(controller.openSource(second));
    const quint64 secondGeneration = controller.requestGeneration();
    QVERIFY(secondGeneration > abandonedGeneration);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameGeneration(), secondGeneration, 30000);
    QCOMPARE(controller.previewSourceId(), second);
    QCOMPARE(controller.frameSourceName(), QStringLiteral("t17-numbered-30.mp4"));
    QCOMPARE(controller.sourceFrameIndex(), qint64(0));
    QCOMPARE(encodedNumber(controller.previewImage()), 1);
    QTest::qWait(500);
    QCOMPARE(controller.frameGeneration(), secondGeneration);
    QCOMPARE(controller.previewSourceId(), second);
    QCOMPARE(encodedNumber(controller.previewImage()), 1);
    QVERIFY(controller.openSource(first));
    QVERIFY(controller.requestSourceFrame(4));
    const quint64 returnedGeneration = controller.requestGeneration();
    QVERIFY(returnedGeneration > secondGeneration);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameGeneration(), returnedGeneration, 30000);
    QCOMPARE(controller.previewSourceId(), first);
    QCOMPARE(controller.frameSourceName(), QStringLiteral("switch-4k.mp4"));
    QCOMPARE(controller.sourceFrameIndex(), qint64(4));
    QCOMPARE(controller.previewImage().size(), QSize(3840, 2160));
    QVERIFY(controller.previewImage() != firstImage);
    for (const QPoint point : {QPoint(160, 160), QPoint(900, 600), QPoint(1920, 1080), QPoint(2900, 1500)}) {
        const QColor actual = controller.previewImage().pixelColor(point);
        const QColor expected = reference.pixelColor(point);
        qInfo() << "4K reference" << point << actual << expected;
        QVERIFY(actual.isValid() && expected.isValid());
        QVERIFY(qAbs(actual.red() - expected.red()) <= 12);
        QVERIFY(qAbs(actual.green() - expected.green()) <= 12);
        QVERIFY(qAbs(actual.blue() - expected.blue()) <= 12);
    }
    QVERIFY2(controller.previewError().isEmpty(), qPrintable(controller.previewError()));
    qInfo() << "Przełączenie 4K -> 640x360 -> 4K, generacje" << abandonedGeneration << secondGeneration << returnedGeneration;
}

void StepperEdgesTest::largeImageWindowPan()
{
    const QString dir = tempDir(); QVERIFY(QDir().mkpath(dir));
    const QString input = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t17-numbered-30.mp4"));
    const QString path = QDir(dir).filePath(QStringLiteral("numbered-4k.mp4"));
    QVERIFY(generate({"-v", "error", "-nostdin", "-n", "-i", input, "-vf", "scale=3840:2160:flags=neighbor", "-frames:v", "12", "-an", "-c:v", "libx264", "-preset", "ultrafast", "-threads", "2", "-crf", "18", "-pix_fmt", "yuv420p", path}));
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>();
    auto *view = window->findChild<montaz::preview::PreviewItem *>();
    auto *viewport = window->findChild<QQuickItem *>(QStringLiteral("previewViewport"));
    auto *fit = window->findChild<QQuickItem *>(QStringLiteral("fitButton"));
    auto *actual = window->findChild<QQuickItem *>(QStringLiteral("actualSizeButton"));
    auto *player = window->findChild<QQuickItem *>(QStringLiteral("player"));
    QVERIFY(controller && view && viewport && fit && actual && player);
    auto *screen = viewport->parentItem(); QVERIFY(screen);
    QVERIFY(importOne(*controller, path));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    const QImage source = controller->previewImage(); QCOMPARE(source.size(), QSize(3840, 2160));
    int number = 0;
    for (int bit = 0; bit < 8; ++bit) if (source.pixelColor((36 + bit * 48) * 6, 320 * 6).red() > 180) number |= 1 << bit;
    QCOMPARE(number, 1);
    auto click = [&](QQuickItem *item) { QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint()); };
    click(fit);
    QTRY_VERIFY_WITH_TIMEOUT(!player->property("nativeZoom").toBool(), 5000);
    QVERIFY(!screen->property("showHorizontal").toBool() && !screen->property("showVertical").toBool());
    QVERIFY(scrollbarsMatch(screen, false, false));
    QTest::qWait(250);
    QImage shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(dir).filePath(QStringLiteral("4k-dopasuj.png"))));
    const qreal scale = qMin(view->width()/3840.0, view->height()/2160.0);
    QVERIFY(scale > 0);
    const QRectF fitRect((view->width()-3840*scale)/2, (view->height()-2160*scale)/2, 3840*scale, 2160*scale);
    QVERIFY(fitRect.left() >= 0 && fitRect.top() >= 0 && fitRect.right() <= view->width()+0.01 && fitRect.bottom() <= view->height()+0.01);
    for (int x : {320, 960, 2240}) {
        const QPointF scene = view->mapToScene(fitRect.topLeft() + QPointF(x*scale, 300*scale));
        const QPoint p(qRound(scene.x()*shot.width()/window->width()), qRound(scene.y()*shot.height()/window->height()));
        QVERIFY(shot.rect().contains(p));
        const QColor observed = shot.pixelColor(p), expected = source.pixelColor(x, 300);
        QVERIFY(qAbs(observed.red()-expected.red()) < 35 && qAbs(observed.green()-expected.green()) < 35 && qAbs(observed.blue()-expected.blue()) < 35);
    }
    int displayedNumber = 0;
    for (int bit = 0; bit < 8; ++bit) {
        const QPointF scene = view->mapToScene(fitRect.topLeft() + QPointF((36 + bit*48)*6*scale, 320*6*scale));
        const QPoint p(qRound(scene.x()*shot.width()/window->width()), qRound(scene.y()*shot.height()/window->height()));
        QVERIFY(shot.rect().contains(p));
        const int red = shot.pixelColor(p).red();
        QVERIFY(red < 70 || red > 180);
        if (red > 180) displayedNumber |= 1 << bit;
    }
    QCOMPARE(displayedNumber, number);
    click(actual);
    QTRY_VERIFY_WITH_TIMEOUT(player->property("nativeZoom").toBool(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(screen->property("showHorizontal").toBool() && screen->property("showVertical").toBool(), 5000);
    QVERIFY(scrollbarsMatch(screen, true, true));
    const qreal dpi = player->property("displayScale").toReal(); QVERIFY(dpi > 0);
    const QRectF rect = view->nativeRect();
    QVERIFY(qAbs(rect.width()*dpi-3840) < 1 && qAbs(rect.height()*dpi-2160) < 1);
    QVERIFY(viewport->setProperty("contentX", 0));
    QVERIFY(viewport->setProperty("contentY", 1850.0/dpi));
    QTest::qWait(100);
    const qreal before = viewport->property("contentX").toReal();
    const QPoint start = viewport->mapToScene(QPointF(viewport->width()/2, viewport->height()/2)).toPoint();
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(window, start + QPoint(-80, 0), 100);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, start + QPoint(-80, 0));
    QTRY_VERIFY_WITH_TIMEOUT(viewport->property("contentX").toReal() > before, 5000);
    QTest::qWait(250); shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(dir).filePath(QStringLiteral("4k-100-procent-pan.png"))));
    const QPointF bitScene = view->mapToScene(view->nativeRect().topLeft() + QPointF(36.0*6/dpi, 320.0*6/dpi));
    QVERIFY(viewport->contains(viewport->mapFromScene(bitScene)));
    const QPoint bitPixel(qRound(bitScene.x()*shot.width()/window->width()), qRound(bitScene.y()*shot.height()/window->height()));
    QVERIFY(shot.rect().contains(bitPixel));
    QVERIFY(shot.pixelColor(bitPixel).red() > 180); // Bit 0 numeru klatki 1.
    for (qreal fraction : {0.23, 0.45, 0.72}) {
        const QPointF scene = viewport->mapToScene(QPointF(viewport->width()*fraction, viewport->height()*0.25));
        const QPoint pixel(qRound(scene.x()*shot.width()/window->width()), qRound(scene.y()*shot.height()/window->height()));
        const QPointF sourcePoint = (view->mapFromScene(scene)-view->nativeRect().topLeft())*dpi;
        QVERIFY(shot.rect().contains(pixel));
        const QColor observed = shot.pixelColor(pixel);
        bool matches = false;
        for (int dy=-1; dy<=1; ++dy) for (int dx=-1; dx<=1; ++dx) {
            const QPoint p(qRound(sourcePoint.x())+dx, qRound(sourcePoint.y())+dy);
            if (!source.rect().contains(p)) continue;
            const QColor expected = source.pixelColor(p);
            matches |= qAbs(observed.red()-expected.red()) < 35 && qAbs(observed.green()-expected.green()) < 35 && qAbs(observed.blue()-expected.blue()) < 35;
        }
        QVERIFY(matches);
    }
    qInfo().noquote() << "4K okno, klatka" << number << "DPI" << dpi << "zrzuty:" << dir;
    window->close();
}

void StepperEdgesTest::editableFocusDoesNotControlPlayback()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
    const QString path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4"));
    QVERIFY(importOne(*controller, path));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    const auto row = controller->sourceModel()->index(0, 0);
    QVERIFY(controller->appendSource(controller->sourceModel()->data(row, SourceModel::SourceIdRole).toString()));
    QVERIFY(controller->openSource(controller->sourceModel()->data(row, SourceModel::SourceIdRole).toString()));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nTextInput { width: 140; height: 30; text: 'abc'; color: 'white' }", QUrl());
    QObject *object = component.create(); QVERIFY2(object, qPrintable(component.errorString()));
    auto *input = qobject_cast<QQuickItem *>(object); QVERIFY(input);
    input->setParent(window->contentItem()); input->setParentItem(window->contentItem());
    input->setPosition(QPointF(15, 15)); input->setZ(1000); input->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), 5000);
    QVERIFY(controller->isTextEditing(input));
    QTest::keyClick(window, Qt::Key_End);
    const qint64 before = controller->sourceFrameIndex();
    const quint64 generation = controller->frameGeneration();
    QTest::keyClick(window, Qt::Key_Space);
    QTest::keyClick(window, Qt::Key_Left);
    QTest::keyClick(window, Qt::Key_Right);
    QTest::qWait(300);
    QCOMPARE(input->property("text").toString(), QStringLiteral("abc "));
    QVERIFY(!controller->playing());
    QCOMPARE(controller->sourceFrameIndex(), before);
    QCOMPARE(controller->frameGeneration(), generation);
    QVERIFY2(controller->previewError().isEmpty(), qPrintable(controller->previewError()));
    window->close();
}

// Jawna próba wydajnościowa, poza domyślnym CTest.
void StepperEdgesTest::warmedK2Presentation1080()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>();
    auto *view = window->findChild<montaz::preview::PreviewItem *>();
    auto *button = window->findChild<QQuickItem *>(QStringLiteral("stepForwardButton"));
    QVERIFY(controller && view && button && button->isVisible());
    const QString file = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t18-numbered-1080p60.mp4"));
    QVERIFY2(QFileInfo::exists(file), qPrintable(file));
    QVERIFY(importOne(*controller, file));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(view->frameGeneration(), controller->frameGeneration(), 5000);
    QCOMPARE(encodedNumber(view->image()), 1);
    button->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), 5000);

    using Clock = std::chrono::steady_clock;
    auto nowNs = [] { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); };
    struct Measurement {
        std::atomic<qint64> expected{-1}, token{0}, ready{0}, synced{0}, startNs{0}, elapsedNs{-1};
    };
    auto state = std::make_shared<Measurement>();
    QObject::connect(view, &montaz::preview::PreviewItem::frameChanged, window, [state, controller, view, window] {
        if (controller->sourceFrameIndex() == state->expected.load()
            && view->frameGeneration() == controller->frameGeneration()) {
            state->ready.store(state->token.load());
            window->requestUpdate();
        }
    });
    // Wątki renderowania korzystają wyłącznie z atomowych danych przekazanych
    // przez GUI. Synchronizacja poprzedza swap tej samej ramki sceny.
    QObject::connect(window, &QQuickWindow::afterSynchronizing, window, [state] {
        const auto token = state->token.load();
        state->synced.store(token != 0 && state->ready.load() == token ? token : 0);
    }, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::frameSwapped, window, [state, nowNs] {
        const auto token = state->token.load();
        if (token != 0 && state->synced.exchange(0) == token && state->elapsedNs.load() < 0)
            state->elapsedNs.store(nowNs() - state->startNs.load());
    }, Qt::DirectConnection);

    auto step = [&](int direction, qint64 index, double &milliseconds) {
        state->expected.store(index); state->ready.store(0); state->synced.store(0);
        state->elapsedNs.store(-1); state->token.fetch_add(1);
        state->startNs.store(nowNs());
        QTest::keyClick(window, direction > 0 ? Qt::Key_Right : Qt::Key_Left);
        QElapsedTimer deadline; deadline.start();
        while (state->elapsedNs.load() < 0 && deadline.elapsed() < 15000) QTest::qWait(1);
        if (state->elapsedNs.load() < 0 || !controller->previewError().isEmpty()) return false;
        milliseconds = double(state->elapsedNs.load()) / 1000000.0;
        // Kontrola pełnego obrazu i numeru następuje po zapisaniu czasu, przed kolejnym krokiem.
        return controller->sourceFrameIndex() == index && !view->image().isNull()
            && view->image().size() == QSize(1920, 1080)
            && encodedNumber(view->image()) == index + 1;
    };
    double measured = 0;
    for (int i = 1; i <= 20; ++i) QVERIFY2(step(1, i, measured), "Nie udało się rozgrzać bufora");
    std::vector<double> forward, backward;
    for (int i = 21; i <= 120; ++i) {
        QVERIFY2(step(1, i, measured), "Niepoprawna prezentacja kroku w przód");
        forward.push_back(measured); qInfo() << "K2 forward index" << i << "frame" << i + 1 << "ms" << measured;
    }
    for (int i = 119; i >= 20; --i) {
        QVERIFY2(step(-1, i, measured), "Niepoprawna prezentacja kroku wstecz");
        backward.push_back(measured); qInfo() << "K2 backward index" << i << "frame" << i + 1 << "ms" << measured;
    }
    auto p95 = [](std::vector<double> values) {
        std::sort(values.begin(), values.end());
        return values[(values.size() * 95 + 99) / 100 - 1];
    };
    qInfo() << "K2 1080p: 100 kroków na kierunek, p95 ms forward" << p95(forward)
            << "backward" << p95(backward) << "cel <50 ms";
    state->expected.store(-1);
    window->close();
}

// Osobna proba cieplej pary przez granice GOP, poza CTest.
void StepperEdgesTest::warmedK2CachedPair1080()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>();
    auto *view = window->findChild<montaz::preview::PreviewItem *>();
    auto *button = window->findChild<QQuickItem *>(QStringLiteral("stepForwardButton"));
    QVERIFY(controller && view && button && button->isVisible());
    const QString file = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t18-numbered-1080p60.mp4"));
    QVERIFY2(QFileInfo::exists(file), qPrintable(file));
    QVERIFY(importOne(*controller, file));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(view->frameGeneration(), controller->frameGeneration(), 5000);
    QCOMPARE(encodedNumber(view->image()), 1);
    button->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), 5000);

    using Clock = std::chrono::steady_clock;
    auto nowNs = [] { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); };
    struct Measurement {
        std::atomic<qint64> expected{-1}, token{0}, ready{0}, synced{0}, startNs{0}, elapsedNs{-1};
    };
    auto state = std::make_shared<Measurement>();
    QObject::connect(view, &montaz::preview::PreviewItem::frameChanged, window, [state, controller, view, window] {
        if (controller->sourceFrameIndex() == state->expected.load()
            && view->frameGeneration() == controller->frameGeneration()) {
            state->ready.store(state->token.load());
            window->requestUpdate();
        }
    });
    // Wątki renderowania korzystają wyłącznie z atomowych danych przekazanych
    // przez GUI. Synchronizacja poprzedza swap tej samej ramki sceny.
    QObject::connect(window, &QQuickWindow::afterSynchronizing, window, [state] {
        const auto token = state->token.load();
        state->synced.store(token != 0 && state->ready.load() == token ? token : 0);
    }, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::frameSwapped, window, [state, nowNs] {
        const auto token = state->token.load();
        if (token != 0 && state->synced.exchange(0) == token && state->elapsedNs.load() < 0)
            state->elapsedNs.store(nowNs() - state->startNs.load());
    }, Qt::DirectConnection);

    auto step = [&](int direction, qint64 index, double &milliseconds) {
        state->expected.store(index); state->ready.store(0); state->synced.store(0);
        state->elapsedNs.store(-1); state->token.fetch_add(1);
        state->startNs.store(nowNs());
        QTest::keyClick(window, direction > 0 ? Qt::Key_Right : Qt::Key_Left);
        QElapsedTimer deadline; deadline.start();
        while (state->elapsedNs.load() < 0 && deadline.elapsed() < 15000) QTest::qWait(1);
        if (state->elapsedNs.load() < 0 || !controller->previewError().isEmpty()) return false;
        milliseconds = double(state->elapsedNs.load()) / 1000000.0;
        // Kontrola pełnego obrazu i numeru następuje po zapisaniu czasu, przed kolejnym krokiem.
        return controller->sourceFrameIndex() == index && !view->image().isNull()
            && view->image().size() == QSize(1920, 1080)
            && encodedNumber(view->image()) == index + 1;
    };
    double measured = 0;
    for (int i = 1; i <= 59; ++i) QVERIFY2(step(1, i, measured), "Nie udalo sie rozgrzac i dojsc do GOP");
    QVERIFY(step(1, 60, measured));
    QVERIFY(step(-1, 59, measured));
    std::vector<double> forward, backward;
    for (int i = 0; i < 100; ++i) {
        QVERIFY2(step(1, 60, measured), "Niepoprawna prezentacja pary w przod");
        forward.push_back(measured); qInfo() << "K2 pair forward index 60 frame 61 ms" << measured;
        QVERIFY2(step(-1, 59, measured), "Niepoprawna prezentacja pary wstecz");
        backward.push_back(measured); qInfo() << "K2 pair backward index 59 frame 60 ms" << measured;
    }
    auto p95 = [](std::vector<double> values) {
        std::sort(values.begin(), values.end());
        return values[(values.size() * 95 + 99) / 100 - 1];
    };
    qInfo() << "K2 1080p: 100 kroków na kierunek, p95 ms forward" << p95(forward)
            << "backward" << p95(backward) << "cel <50 ms";
    state->expected.store(-1);
    window->close();
}

QTEST_MAIN(StepperEdgesTest)
#include "tst_stepper_edges.moc"
