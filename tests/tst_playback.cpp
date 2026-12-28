#include "app/EditorController.h"
#include "core/Time.h"
#include "preview/PlaybackClock.h"
#include "preview/PreviewItem.h"

#include <QDir>
#include <QElapsedTimer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQmlApplicationEngine>
#include <QSignalSpy>
#include <QTest>
#include <QUuid>

#include <chrono>
#include <algorithm>
#include <functional>

using namespace montaz;
using app::EditorController;
using app::SourceModel;
using preview::PlaybackClock;
using namespace std::chrono_literals;

namespace {
QString fixture(const char *name)
{
    return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name));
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

QColor center(const QImage &image)
{
    return image.isNull() ? QColor() : image.pixelColor(image.width() / 2, image.height() / 2);
}
bool red(const QColor &c) { return c.isValid() && c.alpha() == 255 && c.red() > 180 && c.green() < 65 && c.blue() < 65; }
bool blue(const QColor &c) { return c.isValid() && c.alpha() == 255 && c.blue() > 180 && c.green() < 65 && c.red() < 65; }

QString timecode(qint64 us)
{
    const qint64 s = us / 1000000;
    return QStringLiteral("%1:%2:%3.%4").arg(s / 3600, 2, 10, QLatin1Char('0'))
        .arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'))
        .arg(us % 1000000, 6, 10, QLatin1Char('0'));
}

QColor windowPixel(QQuickWindow *window, QQuickItem *item, const QImage &shot)
{
    const QPointF point = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
    const QPoint pixel(qRound(point.x() * shot.width() / window->width()),
                       qRound(point.y() * shot.height() / window->height()));
    return shot.rect().contains(pixel) ? shot.pixelColor(pixel) : QColor();
}

QString outputDirectory()
{
    return QDir(QString::fromUtf8(PLAYBACK_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
}

QQuickItem *findVisual(QQuickItem *root, const std::function<bool(QQuickItem *)> &matches)
{
    if (!root) return nullptr;
    if (matches(root)) return root;
    for (auto *child : root->childItems())
        if (auto *found = findVisual(child, matches)) return found;
    return nullptr;
}
}

class PlaybackTest : public QObject {
    Q_OBJECT
private slots:
    void clockArithmetic();
    void controlledPlayback();
    void immediatePlayAfterManualSeek();
    void windowAcceptance();
    void windowMotionAndButtons();
    void realtimePlayback();
};

void PlaybackTest::clockArithmetic()
{
    const core::Rate fps30(30, 1), fractional(30000, 1001);
    QCOMPARE(PlaybackClock::frameIndexAt(33332, fps30), qint64(0));
    QCOMPARE(PlaybackClock::frameIndexAt(33333, fps30), qint64(1));
    QCOMPARE(PlaybackClock::frameIndexAt(33365, fractional), qint64(0));
    QCOMPARE(PlaybackClock::frameIndexAt(33366, fractional), qint64(1));
    for (const auto fps : {fps30, fractional}) {
        for (qint64 i = 1; i < 300; ++i) {
            const auto start = core::frameStartUs(i, fps);
            QCOMPARE(PlaybackClock::frameIndexAt(start, fps), i);
            QCOMPARE(PlaybackClock::frameIndexAt(start - 1, fps), i - 1);
        }
    }
    const PlaybackClock::TimePoint zero{};
    const PlaybackClock clock(fps30, 10000000, 0, zero);
    QCOMPARE(clock.lastFrameIndex(), qint64(299));
    auto position = clock.positionAt(zero + 5s);
    QCOMPARE(position.frameIndex, qint64(150));
    QCOMPARE(position.frameTimeUs, qint64(5000000));
    QVERIFY(!position.atEnd);
    position = clock.positionAt(zero + 10s);
    QCOMPARE(position.frameIndex, qint64(299));
    QCOMPARE(position.frameTimeUs, qint64(9966666));
    QVERIFY(position.atEnd);
    position = clock.positionAt(zero + 30s);
    QCOMPARE(position.frameIndex, qint64(299));
    QVERIFY(position.atEnd);
}

void PlaybackTest::immediatePlayAfterManualSeek()
{
    EditorController controller;
    QVERIFY(importAB(&controller));
    QVERIFY(controller.requestPreview(0));
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(0), 15000);
    QVERIFY(red(center(controller.previewImage())));
    QVERIFY(controller.requestPreview(6000000));
    // No event processing between the user's seek and Play.
    const PlaybackClock::TimePoint start{};
    QVERIFY(controller.playAt(start));
    controller.advancePlayback(start + 1s);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(7000000), 15000);
    QVERIFY2(controller.previewError().isEmpty(), qPrintable(controller.previewError()));
    QVERIFY(blue(center(controller.previewImage())));
    QVERIFY(controller.cursorTimeUs() >= 6000000);
    controller.pause();
}

