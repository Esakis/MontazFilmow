#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "cache/CacheStore.h"
#include "preview/TimelineMedia.h"
#include "preview/PreviewItem.h"
#include <QDir>
#include <QFile>
#include <cmath>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScreen>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>

using namespace montaz;
namespace {
QString testDir()
{
    const auto dir = QDir(QString::fromUtf8(LAYOUT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(dir)) qFatal("Cannot create isolated test directory");
    return dir;
}
QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *found = visibleItem(child, name)) return found;
    return nullptr;
}
bool click(QQuickWindow *window, QQuickItem *item)
{
    if (!item || !item->isEnabled() || !item->isVisible()) return false;
    const auto p = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    if (!QRect(QPoint(), window->size()).contains(p)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, p);
    return true;
}
bool drag(QQuickWindow *window, QQuickItem *item, const QPoint &delta)
{
    if (!item || !item->isEnabled() || !item->isVisible()) return false;
    const auto start = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    const auto end = start + delta;
    if (!QRect(QPoint(), window->size()).contains(start) || !QRect(QPoint(), window->size()).contains(end)) return false;
    QTest::mouseMove(window, start); QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
    for (int step = 1; step <= 8; ++step) QTest::mouseMove(window, start + delta * step / 8, 15);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
    return true;
}
QPointF center(QQuickItem *item) { return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)); }
}

class LayoutTest : public QObject {
    Q_OBJECT
private slots:
    void splittersAndPersistence();
    void fullscreenPlayback();
    void toolbarTransitions();
};

