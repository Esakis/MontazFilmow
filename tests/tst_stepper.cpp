#include "app/EditorController.h"
#include "media/VideoReader.h"
#include "preview/FrameStepper.h"

#include <QDir>
#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUrl>
#include <QUuid>

#include <cstddef>
#include <filesystem>
#include <vector>

using namespace montaz;

namespace {
QString fixture(const char *name)
{
    return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name));
}

int number(const AVFrame &frame)
{
    if (frame.format != AV_PIX_FMT_YUV420P || frame.width != 640 || frame.height != 360 || !frame.data[0]) return -1;
    int result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = 316; y < 325; ++y) {
            const auto *row = frame.data[0] + static_cast<std::ptrdiff_t>(y) * frame.linesize[0];
            for (int x = 32 + bit * 48; x < 41 + bit * 48; ++x) sum += row[x];
        }
        const int mean = sum / 81;
        if (mean > 180) result |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return result;
}

int number(const QImage &image)
{
    if (image.width() != 640 || image.height() != 360) return -1;
    int result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = 316; y < 325; ++y)
            for (int x = 32 + bit * 48; x < 41 + bit * 48; ++x)
                sum += qGray(image.pixel(x, y));
        const int mean = sum / 81;
        if (mean > 180) result |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return result;
}

struct Reference { qint64 pts; qint64 us; };

bool waitForImports(app::EditorController &controller)
{
    QElapsedTimer timer; timer.start();
    while (controller.importing() && timer.elapsed() < 30000) QTest::qWait(10);
    return !controller.importing();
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

class StepperTest : public QObject {
    Q_OBJECT
private slots:
    void queue();
    void sequential_data();
    void sequential();
    void filmMapping_data();
    void filmMapping();
    void windowAcceptance();
};

void StepperTest::queue()
{
    preview::FrameStepper stepper;
    stepper.reset(59);
    QVERIFY(!stepper.enqueue(0));
    for (int i = 0; i < 20; ++i) QVERIFY(stepper.enqueue(1));
    for (int i = 0; i < 20; ++i) QVERIFY(stepper.enqueue(-1));
    for (int i = 0; i < 40; ++i) {
        const auto target = stepper.nextTarget(149);
        QVERIFY(target.has_value());
        QCOMPARE(*target, qint64(i < 20 ? 60 + i : 78 - (i - 20)));
        QVERIFY(!stepper.nextTarget(149).has_value());
        stepper.confirm(*target);
    }
    QVERIFY(!stepper.busy());
    for (const qint64 boundary : {qint64(0), qint64(149)}) {
        stepper.reset(boundary);
        QVERIFY(stepper.enqueue(boundary == 0 ? -1 : 1));
        QVERIFY(!stepper.nextTarget(149).has_value());
        QVERIFY(!stepper.busy());
    }
    stepper.reset(500);
    for (int i = 0; i < 4096; ++i) QVERIFY(stepper.enqueue(i % 2 == 0 ? 1 : -1));
    QVERIFY(!stepper.enqueue(1));
    for (int i = 0; i < 4096; ++i) {
        const auto target = stepper.nextTarget(1000);
        QVERIFY(target.has_value());
        QCOMPARE(*target, qint64(i % 2 == 0 ? 501 : 500));
        stepper.confirm(*target);
    }
    QVERIFY(!stepper.busy());
    QVERIFY(!stepper.nextTarget(1000).has_value());
}

void StepperTest::filmMapping_data()
{
    QTest::addColumn<QString>("file");
    QTest::newRow("60fps") << QStringLiteral("t17-numbered-60.mp4");
    QTest::newRow("vfr") << QStringLiteral("t17-numbered-vfr.mp4");
}

void StepperTest::filmMapping()
{
    // Oczekiwaną klatkę wyznacza niezależny odczyt sekwencyjny PTS.
    QFETCH(QString, file);
    const QString path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(file);
    media::VideoReader reader;
    const auto opened = reader.open(std::filesystem::path(path.toStdWString()));
    QVERIFY2(bool(opened), opened.error.c_str());
    std::vector<Reference> refs;
    for (;;) {
        const auto read = reader.next();
        if (read.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(read.status == media::VideoReadStatus::Frame && read.frame && read.frame->image, read.error.c_str());
        QVERIFY(read.frame->presentationPts && read.frame->presentationUs);
        QCOMPARE(number(*read.frame->image), int(refs.size()) + 1);
        refs.push_back({*read.frame->presentationPts, *read.frame->presentationUs});
    }
    QCOMPARE(refs.size(), size_t(150));
    app::EditorController controller;
    controller.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(path)});
    QVERIFY(waitForImports(controller));
    auto *model = controller.sourceModel();
    QCOMPARE(model->rowCount(), 2);
    const auto id = [&](int row) { return model->data(model->index(row, 0), app::SourceModel::SourceIdRole).toString(); };
    QVERIFY(controller.appendSource(id(0)));
    const qint64 start = controller.timelineDurationUs();
    QCOMPARE(start, qint64(5000000));
    QVERIFY(controller.appendSource(id(1)));
    QCOMPARE(controller.project().profile.fpsNum, std::int64_t(30));
    QVERIFY(controller.requestPreview(start));
    QTRY_COMPARE_WITH_TIMEOUT(controller.projectFrameIndex(), qint64(150), 30000);
    for (int projectIndex = 150; projectIndex < 180; ++projectIndex) {
        if (projectIndex != 150) {
            QVERIFY(controller.stepFrame(1));
            QTRY_COMPARE_WITH_TIMEOUT(controller.projectFrameIndex(), qint64(projectIndex), 15000);
        }
        const qint64 localUs = (qint64(projectIndex) * 1000000 / 30) - start;
        size_t expected = 0;
        while (expected + 1 < refs.size() && refs[expected + 1].us <= localUs) ++expected;
        QCOMPARE(controller.sourceFrameIndex(), qint64(expected));
        QVERIFY(controller.sourcePts().isValid());
        QCOMPARE(controller.sourcePts().toLongLong(), refs[expected].pts);
        QCOMPARE(controller.sourceTimeUs().toLongLong(), refs[expected].us);
        QCOMPARE(number(controller.previewImage()), int(expected) + 1);
    }
}