void PlaybackTest::controlledPlayback()
{
    EditorController controller;
    QVERIFY2(importAB(&controller), "Nie udało się dodać A+B");
    QVERIFY(controller.requestPreview(0));
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(0), 15000);
    const PlaybackClock::TimePoint start{};
    QVERIFY(controller.playAt(start));
    controller.advancePlayback(start + 2s);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(2000000), 15000);
    QVERIFY(red(center(controller.previewImage())));
    controller.pause();
    QVERIFY(!controller.playing());
    controller.advancePlayback(start + 20s);
    QTest::qWait(250);
    QCOMPARE(controller.frameTimeUs(), qint64(2000000));
    QVERIFY(red(center(controller.previewImage())));
    const PlaybackClock::TimePoint resume = start + 30s;
    QVERIFY(controller.playAt(resume));
    controller.advancePlayback(resume + 2966666us);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(4966666), 15000);
    QVERIFY(red(center(controller.previewImage())));
    controller.advancePlayback(resume + 3s);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(5000000), 15000);
    QVERIFY(blue(center(controller.previewImage())));
    controller.advancePlayback(resume + 8s);
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(9966666), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.playing(), 15000);
    QVERIFY(blue(center(controller.previewImage())));
    controller.advancePlayback(resume + 30s);
    QTest::qWait(250);
    QCOMPARE(controller.frameTimeUs(), qint64(9966666));
    QVERIFY(!controller.playing());
}

