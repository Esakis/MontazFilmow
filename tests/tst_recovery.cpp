#include "storage/Recovery.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>

using montaz::core::Project;
using montaz::storage::ProjectJson;
using montaz::storage::Recovery;

namespace {
QString directory() {
    const auto path = QDir(QString::fromUtf8(RECOVERY_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    return QDir().mkpath(path) ? path : QString();
}
QByteArray bytes(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
struct Snapshot { QByteArray data; QDateTime modified; };
Snapshot snapshot(const QString& path) { return {bytes(path), QFileInfo(path).lastModified()}; }
QQuickItem* named(QQuickItem* root, const QString& name) {
    if (!root) return nullptr;
    if (root->objectName()==name && root->isVisible()) return root;
    for (auto* child:root->childItems()) if (auto* item=named(child,name)) return item;
    return nullptr;
}
bool click(QQuickWindow* window, QQuickItem* item) {
    if (!item || !item->isEnabled() || !item->isVisible()) return false;
    const auto p=item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint();
    if (!QRect(QPoint(),window->size()).contains(p)) return false;
    QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,p); return true;
}
}

class RecoveryTest : public QObject {
    Q_OBJECT
private slots:
    void independentCopiesAndVersionProtection();
    void unsavedAndCorrupt();
    void clockAndRestart();
    void manualSaveSupersedesCopy();
    void unsavedRestart();
    void windowWorkflow();
};

void RecoveryTest::independentCopiesAndVersionProtection() {
    const QString dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T40 dane:" << dir;
    const QString copies = QDir(dir).filePath("kopie");
    const QString manual = QDir(dir).filePath("projekt.montaz");
    Project first, second; QVERIFY(first.id != second.id);
    auto saved = ProjectJson::save(first, manual); QVERIFY2(saved, qPrintable(saved.error)); QVERIFY(saved.identity);
    const auto before = snapshot(manual); QVERIFY(!before.data.isEmpty()); QVERIFY(before.modified.isValid());
    Project changed = first; changed.profile.width = 1280;
    auto a = Recovery::write(copies, changed, manual, saved.identity, 30000); QVERIFY2(a, qPrintable(a.error)); QVERIFY(a.identity);
    auto b = Recovery::write(copies, second, {}, {}, 30000); QVERIFY2(b, qPrintable(b.error)); QVERIFY(b.identity);
    const auto aPath = Recovery::filePath(copies, first.id), bPath = Recovery::filePath(copies, second.id);
    QVERIFY(aPath != bPath); QVERIFY(QFile::exists(aPath)); QVERIFY(QFile::exists(bPath));
    const auto aBefore = snapshot(aPath), bBefore = snapshot(bPath);
    QVERIFY(!aBefore.data.isEmpty()); QVERIFY(!bBefore.data.isEmpty());
    const auto candidate = Recovery::read(copies, first.id); QVERIFY(candidate); QVERIFY(candidate->project == changed);
    QCOMPARE(candidate->originalPath, manual); QCOMPARE(candidate->savedAtMs, qint64(30000));
    QVERIFY(candidate->copyVersion);
    // Stary token nie może nadpisać ani usunąć nowszej wersji kopii.
    changed.profile.height = 720;
    auto updated = Recovery::write(copies, changed, manual, saved.identity, 60000, a.identity); QVERIFY2(updated, qPrintable(updated.error));
    const auto aAfter = snapshot(aPath); QVERIFY(aAfter.data != aBefore.data);
    auto stale = Recovery::write(copies, first, manual, saved.identity, 90000, a.identity);
    QVERIFY(!stale); QCOMPARE(bytes(aPath), aAfter.data); QCOMPARE(QFileInfo(aPath).lastModified(), aAfter.modified);
    QVERIFY(!Recovery::discard(copies, first.id, a.identity).isEmpty());
    QCOMPARE(bytes(aPath), aAfter.data); QCOMPARE(QFileInfo(aPath).lastModified(), aAfter.modified);
    const auto current = Recovery::read(copies, first.id); QVERIFY(current); QVERIFY(current->project == changed);
    QVERIFY2(Recovery::discard(copies, first.id, current->copyVersion).isEmpty(), "Nie usunięto wybranej kopii");
    QVERIFY(!QFile::exists(aPath)); QCOMPARE(bytes(bPath), bBefore.data); QCOMPARE(QFileInfo(bPath).lastModified(), bBefore.modified);
    QCOMPARE(bytes(manual), before.data); QCOMPARE(QFileInfo(manual).lastModified(), before.modified);
    QVERIFY(Recovery::read(copies, second.id));
}

void RecoveryTest::unsavedAndCorrupt() {
    const QString dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T40 uszkodzenia:" << dir;
    Project first, second, broken;
    const auto a = Recovery::write(dir, first, {}, {}, 30000); QVERIFY2(a, qPrintable(a.error));
    const auto b = Recovery::write(dir, second, {}, {}, 60000); QVERIFY2(b, qPrintable(b.error));
    const auto pathA = Recovery::filePath(dir, first.id), pathB = Recovery::filePath(dir, second.id);
    const auto beforeA = snapshot(pathA), beforeB = snapshot(pathB);
    const auto damaged = Recovery::filePath(dir, broken.id);
    QFile file(damaged); QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("{broken"), qint64(7)); file.close(); const auto beforeBroken = snapshot(damaged);
    QVERIFY(!Recovery::read(dir, broken.id));
    const auto found = Recovery::scan(dir);
    bool foundA = false, foundB = false, foundBroken = false;
    for (const auto& item : found) {
        if (item.project.id == first.id) { foundA = true; QVERIFY(item.originalPath.isEmpty()); QVERIFY(item.project == first); }
        if (item.project.id == second.id) { foundB = true; QVERIFY(item.originalPath.isEmpty()); QVERIFY(item.project == second); }
        if (item.project.id == broken.id) foundBroken = true;
    }
    QVERIFY(foundA); QVERIFY(foundB); QVERIFY(!foundBroken);
    QCOMPARE(bytes(pathA), beforeA.data); QCOMPARE(QFileInfo(pathA).lastModified(), beforeA.modified);
    QCOMPARE(bytes(pathB), beforeB.data); QCOMPARE(QFileInfo(pathB).lastModified(), beforeB.modified);
    QCOMPARE(bytes(damaged), beforeBroken.data); QCOMPARE(QFileInfo(damaged).lastModified(), beforeBroken.modified);
}


void RecoveryTest::clockAndRestart() {
    using namespace montaz;
    const QString dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T40 zegar i restart:" << dir;
    const QString copies = QDir(dir).filePath("kopie"), manual = QDir(dir).filePath("projekt.montaz");
    const auto source = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4");
    qint64 now = 0; core::Project expected; QString path; Snapshot manualBefore, recoveryAt30;
    {
        app::EditorController editor; app::DocumentController doc;
        doc.setRecoveryDirectory(QUrl::fromLocalFile(copies));
        doc.setRecoveryClock([&now] { return now; });
        doc.setEditor(&editor); doc.setRecoveryEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryBusy(), 10000);
        editor.importUrls({QUrl::fromLocalFile(source)});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
        QCOMPARE(editor.sourceModel()->rowCount(), 1);
        const auto id = editor.sourceModel()->data(editor.sourceModel()->index(0,0), app::SourceModel::SourceIdRole).toString();
        QVERIFY(editor.appendSource(id));
        doc.saveAs(); doc.saveFile(QUrl::fromLocalFile(manual));
        QTRY_VERIFY_WITH_TIMEOUT(!doc.busy(), 30000);
        QVERIFY2(doc.error().isEmpty(), qPrintable(doc.error())); QVERIFY(!doc.dirty());
        manualBefore = snapshot(manual); QVERIFY(!manualBefore.data.isEmpty());
        QVERIFY(editor.appendSource(id)); QVERIFY(doc.dirty());
        path = Recovery::filePath(copies, editor.project().id);
        now = 29000; doc.checkRecovery(); QTest::qWait(1500); QVERIFY(!QFile::exists(path));
        now = 30000; doc.checkRecovery(); QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path) && !doc.recoveryBusy(), 10000);
        recoveryAt30 = snapshot(path); QVERIFY(!recoveryAt30.data.isEmpty());
        now = 60000; doc.checkRecovery(); QTest::qWait(1500); QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryBusy(), 10000);
        QCOMPARE(bytes(path), recoveryAt30.data); QCOMPARE(QFileInfo(path).lastModified(), recoveryAt30.modified);
        QVERIFY(editor.appendSource(id)); expected = editor.project(); now = 90000; doc.checkRecovery();
        QTRY_VERIFY_WITH_TIMEOUT(bytes(path) != recoveryAt30.data && !doc.recoveryBusy(), 10000);
        QCOMPARE(bytes(manual), manualBefore.data); QCOMPARE(QFileInfo(manual).lastModified(), manualBefore.modified);
    }
    {
        app::EditorController editor; app::DocumentController doc;
        doc.setRecoveryDirectory(QUrl::fromLocalFile(copies));
        doc.setRecoveryClock([&now] { return now; });
        doc.setEditor(&editor); doc.setRecoveryEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryCandidates().isEmpty() && !doc.recoveryBusy(), 10000);
        doc.restoreRecovery(QString::fromStdString(expected.id));
        QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryBusy() && editor.project() == expected, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
        QVERIFY(doc.dirty());
        QCOMPARE(bytes(manual), manualBefore.data); QCOMPARE(QFileInfo(manual).lastModified(), manualBefore.modified);
    }
}

