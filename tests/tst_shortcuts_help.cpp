#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/SourceModel.h"
#include "cache/CacheStore.h"
#include "preview/TimelineMedia.h"
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QJSValue>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QScreen>
#include <QTest>
#include <QUuid>
#include <cmath>

using namespace montaz;
namespace {
QString testDir()
{
    const auto dir = QDir(QString::fromUtf8(HELP_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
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
    const auto point = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    if (!QRect(QPoint(), window->size()).contains(point)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    return true;
}
}

class ShortcutsHelpTest : public QObject {
    Q_OBJECT
private slots:
    void windowWorkflow();
    void toolbarGeometry();
};

void ShortcutsHelpTest::windowWorkflow()
{
    const auto dir = testDir();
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
    QVERIFY(editor->appendSource(id)); editor->showFilm(); QVERIFY(editor->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    for (const auto &clip : editor->project().clips) if (clip.track == core::TrackKind::Video) {
        QVERIFY(editor->selectClip(QString::fromStdString(clip.id))); break;
    }
    const auto initialProject = editor->project();
    const auto initialRevision = editor->documentRevision();
    const auto initialFrame = editor->frameTimeUs();
    const auto initialSelection = editor->selectedClipId();
    auto *timeline = visibleItem(window->contentItem(), QStringLiteral("timeline")); QVERIFY(timeline);
    timeline->forceActiveFocus();
    auto *previousFocus = window->activeFocusItem(); QVERIFY(previousFocus);
    QTest::keyClick(window, Qt::Key_F1);
    auto *dialog = window->findChild<QObject *>(QStringLiteral("shortcutsHelpDialog")); QVERIFY(dialog);
    QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 5000);
    auto *search = visibleItem(window->contentItem(), QStringLiteral("shortcutsSearch")); QVERIFY(search);
    search->forceActiveFocus();
    const auto typeText = [&](const char *text) {
        for (const char *c = text; *c; ++c)
            QTest::keyClick(window, *c == ' ' ? Qt::Key_Space : Qt::Key(Qt::Key_A + (*c - 'a')));
    };
    const auto fullHelpShot = QDir(dir).filePath(QStringLiteral("R29-help-full-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(fullHelpShot));
    qInfo().noquote() << "R29 full help screenshot:" << fullHelpShot;
    const auto matching = [&] {
        const auto value = dialog->property("matchingGroups");
        return value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant().toList() : value.toList();
    };
    QTRY_VERIFY(!matching().isEmpty());
    const auto allValue = dialog->property("groups");
    const auto groups = allValue.metaType() == QMetaType::fromType<QJSValue>()
        ? allValue.value<QJSValue>().toVariant().toList() : allValue.toList();
    QString qDescription, wDescription;
    for (const auto &group : groups) {
        for (const auto &rowValue : group.toMap().value("rows").toList()) {
            const auto row = rowValue.toList();
            if (row.size() < 2) continue;
            if (row[0].toString() == QStringLiteral("Q")) qDescription = row[1].toString();
            if (row[0].toString() == QStringLiteral("W")) wDescription = row[1].toString();
        }
    }
    QVERIFY(qDescription.contains(QStringLiteral("zachowaj klatkę kursora")));
    QVERIFY(wDescription.contains(QStringLiteral("klatki kursora włącznie")));
    for (const auto &description : {qDescription, wDescription}) {
        QVERIFY(description.contains(QStringLiteral("głównej ścieżce obrazu")));
        QVERIFY(description.contains(QStringLiteral("niezależnych ścieżkach")));
    }
    QTest::keyClick(window, Qt::Key_S);
    QTRY_VERIFY(!matching().isEmpty());
    QTRY_COMPARE(matching().first().toMap().value("rows").toList().first().toList().first().toString(), QStringLiteral("S"));
    QCOMPARE(editor->documentRevision(), initialRevision);
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_Backspace);
    typeText("sqwio ");
    QCOMPARE(search->property("text").toString(), QStringLiteral("sqwio "));
    QCOMPARE(editor->documentRevision(), initialRevision);
    QVERIFY(editor->project() == initialProject);
    QVERIFY(!editor->playing());
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QVERIFY(search->property("text").toString() != QStringLiteral("sqwio "));
    QTest::keyClick(window, Qt::Key_Home);
    QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
    QCOMPARE(editor->documentRevision(), initialRevision);
    QVERIFY(editor->project() == initialProject);
    QVERIFY(!editor->playing());
    QCOMPARE(editor->frameTimeUs(), initialFrame);
    QCOMPARE(editor->selectedClipId(), initialSelection);
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    typeText("zzzzbrakwynikow");
    QTRY_VERIFY(matching().isEmpty());
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    typeText("wyjdz");
    QTRY_VERIFY(!matching().isEmpty());
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_F); QTest::keyClick(window, Qt::Key_1); QTest::keyClick(window, Qt::Key_1);
    QTRY_COMPARE(matching().size(), 1);
    const auto filtered = matching().first().toMap();
    QCOMPARE(filtered.value("rows").toList().size(), 1);
    QCOMPARE(filtered.value("rows").toList().first().toList().first().toString(), QStringLiteral("F11"));
    const auto screenshot = QDir(dir).filePath(QStringLiteral("R29-help-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(screenshot)); qInfo().noquote() << "R29 help screenshot:" << screenshot;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(30, 600));
    QVERIFY(dialog->property("visible").toBool());
    QVERIFY(editor->project() == initialProject);
    if (!window->isActive()) window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    search->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(search->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_Backspace);
    const auto focusState = [&](const char *when) {
        const auto *focus = window->activeFocusItem();
        qInfo() << "R29 help Tab" << when << "windowActive" << window->isActive()
                << "applicationState" << QGuiApplication::applicationState()
                << "focus class" << (focus ? focus->metaObject()->className() : "<none>")
                << "focus name" << (focus ? focus->objectName() : QStringLiteral("<none>"))
                << "searchActive" << search->hasActiveFocus() << "dialogVisible" << dialog->property("visible");
    };
    focusState("before");
    QTest::keyClick(window, Qt::Key_Tab);
    focusState("after");
    QTRY_VERIFY_WITH_TIMEOUT(window->activeFocusItem() && window->activeFocusItem() != search, 5000);
    auto *results = window->activeFocusItem();
    QTest::keyClick(window, Qt::Key_End);
    QTRY_VERIFY(results->property("contentY").toReal() > 0);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_COMPARE(results->property("contentY").toReal(), 0.0);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(window->activeFocusItem(), previousFocus, 5000);
    QTest::keyClick(window, Qt::Key_S);
    QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips != initialProject.clips, 10000);
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips == initialProject.clips, 10000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(editor->playing(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->playing(), 5000);
    const auto afterUndoRevision = editor->documentRevision();
    auto *help = visibleItem(window->contentItem(), QStringLiteral("shortcutsHelpButton")); QVERIFY(help);
    QVERIFY(click(window, help)); QTRY_VERIFY(dialog->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape); QTRY_VERIFY(!dialog->property("visible").toBool());
    auto *settingsButton = visibleItem(window->contentItem(), QStringLiteral("projectSettingsButton"));
    QVERIFY(click(window, settingsButton));
    auto *settings = window->findChild<QObject *>(QStringLiteral("projectSettings")); QVERIFY(settings);
    QTRY_VERIFY(settings->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_F1);
    QVERIFY(!dialog->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape); QTRY_VERIFY(!settings->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_F11); QTRY_VERIFY(window->property("previewFullscreen").toBool());
    QTest::keyClick(window, Qt::Key_F1); QVERIFY(!dialog->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape); QTRY_VERIFY(!window->property("previewFullscreen").toBool());
    editor->showFilm(); QVERIFY(editor->requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    QTest::qWait(500);
    QCOMPARE(editor->documentRevision(), afterUndoRevision);
    QVERIFY(editor->project() == initialProject);
    qInfo().noquote() << "R29 help evidence:" << dir;
}

void ShortcutsHelpTest::toolbarGeometry()
{
    const auto dir = testDir();
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("layoutTestDirectory"), QUrl::fromLocalFile(dir)}});
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
    auto item = [&](const char *name) { return visibleItem(window->contentItem(), QString::fromLatin1(name)); };
    auto *selector = item("exportCodecSelector"); QVERIFY(selector);
    QVERIFY(click(window, selector)); QTest::keyClick(window, Qt::Key_End); QTest::keyClick(window, Qt::Key_Return);
    auto *exporter = window->findChild<app::ExportController *>(QStringLiteral("exportController")); QVERIFY(exporter);
    QTRY_COMPARE(exporter->codecChoice(), app::ExportController::HevcHdr);
    const auto bounds = [](QQuickItem *control) { return control->mapRectToScene(control->boundingRect()); };
    const auto check = [&](const QString &label) {
        const auto screenshot = QDir(dir).filePath(QStringLiteral("R29-toolbar-%1-%2.png").arg(label, qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(screenshot)); qInfo().noquote() << "R29 toolbar screenshot:" << screenshot;
        QList<QRectF> rectangles;
        for (const auto *name : {"exportCodecSelector", "exportEncoderSelector", "exportCaptionModeSelector", "exportButton", "exportQueueButton", "shortcutsHelpButton"}) {
            auto *control = item(name); QVERIFY2(control, name);
            const auto rect = bounds(control);
            qInfo() << "R29 toolbar bounds" << name << rect;
            QVERIFY2(QRectF(QPointF(0, 0), QSizeF(window->size())).contains(rect), name);
            for (const auto &other : rectangles) QVERIFY2(!rect.intersects(other), name);
            rectangles.append(rect);
        }
        auto *player = item("player"); QVERIFY(player);
        for (const auto *name : {"sourceTab", "filmTab", "previewQualitySelector", "fitButton", "actualSizeButton", "stepBackwardButton", "playPauseButton", "stepForwardButton", "previewGpuButton"}) {
            auto *control = item(name); QVERIFY2(control, name);
            qInfo() << "R29 preview bounds" << name << bounds(control) << "container" << bounds(player);
            QVERIFY2(bounds(player).adjusted(-1, -1, 1, 1).contains(bounds(control)), name);
        }
        auto *labelItem = qobject_cast<QQuickItem *>(selector->property("contentItem").value<QObject *>());
        QVERIFY(labelItem);
        qInfo() << "R29 HDR label available/required" << labelItem->width() << labelItem->implicitWidth();
        QVERIFY(labelItem->width() + 1 >= labelItem->implicitWidth());
    };
    check(QStringLiteral("minimum"));
    const auto available = window->screen()->availableGeometry().size();
    if (available.width() >= 1200 && available.height() >= 700) {
        window->resize(1200, 700); QTest::qWait(300);
        check(QStringLiteral("large"));
    }
    if (available.width() >= 1800 && available.height() >= 800) {
        window->resize(1800, 800); QTest::qWait(300);
        QCOMPARE(window->size(), QSize(1800, 800));
        check(QStringLiteral("wide"));
        auto *help = item("shortcutsHelpButton"); QVERIFY(help);
        QVERIFY(std::abs(bounds(selector).top() - bounds(help).top()) < 2);
    }
}
int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("MontazR29Test"));
    QCoreApplication::setApplicationName(QStringLiteral("shortcuts-") + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QGuiApplication app(argc, argv);
    ShortcutsHelpTest test; return QTest::qExec(&test, argc, argv);
}
#include "tst_shortcuts_help.moc"