void PlaybackTest::windowAcceptance()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
    QVERIFY2(importAB(controller), "Nie udało się dodać A+B");
    QVERIFY(controller->selectClip(QString()));
    QVERIFY(controller->selectedClipId().isEmpty());
    auto *view = window->findChild<preview::PreviewItem *>();
    auto *ruler = window->findChild<QQuickItem *>(QStringLiteral("timelineRuler"));
    auto *viewport = window->findChild<QQuickItem *>(QStringLiteral("timelineViewport"));
    auto *timeline = window->findChild<QQuickItem *>(QStringLiteral("timeline"));
    auto *label = window->findChild<QQuickItem *>(QStringLiteral("previewTimecode"));
    QVERIFY(view && ruler && viewport && timeline && label);
    const QString output = outputDirectory(); QVERIFY(QDir().mkpath(output));
    qInfo().noquote() << "Zrzuty okna:" << output;
    const qreal pps = timeline->property("pixelsPerSecond").toReal(); QVERIFY(pps > 0);
    const QPoint point = ruler->mapToScene(QPointF(2 * pps - viewport->property("contentX").toReal(), ruler->height() / 2)).toPoint();
    QVERIFY(QRect(QPoint(), window->size()).contains(point));
    const quint64 before = controller->requestGeneration();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    QTRY_VERIFY_WITH_TIMEOUT(controller->requestGeneration() > before, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameGeneration(), controller->requestGeneration(), 15000);
    QVERIFY(qAbs(controller->frameTimeUs() - qint64(2000000)) < qint64(30000));
    QVERIFY(red(center(view->image())));
    QCOMPARE(label->property("text").toString(), timecode(controller->frameTimeUs()));
    QVERIFY(controller->selectedClipId().isEmpty());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);

    const auto &clips = controller->project().clips;
    const auto firstVideo = std::find_if(clips.begin(), clips.end(), [](const core::Clip &item) {
        return item.track == core::TrackKind::Video && item.startUs == 0;
    });
    QVERIFY(firstVideo != clips.end());
    const QString firstId = QString::fromStdString(firstVideo->id);
    auto *clip = findVisual(window->contentItem(), [&](QQuickItem *item) {
        return item->objectName() == QStringLiteral("timelineClip") && item->isVisible()
            && item->property("clipId").toString() == firstId;
    });
    QVERIFY(clip);
    const QPoint clipPoint = clip->mapToScene(QPointF(clip->width() / 2, clip->height() / 2)).toPoint();
    QVERIFY(QRect(QPoint(), window->size()).contains(clipPoint));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, clipPoint);
    QTRY_COMPARE_WITH_TIMEOUT(controller->selectedClipId(), firstId, 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);
    QTest::qWait(300);
    const qint64 paused = controller->frameTimeUs();
    QTest::qWait(300);
    QCOMPARE(controller->frameTimeUs(), paused);
    const QImage pauseShot = window->grabWindow(); QVERIFY(!pauseShot.isNull());
    QVERIFY(red(windowPixel(window, view, pauseShot)));
    QVERIFY(pauseShot.save(QDir(output).filePath(QStringLiteral("pauza.png"))));
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);

    auto *stepForward = window->findChild<QQuickItem *>(QStringLiteral("stepForwardButton"));
    auto *stepBackward = window->findChild<QQuickItem *>(QStringLiteral("stepBackwardButton"));
    QVERIFY(stepForward && stepBackward && stepForward->isVisible() && stepBackward->isVisible());
    const auto buttonPoint = [](QQuickItem *item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    };
    const qint64 beforeStep = controller->frameTimeUs();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, buttonPoint(stepForward));
    QTRY_VERIFY_WITH_TIMEOUT(controller->frameTimeUs() > beforeStep, 15000);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, buttonPoint(stepBackward));
    QTRY_VERIFY_WITH_TIMEOUT(controller->frameTimeUs() <= beforeStep, 15000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);

    QVERIFY(controller->requestPreview(4966666));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(4966666), 15000);
    QVERIFY(red(center(view->image())));
    QTest::keyClick(window, Qt::Key_Right);
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(5000000), 15000);
    QVERIFY(blue(center(view->image())));
    QTRY_COMPARE_WITH_TIMEOUT(label->property("text").toString(), timecode(5000000), 5000);
    QTest::qWait(200);
    const QImage cutShot = window->grabWindow(); QVERIFY(!cutShot.isNull());
    QVERIFY(blue(windowPixel(window, view, cutShot)));
    QVERIFY(cutShot.save(QDir(output).filePath(QStringLiteral("po-cieciu.png"))));
    QTest::keyClick(window, Qt::Key_Left);
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(4966666), 15000);
    QVERIFY(red(center(view->image())));
    QTRY_COMPARE_WITH_TIMEOUT(label->property("text").toString(), timecode(4966666), 5000);

    QVERIFY(controller->requestPreview(9966666));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(9966666), 15000);
    QTest::keyClick(window, Qt::Key_Right);
    QTest::qWait(300);
    QCOMPARE(controller->frameTimeUs(), qint64(9966666));
    QVERIFY(!controller->playing()); QVERIFY(blue(center(view->image())));
    // Odtwarzanie rozpoczyna się klatkę przed końcem, żeby wykluczyć samo
    // pozostawienie nieruchomego kursora jako dowód zatrzymania.
    QVERIFY(controller->requestPreview(9933333));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(9933333), 15000);
    QSignalSpy playingChanges(controller, &EditorController::playingChanged);
    QVERIFY(playingChanges.isValid());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(playingChanges.count() >= 2 && !controller->playing(), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(9966666), 15000);
    QVERIFY(blue(center(view->image())));
    QTest::qWait(300);
    QCOMPARE(controller->frameTimeUs(), qint64(9966666));
    window->close();
}