void RecoveryTest::manualSaveSupersedesCopy() {
    const QString dir=directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T40 starsza i nowsza kopia:" << dir;
    const QString copies=QDir(dir).filePath("kopie"), manual=QDir(dir).filePath("projekt.montaz");
    Project original; auto saved=ProjectJson::save(original,manual); QVERIFY2(saved,qPrintable(saved.error));
    Project changed=original; changed.profile.width=1280;
    auto old=Recovery::write(copies,changed,manual,saved.identity,30000); QVERIFY2(old,qPrintable(old.error));
    QVERIFY(Recovery::read(copies,original.id));
    auto manualNew=ProjectJson::save(changed,manual,saved.identity); QVERIFY2(manualNew,qPrintable(manualNew.error));
    const auto manualBefore=snapshot(manual); const auto oldBefore=snapshot(Recovery::filePath(copies,original.id));
    QVERIFY(!Recovery::read(copies,original.id));
    QCOMPARE(bytes(manual),manualBefore.data); QCOMPARE(bytes(Recovery::filePath(copies,original.id)),oldBefore.data);
    Project newest=changed; newest.profile.height=720;
    auto fresh=Recovery::write(copies,newest,manual,manualNew.identity,60000); QVERIFY2(fresh,qPrintable(fresh.error));
    auto candidate=Recovery::read(copies,original.id); QVERIFY(candidate); QVERIFY(candidate->project==newest);
    QCOMPARE(bytes(manual),manualBefore.data); QCOMPARE(QFileInfo(manual).lastModified(),manualBefore.modified);
}