void LayoutTest::splittersAndPersistence()
{
    QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop"), QRegularExpression::CaseInsensitiveOption));
    const auto dir = testDir();
    QPointF savedLibrary, savedProperties, savedTimeline;
    QSize savedWindow; int savedTimelineSize = 0;
    {
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{QStringLiteral("layoutTestDirectory"), QUrl::fromLocalFile(dir)}});
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
        window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
        auto *editor = window->findChild<app::EditorController *>(); QVERIFY(editor);
        cache::CacheStore::Options cache; cache.directory = QDir(dir).filePath("cache"); cache.limitBytes = 500000000;
        editor->timelineMedia()->configureDiskCache(cache, false);
        const auto own = QDir(dir).filePath("A.mp4");
        QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"), own));
        editor->importUrls({QUrl::fromLocalFile(own)}); QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
        QCOMPARE(editor->sourceModel()->rowCount(), 1);
        const auto id = editor->sourceModel()->data(editor->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
        QVERIFY(editor->appendSource(id)); editor->showFilm(); QVERIFY(editor->requestPreview(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameGeneration() == editor->requestGeneration(), 30000);
        auto item = [&](const char *name) { return visibleItem(window->contentItem(), QString::fromLatin1(name)); };
        auto *library = item("librarySplitter"), *properties = item("propertiesSplitter"), *timeline = item("timelineSplitter");
        auto *reset = item("resetLayoutButton"); QVERIFY(library && properties && timeline && reset);
        const auto initialLibrary = center(library), initialProperties = center(properties), initialTimeline = center(timeline);
        QVERIFY(drag(window, library, QPoint(50, 0))); QTRY_VERIFY(std::abs(center(library).x() - initialLibrary.x()) >= 10);
        QVERIFY(drag(window, properties, QPoint(-35, 0))); QTRY_VERIFY(std::abs(center(properties).x() - initialProperties.x()) >= 10);
        QVERIFY(drag(window, timeline, QPoint(0, -35))); QTRY_VERIFY(std::abs(center(timeline).y() - initialTimeline.y()) >= 10);
        const auto beforeCancel = center(library);
        const auto dragStart = beforeCancel.toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, dragStart);
        QTest::mouseMove(window, dragStart + QPoint(-20, 0), 30);
        QTest::keyClick(window, Qt::Key_F11);
        QVERIFY(!window->property("previewFullscreen").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, dragStart + QPoint(-20, 0));
        QTRY_VERIFY(std::abs(center(library).x() - beforeCancel.x()) < 2);
        const auto screenshot = QDir(dir).filePath(QStringLiteral("R28-layout-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(screenshot)); qInfo().noquote() << "R28 layout screenshot:" << screenshot;
        QVERIFY(click(window, reset));
        QTRY_VERIFY(std::abs(center(library).x() - initialLibrary.x()) < 2);
        QTRY_VERIFY(std::abs(center(properties).x() - initialProperties.x()) < 2);
        QTRY_VERIFY(std::abs(center(timeline).y() - initialTimeline.y()) < 2);
        library->forceActiveFocus(); const auto beforeKey = center(library);
        QTest::keyClick(window, Qt::Key_Right); QTRY_VERIFY(std::abs(center(library).x() - beforeKey.x()) >= 1);
        for (auto *splitter : {library, properties, timeline}) {
            splitter->forceActiveFocus();
            const bool vertical = splitter->property("vertical").toBool();
            const int direction = splitter->property("direction").toInt();
            const auto key = vertical ? (direction > 0 ? Qt::Key_Up : Qt::Key_Down)
                                      : (direction > 0 ? Qt::Key_Left : Qt::Key_Right);
            for (int step = 0; step < 60; ++step) QTest::keyClick(window, key);
            QCOMPARE(splitter->property("currentSize").toInt(), splitter->property("minimumSize").toInt());
            QVERIFY(splitter->property("currentSize").toInt() > 0);
        }
        for (auto *splitter : {library, properties, timeline}) {
            splitter->forceActiveFocus();
            const bool vertical = splitter->property("vertical").toBool();
            const int direction = splitter->property("direction").toInt();
            const auto key = vertical ? (direction > 0 ? Qt::Key_Down : Qt::Key_Up)
                                      : (direction > 0 ? Qt::Key_Right : Qt::Key_Left);
            for (int step = 0; step < 60; ++step) QTest::keyClick(window, key);
            QCOMPARE(splitter->property("currentSize").toInt(), splitter->property("maximumSize").toInt());
        }
        const auto extremeShot = QDir(dir).filePath(QStringLiteral("R28-extreme-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(extremeShot));
        qInfo().noquote() << "R28 extreme layout screenshot:" << extremeShot;
        qInfo() << "R28 extreme sizes" << library->property("currentSize") << properties->property("currentSize")
                << timeline->property("currentSize") << "preview width" << center(properties).x() - center(library).x() - 12;
        QVERIFY(center(properties).x() - center(library).x() - 12 >= 443);
        auto *player = item("player"); auto *libraryContent = item("library");
        QVERIFY(player && libraryContent);
        const auto bounds = [](QQuickItem *control) { return control->mapRectToScene(control->boundingRect()); };
        const auto checkContained = [&](QQuickItem *parent, const char *name) {
            auto *control = item(name);
            QVERIFY2(control, name);
            qInfo() << "R28 bounds" << name << bounds(control) << "container" << bounds(parent);
            QVERIFY2(bounds(parent).adjusted(-1, -1, 1, 1).contains(bounds(control)), name);
        };
        for (const auto *name : {"sourceTab", "actualSizeButton", "stepBackwardButton", "previewQualityStatus", "previewGpuButton"})
            checkContained(player, name);
        QVERIFY(editor->openSource(id)); editor->showSource(); QVERIFY(editor->requestSourceFrame(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameGeneration() == editor->requestGeneration(), 30000);
        QCOMPARE(editor->previewMode(), app::EditorController::Source);
        const auto sourceShot = QDir(dir).filePath(QStringLiteral("R28-extreme-source-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(sourceShot));
        qInfo().noquote() << "R28 extreme source screenshot:" << sourceShot;
        for (const auto *name : {"sourceTab", "actualSizeButton", "stepBackwardButton", "previewQualityStatus", "previewGpuButton"})
            checkContained(player, name);
        library->forceActiveFocus();
        for (int step = 0; step < 60; ++step) QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(library->property("currentSize").toInt(), library->property("minimumSize").toInt());
        const auto libraryShot = QDir(dir).filePath(QStringLiteral("R28-library-min-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(libraryShot));
        qInfo().noquote() << "R28 minimum library screenshot:" << libraryShot;
        for (const auto *name : {"importButton", "appendButton", "addVideoLayerButton"})
            checkContained(libraryContent, name);
        QVERIFY(click(window, reset));
        window->resize(1300, 800); QTest::qWait(250);
        QVERIFY(drag(window, library, QPoint(35, 0)));
        QVERIFY(drag(window, properties, QPoint(-35, 0)));
        QVERIFY(drag(window, timeline, QPoint(0, -30)));
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(center(timeline).y() - (window->height() - timeline->property("currentSize").toInt() - 16)) < 2, 5000);
        savedLibrary = center(library); savedProperties = center(properties); savedTimeline = center(timeline);
        savedWindow = window->size(); savedTimelineSize = timeline->property("currentSize").toInt();
        qInfo() << "R28 before reopen window/axis" << savedWindow << savedTimeline << savedTimelineSize;
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(QDir(dir).filePath("ui-layout.json")), 5000);
        QTest::qWait(500);
        window->close();
    }
    {
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{QStringLiteral("layoutTestDirectory"), QUrl::fromLocalFile(dir)}});
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
        window->resize(1300, 800); QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
        auto item = [&](const char *name) { return visibleItem(window->contentItem(), QString::fromLatin1(name)); };
        auto *library = item("librarySplitter"), *properties = item("propertiesSplitter"), *timeline = item("timelineSplitter");
        QVERIFY(library && properties && timeline);
        QTRY_VERIFY(std::abs(center(library).x() - savedLibrary.x()) < 3);
        QTRY_VERIFY(std::abs(center(properties).x() - savedProperties.x()) < 3);
        qInfo() << "R28 after reopen window/axis" << window->size() << center(timeline) << timeline->property("currentSize");
        QCOMPARE(window->size(), savedWindow);
        QCOMPARE(timeline->property("currentSize").toInt(), savedTimelineSize);
        QTRY_VERIFY(std::abs(center(timeline).y() - savedTimeline.y()) < 3);
        QVERIFY(click(window, item("resetLayoutButton")));
        window->close();
    }
    qInfo().noquote() << "R28 layout evidence:" << dir;
}

void LayoutTest::fullscreenPlayback()
{
    QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop"), QRegularExpression::CaseInsensitiveOption));
    const auto dir = testDir();
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
    auto *editor = window->findChild<app::EditorController *>(); QVERIFY(editor);
    cache::CacheStore::Options cache; cache.directory = QDir(dir).filePath("cache"); cache.limitBytes = 500000000;
    editor->timelineMedia()->configureDiskCache(cache, false);
    const auto own = QDir(dir).filePath("A.mp4"); QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"), own));
    editor->importUrls({QUrl::fromLocalFile(own)}); QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QCOMPARE(editor->sourceModel()->rowCount(), 1);
    const auto id = editor->sourceModel()->data(editor->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor->appendSource(id)); editor->showFilm(); QVERIFY(editor->requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameGeneration() == editor->requestGeneration(), 30000);
    auto *preview = window->findChild<preview::PreviewItem *>(QStringLiteral("previewItem")); QVERIFY(preview);
    if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1) {
        QTRY_VERIFY_WITH_TIMEOUT(preview->gpuDiagnostics().device.decoder != gpu::Support::Unchecked, 30000);
        QVERIFY2(preview->gpuDiagnostics().hardwareEligible, qPrintable(preview->gpuDiagnostics().reason));
    }
    auto *settingsButton = visibleItem(window->contentItem(), QStringLiteral("projectSettingsButton"));
    QVERIFY(click(window, settingsButton));
    auto *settings = window->findChild<QObject *>(QStringLiteral("projectSettings")); QVERIFY(settings);
    QTRY_VERIFY(settings->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_F11);
    QVERIFY(!window->property("previewFullscreen").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!settings->property("visible").toBool());
    QVERIFY(editor->play()); QTRY_VERIFY_WITH_TIMEOUT(editor->playing(), 5000);
    if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1)
        QTRY_VERIFY_WITH_TIMEOUT(preview->surfaceCounters().presentedSurfaces >= 2, 30000);
    const auto before = editor->frameTimeUs();
    const auto originalGeometry = window->geometry();
    QTest::keyClick(window, Qt::Key_F11);
    QTRY_VERIFY_WITH_TIMEOUT(window->property("previewFullscreen").toBool(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(editor->frameTimeUs() > before, 10000);
    if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1) {
        const auto surfaces = preview->surfaceCounters().presentedSurfaces;
        QTRY_VERIFY_WITH_TIMEOUT(preview->surfaceCounters().presentedSurfaces > surfaces, 10000);
    }
    const auto screenshot = QDir(dir).filePath(QStringLiteral("R28-fullscreen-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    const QImage fullscreenImage = window->grabWindow();
    QVERIFY(fullscreenImage.save(screenshot)); qInfo().noquote() << "R28 fullscreen screenshot:" << screenshot;
    const auto middle = fullscreenImage.pixelColor(fullscreenImage.width() / 2, fullscreenImage.height() / 2);
    qInfo() << "R28 fullscreen center pixel:" << middle;
    QVERIFY(middle.red() > 180 && middle.green() < 80 && middle.blue() < 80);
    editor->pause();
    QTest::keyClick(window, Qt::Key_End);
    QTRY_VERIFY_WITH_TIMEOUT(editor->frameTimeUs() >= 4900000, 10000);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_VERIFY_WITH_TIMEOUT(editor->frameTimeUs() == 0, 10000);
    QTest::keyClick(window, Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(editor->frameTimeUs() > 0, 10000);
    QTest::keyClick(window, Qt::Key_Escape); QTRY_VERIFY(!window->property("previewFullscreen").toBool());
    QTRY_COMPARE(window->geometry(), originalGeometry);
    editor->pause(); QVERIFY(editor->openSource(id)); editor->showSource(); QVERIFY(editor->requestSourceFrame(0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameGeneration() == editor->requestGeneration(), 30000);
    QCOMPARE(editor->previewMode(), app::EditorController::Source);
    auto *full = visibleItem(window->contentItem(), QStringLiteral("fullscreenPreviewButton"));
    QVERIFY(editor->play()); QTRY_VERIFY_WITH_TIMEOUT(editor->playing(), 5000);
    const auto sourceBefore = editor->sourceFrameIndex();
    QVERIFY(click(window, full)); QTRY_VERIFY(window->property("previewFullscreen").toBool());
    QCOMPARE(editor->previewMode(), app::EditorController::Source);
    QTRY_VERIFY_WITH_TIMEOUT(editor->sourceFrameIndex() > sourceBefore, 10000);
    editor->pause();
    QTest::keyClick(window, Qt::Key_End);
    QTRY_VERIFY_WITH_TIMEOUT(editor->sourceFrameIndex() >= 145, 10000);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_COMPARE_WITH_TIMEOUT(editor->sourceFrameIndex(), qint64(0), 10000);
    QTest::mouseMove(window, QPoint(100, 100));
    QTRY_VERIFY_WITH_TIMEOUT(visibleItem(window->contentItem(), QStringLiteral("exitFullscreenButton")) != nullptr, 5000);
    auto *exit = visibleItem(window->contentItem(), QStringLiteral("exitFullscreenButton"));
    QVERIFY(click(window, exit)); QTRY_VERIFY(!window->property("previewFullscreen").toBool());
    editor->pause();
    window->showMaximized(); QTRY_COMPARE(window->visibility(), QWindow::Maximized);
    QTest::keyClick(window, Qt::Key_F11); QTRY_VERIFY(window->property("previewFullscreen").toBool());
    QTest::keyClick(window, Qt::Key_Escape); QTRY_VERIFY(!window->property("previewFullscreen").toBool());
    QTRY_COMPARE(window->visibility(), QWindow::Maximized);
    QTest::keyClick(window, Qt::Key_F11); QTRY_VERIFY(window->property("previewFullscreen").toBool());
    window->close(); QTRY_VERIFY(!window->isVisible());
    qInfo().noquote() << "R28 fullscreen evidence:" << dir;
}

void LayoutTest::toolbarTransitions()
{
    QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop"), QRegularExpression::CaseInsensitiveOption));
    const auto dir = testDir();
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("layoutTestDirectory"), QUrl::fromLocalFile(dir)}});
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
    const auto available = window->screen()->availableGeometry().size();
    auto item = [&](const char *name) { return visibleItem(window->contentItem(), QString::fromLatin1(name)); };
    const auto bounds = [](QQuickItem *control) { return control->mapRectToScene(control->boundingRect()); };
    const auto check = [&](bool oneRow, const QString &label) {
        auto *first = item("newProjectButton"), *queue = item("exportQueueButton");
        QVERIFY(first && queue);
        if (oneRow) QTRY_VERIFY_WITH_TIMEOUT(std::abs(bounds(first).top() - bounds(queue).top()) < 2, 5000);
        else QTRY_VERIFY_WITH_TIMEOUT(bounds(queue).top() > bounds(first).bottom(), 5000);
        QList<QRectF> rectangles;
        for (const auto *name : {"newProjectButton", "openProjectButton", "saveProjectButton", "saveProjectAsButton",
                                 "audioInspectorButton", "undoButton", "redoButton", "resetLayoutButton", "shortcutsHelpButton",
                                 "exportQueueButton", "exportCodecSelector", "exportEncoderSelector", "exportCaptionModeSelector", "exportButton"}) {
            auto *control = item(name); QVERIFY2(control, name);
            const auto rect = bounds(control);
            qInfo() << "R29 toolbar transition" << label << name << rect;
            QVERIFY2(QRectF(QPointF(0, 0), QSizeF(window->size())).contains(rect), name);
            for (const auto &other : rectangles) QVERIFY2(!rect.intersects(other), name);
            rectangles.append(rect);
        }
        const auto shot = QDir(dir).filePath(QStringLiteral("R29-transition-%1-%2.png").arg(label, qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(shot)); qInfo().noquote() << "R29 toolbar transition screenshot:" << shot;
    };
    check(false, QStringLiteral("two-before"));
    if (available.width() < 1800 || available.height() < 800) {
        qInfo() << "R29 single-row transition unavailable at this scale; available" << available;
        return;
    }
    window->resize(1800, 800); QTRY_COMPARE_WITH_TIMEOUT(window->size(), QSize(1800, 800), 5000);
    check(true, QStringLiteral("one"));
    window->resize(1100, 700); QTRY_COMPARE_WITH_TIMEOUT(window->size(), QSize(1100, 700), 5000);
    check(false, QStringLiteral("two-after"));
    window->resize(1800, 800); QTRY_COMPARE_WITH_TIMEOUT(window->size(), QSize(1800, 800), 5000);
    check(true, QStringLiteral("one-again"));
}
int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("MontazR28Test"));
    QCoreApplication::setApplicationName(QStringLiteral("layout-") + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QGuiApplication app(argc, argv);
    const auto appData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    qInfo().noquote() << "R28 isolated app data:" << appData;
    if (!appData.contains(QStringLiteral("MontazR28Test"))) qFatal("App data is not isolated");
    LayoutTest test; return QTest::qExec(&test, argc, argv);
}
#include "tst_layout.moc"