void PlaybackTest::windowMotionAndButtons()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>();
    auto *view = window->findChild<preview::PreviewItem *>();
    QVERIFY(controller && view);
    controller->importUrls({QUrl::fromLocalFile(fixture("seek-cfr.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(), 30000);
    auto *model = controller->sourceModel(); QCOMPARE(model->rowCount(), 1);
    QCOMPARE(model->data(model->index(0, 0), SourceModel::StatusRole).toInt(), int(SourceModel::Ready));
    QVERIFY(controller->appendSource(model->data(model->index(0, 0), SourceModel::SourceIdRole).toString()));
    QVERIFY(controller->requestPreview(1000000));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(1000000), 15000);
    const QImage before = view->image(); QVERIFY(!before.isNull());
    auto *button = window->findChild<QQuickItem *>(QStringLiteral("playPauseButton"));
    QVERIFY2(button && button->isVisible() && button->isEnabled(), "Brak widocznego przycisku Odtwórz/Pauza");
    QVERIFY(button->property("text").toString().contains(QStringLiteral("Odtwórz"), Qt::CaseInsensitive));
    const QPoint point = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->frameTimeUs() >= 1300000, 15000);
    QVERIFY2(controller->previewError().isEmpty(), qPrintable(controller->previewError()));
    QVERIFY(!view->image().isNull()); QVERIFY(view->image() != before);
    QVERIFY(button->property("text").toString().contains(QStringLiteral("Pauza"), Qt::CaseInsensitive));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 5000);
    QTest::qWait(250);
    const qint64 paused = controller->frameTimeUs();
    const QImage pausedImage = view->image(); QVERIFY(!pausedImage.isNull());
    QTest::qWait(400);
    QCOMPARE(controller->frameTimeUs(), paused); QCOMPARE(view->image(), pausedImage);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->frameTimeUs() >= paused + 300000, 15000);
    QVERIFY2(controller->previewError().isEmpty(), qPrintable(controller->previewError()));
    QVERIFY(view->image() != pausedImage);
    qInfo() << "Ruchomy obraz: przed=" << 1000000 << "pauza=" << paused << "po wznowieniu=" << controller->frameTimeUs();
    controller->pause(); window->close();
}

// Uruchamiany osobno, poza domyślnym CTest: tst_playback realtimePlayback -o -,txt
void PlaybackTest::realtimePlayback()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
    auto *view = window->findChild<preview::PreviewItem *>(); QVERIFY(view);
    QVERIFY(importAB(controller));
    QVERIFY(controller->requestPreview(0));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(0), 15000);
    QElapsedTimer elapsed; elapsed.start();
    bool sawRed = red(center(view->image())), sawBlue = false;
    int displayed = 0, redFrames = 0, blueFrames = 0;
    qint64 last = -1;
    QVERIFY(controller->play());
    while (elapsed.elapsed() < 20000 && controller->playing()) {
        QTest::qWait(10);
        if (controller->frameTimeUs() != last) {
            QVERIFY2(controller->frameTimeUs() >= last, "Czas wyświetlanej klatki cofnął się podczas odtwarzania");
            last = controller->frameTimeUs();
            const QColor c = center(view->image());
            sawRed = sawRed || red(c); sawBlue = sawBlue || blue(c);
            ++displayed; if (red(c)) ++redFrames; if (blue(c)) ++blueFrames;
            QVERIFY2(controller->previewError().isEmpty(), qPrintable(controller->previewError()));
            qInfo() << "ms=" << elapsed.elapsed() << "klatka us=" << last << "RGB=" << c;
        }
    }
    QVERIFY2(!controller->playing(), "Odtwarzanie nie zatrzymało się w 20 s");
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(9966666), 15000);
    QVERIFY(sawRed); QVERIFY(sawBlue); QVERIFY(blue(center(view->image())));
    QVERIFY(redFrames >= 3 && blueFrames >= 3);
    qInfo() << "Odtwarzanie A+B: czas ms=" << elapsed.elapsed() << "wyświetlone klatki=" << displayed
            << "czerwone=" << redFrames << "niebieskie=" << blueFrames << "ostatnia us=" << last;
    QTest::qWait(500);
    QCOMPARE(controller->frameTimeUs(), qint64(9966666));
    QVERIFY(!controller->playing());
    window->close();
}

QTEST_MAIN(PlaybackTest)
#include "tst_playback.moc"