void StepperTest::sequential_data()
{
    QTest::addColumn<QString>("file");
    QTest::newRow("30fps") << QStringLiteral("t17-numbered-30.mp4");
    QTest::newRow("60fps") << QStringLiteral("t17-numbered-60.mp4");
    QTest::newRow("vfr") << QStringLiteral("t17-numbered-vfr.mp4");
}

void StepperTest::sequential()
{
    QFETCH(QString, file);
    const QString path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(file);
    media::VideoReader reader;
    const auto opened = reader.open(std::filesystem::path(path.toStdWString()));
    QVERIFY2(bool(opened), opened.error.c_str());
    std::vector<Reference> refs;
    for (int i = 0; i < 150; ++i) {
        const auto read = reader.next();
        QVERIFY2(read.status == media::VideoReadStatus::Frame && read.frame && read.frame->image, read.error.c_str());
        QVERIFY(read.frame->presentationPts && read.frame->presentationUs);
        QCOMPARE(number(*read.frame->image), i + 1);
        refs.push_back({*read.frame->presentationPts, *read.frame->presentationUs});
    }
    QCOMPARE(reader.next().status, media::VideoReadStatus::EndOfStream);

    app::EditorController controller;
    controller.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(path)});
    QVERIFY2(waitForImports(controller), "Przekroczono czas importu");
    auto *model = controller.sourceModel();
    const int row = file == QLatin1String("t17-numbered-30.mp4") ? 0 : 1;
    QVERIFY(model->rowCount() > row);
    const auto firstId = model->data(model->index(0, 0), app::SourceModel::SourceIdRole).toString();
    const auto id = model->data(model->index(row, 0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(controller.appendSource(firstId));
    QCOMPARE(controller.project().profile.fpsNum, std::int64_t(30));
    QCOMPARE(controller.project().profile.fpsDen, std::int64_t(1));
    QVERIFY(controller.openSource(id));
    QVERIFY(controller.requestSourceFrame(59));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(59), 30000);

    auto check = [&](int index) {
        QCOMPARE(controller.sourceFrameIndex(), qint64(index));
        QVERIFY(controller.sourcePts().isValid());
        QCOMPARE(controller.sourcePts().toLongLong(), refs.at(static_cast<size_t>(index)).pts);
        QCOMPARE(controller.sourceTimeUs().toLongLong(), refs.at(static_cast<size_t>(index)).us);
        QCOMPARE(number(controller.previewImage()), index + 1);
    };
    check(59);
    QVERIFY(controller.stepFrame(1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(60), 15000);
    check(60);
    QVERIFY(controller.stepFrame(-1));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(59), 15000);
    check(59);
    for (int direction : {1, -1}) {
        for (int step = 1; step <= 20; ++step) {
            const int index = direction > 0 ? 59 + step : 79 - step;
            QVERIFY(controller.stepFrame(direction));
            QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(index), 15000);
            check(index);
        }
    }
    QVERIFY(controller.requestSourceFrame(0));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(0), 15000);
    check(0);
    static_cast<void>(controller.stepFrame(-1));
    QTest::qWait(250);
    check(0);
    for (int index = 1; index < 60; ++index) {
        QVERIFY(controller.stepFrame(1));
        QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(index), 15000);
        check(index);
    }
    QVERIFY(controller.requestSourceFrame(149));
    QTRY_COMPARE_WITH_TIMEOUT(controller.sourceFrameIndex(), qint64(149), 30000);
    check(149);
    static_cast<void>(controller.stepFrame(1));
    QTest::qWait(250);
    check(149);
}