void RecoveryTest::unsavedRestart() {
    using namespace montaz;
    const QString dir=directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T40 niezapisany restart:" << dir;
    qint64 now=0; core::Project expected;
    {
        app::EditorController editor; app::DocumentController doc;
        doc.setRecoveryDirectory(QUrl::fromLocalFile(dir)); doc.setRecoveryClock([&now]{ return now; });
        doc.setEditor(&editor); doc.setRecoveryEnabled(true); QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryBusy(),10000);
        editor.importUrls({QUrl::fromLocalFile(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"))});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),30000); QCOMPARE(editor.sourceModel()->rowCount(),1);
        const auto id=editor.sourceModel()->data(editor.sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();
        QVERIFY(editor.appendSource(id)); expected=editor.project(); QVERIFY(doc.dirty()); QVERIFY(doc.fileUrl().isEmpty());
        now=30000; doc.checkRecovery(); const auto path=Recovery::filePath(dir,expected.id);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path) && !doc.recoveryBusy(),10000);
    }
    {
        app::EditorController editor; app::DocumentController doc;
        doc.setRecoveryDirectory(QUrl::fromLocalFile(dir)); doc.setRecoveryClock([&now]{ return now; });
        doc.setEditor(&editor); doc.setRecoveryEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryBusy() && !doc.recoveryCandidates().isEmpty(),10000);
        doc.restoreRecovery(QString::fromStdString(expected.id));
        QTRY_VERIFY_WITH_TIMEOUT(!doc.recoveryBusy() && editor.project()==expected,30000);
        QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(),30000);
        QVERIFY(doc.dirty()); QVERIFY(doc.fileUrl().isEmpty());
    }
}