void StepperTest::windowAcceptance()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<app::EditorController *>();
    QVERIFY(controller);
    controller->importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")),
                            QUrl::fromLocalFile(fixture("t17-numbered-60.mp4"))});
    QVERIFY(waitForImports(*controller));
    auto *model = controller->sourceModel();
    QCOMPARE(model->rowCount(), 2);
    const QString firstId = model->data(model->index(0, 0), app::SourceModel::SourceIdRole).toString();
    const QString secondId = model->data(model->index(1, 0), app::SourceModel::SourceIdRole).toString();
    const auto findRow = [&](const QString &id) -> QQuickItem * {
        QList<QQuickItem *> pending{window->contentItem()};
        while (!pending.isEmpty()) {
            auto *item = pending.takeLast();
            if (item->objectName() == QLatin1String("sourceRow")
                && item->property("sourceId").toString() == id && item->isVisible()) return item;
            pending.append(item->childItems());
        }
        return nullptr;
    };
    QTRY_VERIFY_WITH_TIMEOUT(findRow(firstId), 5000);
    const auto point = [](QQuickItem *item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    };
    const auto click = [&](QQuickItem *item) {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point(item));
    };
    QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, point(findRow(firstId)));
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), app::EditorController::Source, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    QCOMPARE(number(controller->previewImage()), 1);
    auto *forward = window->findChild<QQuickItem *>(QStringLiteral("stepForwardButton"));
    auto *back = window->findChild<QQuickItem *>(QStringLiteral("stepBackwardButton"));
    auto *sourceTab = window->findChild<QQuickItem *>(QStringLiteral("sourceTab"));
    auto *filmTab = window->findChild<QQuickItem *>(QStringLiteral("filmTab"));
    auto *fit = window->findChild<QQuickItem *>(QStringLiteral("fitButton"));
    auto *actual = window->findChild<QQuickItem *>(QStringLiteral("actualSizeButton"));
    auto *viewport = window->findChild<QQuickItem *>(QStringLiteral("previewViewport"));
    auto *previewItem = window->findChild<QQuickItem *>(QStringLiteral("previewItem"));
    auto *player = window->findChild<QQuickItem *>(QStringLiteral("player"));
    auto *counter = window->findChild<QQuickItem *>(QStringLiteral("previewFrameNumber"));
    auto *sourceLabel = window->findChild<QQuickItem *>(QStringLiteral("previewFrameSource"));
    auto *append = window->findChild<QQuickItem *>(QStringLiteral("appendButton"));
    auto *ruler = window->findChild<QQuickItem *>(QStringLiteral("timelineRuler"));
    QVERIFY(forward && back && sourceTab && filmTab && fit && actual && viewport && previewItem && player && counter && sourceLabel && append && ruler);
    click(forward);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(1), 15000);
    QCOMPARE(number(controller->previewImage()), 2);
    QVERIFY(counter->property("text").toString().contains(QStringLiteral("2")));
    QVERIFY(sourceLabel->property("text").toString().contains(QStringLiteral("t17-numbered-30")));
    QTest::keyClick(window, Qt::Key_Left);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 15000);
    QTest::keyClick(window, Qt::Key_Right);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(1), 15000);
    click(append);
    QTRY_VERIFY_WITH_TIMEOUT(controller->timelineDurationUs() > 0, 5000);
    QTest::keyClick(window, Qt::Key_Right);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(2), 15000);
    click(filmTab);
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), app::EditorController::Film, 5000);
    click(sourceTab);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(2), 15000);
    click(ruler);
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), app::EditorController::Film, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->projectFrameIndex() >= 0, 15000);
    const qint64 filmPosition = controller->projectFrameIndex();
    click(sourceTab);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(2), 15000);
    click(filmTab);
    QTRY_COMPARE_WITH_TIMEOUT(controller->projectFrameIndex(), filmPosition, 15000);
    click(sourceTab);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(2), 15000);
    click(actual);
    QTRY_VERIFY_WITH_TIMEOUT(player->property("nativeZoom").toBool(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(viewport->property("contentWidth").toReal() > viewport->width(), 5000);
    const qreal horizontalRange = viewport->property("contentWidth").toReal() - viewport->width();
    const qreal verticalRange = viewport->property("contentHeight").toReal() - viewport->height();
    auto *scrollScreen = viewport->parentItem(); QVERIFY(scrollScreen);
    QCOMPARE(scrollScreen->property("showHorizontal").toBool(), horizontalRange > 0.01);
    QCOMPARE(scrollScreen->property("showVertical").toBool(), verticalRange > 0.01);
    QVERIFY(scrollbarsMatch(scrollScreen, horizontalRange > 0.01, verticalRange > 0.01));
    QVERIFY(horizontalRange > 0 || verticalRange > 0);
    const bool horizontal = horizontalRange >= verticalRange;
    const char *axis = horizontal ? "contentX" : "contentY";
    const qreal beforePan = viewport->property(axis).toReal();
    const QPoint panStart = point(viewport);
    const QPoint panDelta = horizontal ? QPoint(70, 0) : QPoint(0, 70);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, panStart);
    QTest::mouseMove(window, panStart + panDelta, 100);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, panStart + panDelta);
    QTRY_VERIFY_WITH_TIMEOUT(viewport->property(axis).toReal() < beforePan, 5000);
    const QString output = QDir(QString::fromUtf8(STEPPER_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output));
    QTest::qWait(250);
    QImage shot = window->grabWindow();
    QVERIFY(!shot.isNull());
    const QRectF nativeRect = previewItem->property("nativeRect").toRectF();
    const qreal displayScale = player->property("displayScale").toReal();
    QVERIFY(displayScale > 0);
    QVERIFY(qAbs(nativeRect.width() * displayScale - 640.0) < 1.0);
    QVERIFY(qAbs(nativeRect.height() * displayScale - 360.0) < 1.0);
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("zrodlo-klatka-3-100-procent.png"))));
    for (qreal fraction : {0.23, 0.45, 0.72}) {
        const QPointF scene = viewport->mapToScene(QPointF(viewport->width() * fraction, viewport->height() * 0.25));
        const QPoint pixel(qRound(scene.x() * shot.width() / window->width()),
                           qRound(scene.y() * shot.height() / window->height()));
        const QPointF source = (previewItem->mapFromScene(scene) - nativeRect.topLeft()) * displayScale;
        QVERIFY(shot.rect().contains(pixel));
        const QColor actual = shot.pixelColor(pixel);
        bool matches = false;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
            const QPoint p(qRound(source.x()) + dx, qRound(source.y()) + dy);
            if (!controller->previewImage().rect().contains(p)) continue;
            const QColor expected = controller->previewImage().pixelColor(p);
            matches |= qAbs(actual.red() - expected.red()) < 35
                && qAbs(actual.green() - expected.green()) < 35
                && qAbs(actual.blue() - expected.blue()) < 35;
        }
        qInfo() << "100% pixel" << pixel << actual << "source" << source << "dpi" << displayScale;
        QVERIFY(matches);
    }
    // Ostre przejście żółty/niebieski w x=320: jeden piksel fizyczny
    // tolerancji położenia granicy, najwyżej jeden piksel mieszany.
    const QPointF edgeScene = previewItem->mapToScene(nativeRect.topLeft() + QPointF(320.0 / displayScale, 80.0 / displayScale));
    const QPoint edge(qRound(edgeScene.x() * shot.width() / window->width()),
                      qRound(edgeScene.y() * shot.height() / window->height()));
    const QRectF viewportRect(viewport->mapToScene(QPointF()), viewport->size());
    qInfo() << "R30 edge scene" << edgeScene << "viewport" << viewportRect << "nativeRect" << nativeRect;
    QVERIFY(viewportRect.contains(QRectF(edgeScene.x() - 4.0 / displayScale,
                                         edgeScene.y() - 1.0 / displayScale,
                                         8.0 / displayScale, 2.0 / displayScale)));
    const QColor left = controller->previewImage().pixelColor(316, 80);
    const QColor right = controller->previewImage().pixelColor(324, 80);
    QVERIFY(left.red() > 200 && left.green() > 200 && left.blue() < 60);
    QVERIFY(right.red() < 60 && right.green() < 60 && right.blue() > 200);
    int firstRight = 99, mixed = 0;
    for (int dx = -4; dx <= 4; ++dx) {
        const QPoint pixel = edge + QPoint(dx, 0);
        QVERIFY(shot.rect().contains(pixel));
        const QColor actual = shot.pixelColor(pixel);
        const auto distance = [&](const QColor &c) { return qMax(qAbs(actual.red() - c.red()), qMax(qAbs(actual.green() - c.green()), qAbs(actual.blue() - c.blue()))); };
        if (distance(right) < 35) firstRight = qMin(firstRight, dx);
        else if (distance(left) >= 35) ++mixed;
    }
    qInfo() << "R30 sharp edge firstRight/mixed" << firstRight << mixed << "left/right" << left << right;
    QVERIFY(firstRight >= -1 && firstRight <= 1);
    QVERIFY(mixed <= 1);
    click(fit);
    QTRY_VERIFY_WITH_TIMEOUT(!player->property("nativeZoom").toBool(), 5000);
    auto *screen = viewport->parentItem(); QVERIFY(screen);
    QTRY_VERIFY_WITH_TIMEOUT(!screen->property("showHorizontal").toBool() && !screen->property("showVertical").toBool(), 5000);
    QVERIFY(scrollbarsMatch(screen, false, false));
    QTest::qWait(100);
    shot = window->grabWindow();
    QVERIFY(!shot.isNull());
    const qreal scale = qMin(previewItem->width() / 640.0, previewItem->height() / 360.0);
    QVERIFY(scale > 0);
    int displayedNumber = 0;
    for (int bit = 0; bit < 8; ++bit) {
        const QPointF local((previewItem->width() - 640 * scale) / 2 + (36 + bit * 48) * scale,
                            (previewItem->height() - 360 * scale) / 2 + 320 * scale);
        const QPointF scene = previewItem->mapToScene(local);
        const QPoint pixel(qRound(scene.x() * shot.width() / window->width()),
                           qRound(scene.y() * shot.height() / window->height()));
        QVERIFY(shot.rect().contains(pixel));
        const int gray = qGray(shot.pixel(pixel));
        QVERIFY(gray < 70 || gray > 180);
        if (gray > 180) displayedNumber |= 1 << bit;
    }
    QCOMPARE(displayedNumber, 3);
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("zrodlo-klatka-3-dopasuj.png"))));
    qInfo().noquote() << "Zrzuty okna:" << output;
    QTRY_VERIFY_WITH_TIMEOUT(findRow(secondId), 5000);
    QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, point(findRow(secondId)));
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewSourceId(), secondId, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 30000);
    QCOMPARE(number(controller->previewImage()), 1);
    QVERIFY(sourceLabel->property("text").toString().contains(QStringLiteral("t17-numbered-60")));
    QVERIFY(controller->appendSource(secondId));
    click(filmTab);
    QVERIFY(controller->requestPreview(5000000));
    QTRY_COMPARE_WITH_TIMEOUT(controller->projectFrameIndex(), qint64(150), 30000);
    QCOMPARE(controller->sourceFrameIndex(), qint64(0));
    QCOMPARE(number(controller->previewImage()), 1);
    QVERIFY(controller->frameSourceName().contains(QStringLiteral("t17-numbered-60")));
    QTest::qWait(250);
    shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("film-60fps-projekt-30fps.png"))));
    click(sourceTab);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(0), 15000);
    QVERIFY(controller->requestSourceFrame(30));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(30), 15000);
    std::vector<qint64> presented;
    const auto connection = connect(controller, &app::EditorController::previewFrameChanged, controller, [&] {
        if (controller->sourceFrameIndex() >= 0) presented.push_back(controller->sourceFrameIndex());
    });
    const std::vector<int> directions{1, 1, -1, 1, -1, -1, 1, 1, 1, -1};
    for (const int direction : directions) QVERIFY(controller->stepFrame(direction));
    QTRY_VERIFY_WITH_TIMEOUT(presented.size() >= directions.size(), 30000);
    qint64 expected = 30;
    for (size_t i = 0; i < directions.size(); ++i) {
        expected += directions[i];
        QCOMPARE(presented[i], expected);
    }
    disconnect(connection);
    QCOMPARE(number(controller->previewImage()), int(expected) + 1);
    auto *play = window->findChild<QQuickItem *>(QStringLiteral("playPauseButton"));
    QVERIFY(play);
    click(play);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    const qint64 lastConfirmed = controller->sourceFrameIndex();
    QTest::keyClick(window, Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading(), 15000);
    const qint64 stopped = controller->sourceFrameIndex();
    QCOMPARE(stopped, lastConfirmed + 1);
    QCOMPARE(number(controller->previewImage()), int(stopped) + 1);
    std::vector<qint64> resumed;
    const auto resumeConnection = connect(controller, &app::EditorController::previewFrameChanged, controller, [&] {
        if (controller->sourceFrameIndex() >= 0) resumed.push_back(controller->sourceFrameIndex());
    });
    click(play);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceFrameIndex() > stopped, 15000);
    click(play);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);
    disconnect(resumeConnection);
    QVERIFY(!resumed.empty());
    for (qint64 index : resumed) QVERIFY(index >= stopped);
    window->close();
}

QTEST_MAIN(StepperTest)
#include "tst_stepper.moc"