void RecoveryTest::windowWorkflow() {
    using namespace montaz;
    const QString dir=directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T40 okno:" << dir;
    const QString copies=QDir(dir).filePath("kopie");
    core::Project older, newer; older.profile.width=1280; newer.profile.width=960;
    auto a=Recovery::write(copies,older,{}, {},30000); QVERIFY2(a,qPrintable(a.error));
    auto b=Recovery::write(copies,newer,{}, {},60000); QVERIFY2(b,qPrintable(b.error));
    const auto oldPath=Recovery::filePath(copies,older.id), newPath=Recovery::filePath(copies,newer.id);
    const auto oldBytes=bytes(oldPath), newBytes=bytes(newPath);
    {
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{QStringLiteral("recoveryDirectory"),QUrl::fromLocalFile(copies)}, {QStringLiteral("recoveryEnabled"),true}});
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml"))); QCOMPARE(engine.rootObjects().size(),1);
        auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
        w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
        auto* doc=w->findChild<app::DocumentController*>(); QVERIFY(doc);
        QTRY_COMPARE_WITH_TIMEOUT(doc->recoveryCandidates().size(),2,10000);
        QTRY_VERIFY_WITH_TIMEOUT(named(w->contentItem(),QStringLiteral("recoveryList")),10000);
        auto* list=named(w->contentItem(),QStringLiteral("recoveryList")); QVERIFY(list);
        QCOMPARE(doc->recoveryCandidates().at(0).toMap().value("projectId").toString(),QString::fromStdString(newer.id));
        QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("odzyskiwanie.png"))));
        list->forceActiveFocus(); QTest::keyClick(w,Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(list->property("currentIndex").toInt(),1,5000);
        QVERIFY(click(w,named(w->contentItem(),QStringLiteral("recoveryDiscardButton"))));
        QTRY_VERIFY_WITH_TIMEOUT(!doc->recoveryBusy() && doc->recoveryCandidates().size()==1,10000);
        QVERIFY(!QFile::exists(oldPath)); QCOMPARE(bytes(newPath),newBytes); QVERIFY(!oldBytes.isEmpty());
        QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("pozostala-kopia.png"))));
        QVERIFY(click(w,named(w->contentItem(),QStringLiteral("recoveryLaterButton"))));
        QTRY_VERIFY_WITH_TIMEOUT(doc->recoveryCandidates().isEmpty(),5000); QCOMPARE(bytes(newPath),newBytes);
        QVERIFY(!doc->dirty()); w->close();
    }
    {
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{QStringLiteral("recoveryDirectory"),QUrl::fromLocalFile(copies)}, {QStringLiteral("recoveryEnabled"),true}});
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml"))); QCOMPARE(engine.rootObjects().size(),1);
        auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
        w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
        auto* doc=w->findChild<app::DocumentController*>(); auto* editor=w->findChild<app::EditorController*>(); QVERIFY(doc && editor);
        QTRY_VERIFY_WITH_TIMEOUT(named(w->contentItem(),QStringLiteral("recoveryRestoreButton")),10000);
        QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("po-rezygnacji.png"))));
        QVERIFY(click(w,named(w->contentItem(),QStringLiteral("recoveryRestoreButton"))));
        QTRY_VERIFY_WITH_TIMEOUT(!doc->recoveryBusy() && editor->project()==newer,30000);
        QTRY_VERIFY_WITH_TIMEOUT(!editor->checkingSources(),30000);
        QVERIFY(doc->dirty()); QVERIFY(doc->fileUrl().isEmpty()); QCOMPARE(bytes(newPath),newBytes);
        QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("odtworzono.png")))); w->close();
    }
}

QTEST_MAIN(RecoveryTest)
#include "tst_recovery.moc"
