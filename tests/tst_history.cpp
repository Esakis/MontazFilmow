#include "core/Append.h"
#include "core/History.h"
#include "core/Split.h"
#include "app/EditorController.h"

#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include "preview/PreviewItem.h"

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;

namespace {
Source source()
{
    Source s;
    s.durationUs = 5000000; s.width = 640; s.height = 360; s.fpsNum = 30;
    Stream v; v.index = 0; v.kind = StreamKind::Video; v.width = 640; v.height = 360;
    v.fpsNum = 30; v.durationUs = s.durationUs;
    Stream a; a.index = 1; a.kind = StreamKind::Audio; a.durationUs = s.durationUs;
    s.streams = {v, a};
    return s;
}

bool sameProject(const Project& a, const Project& b)
{
    return a.schemaVersion == b.schemaVersion && a.id == b.id && a.profile == b.profile
        && a.sources == b.sources && a.clips == b.clips && a.cues == b.cues && a.tracks == b.tracks;
}

QString fixture(const char* name)
{
    return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name));
}

QString sourceId(EditorController& c, int row)
{
    auto* model = c.sourceModel();
    return model->data(model->index(row, 0), SourceModel::SourceIdRole).toString();
}

QByteArray digest(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return hash.result();
}

bool click(QQuickWindow* window, QQuickItem* item)
{
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    const QPoint point = item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint();
    if (!QRect(QPoint(), window->size()).contains(point)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    return true;
}
}

class HistoryTest : public QObject {
    Q_OBJECT
private slots:
    void coreSequence();
    void historyLimit();
    void importHistory();
    void windowHistory();
    void windowEmptyAndBranch();
};

void HistoryTest::coreSequence()
{
    Project initial;
    const auto a = source(), b = source();
    initial.sources = {a, b};
    History history(initial);
    QVERIFY(!history.canUndo()); QVERIFY(!history.canRedo());
    const auto first = appendSource(initial, a.id);
    QVERIFY2(first.ok(), first.error.c_str());
    QVERIFY(history.apply(*first.project).changed);
    const auto second = appendSource(*first.project, b.id);
    QVERIFY2(second.ok(), second.error.c_str());
    QVERIFY(history.apply(*second.project).changed);
    const auto split = splitClip(*second.project, first.videoClipId, 1000000);
    QVERIFY2(split.ok() && split.project.has_value(), split.error.c_str());
    QVERIFY(history.apply(*split.project).changed);
    QCOMPARE(split.project->clips.size(), std::size_t(6));
    auto state = history.undo(); QVERIFY(state); QVERIFY(sameProject(*state, *second.project));
    QVERIFY(history.canRedo());
    auto invalid = *state; invalid.profile.fpsDen = 0;
    const auto rejected = history.apply(invalid);
    QVERIFY(!rejected.changed); QVERIFY(!rejected.validation.ok()); QVERIFY(history.canRedo());
    QVERIFY(!history.apply(*state).changed); QVERIFY(history.canRedo());
    state = history.redo(); QVERIFY(state); QVERIFY(sameProject(*state, *split.project));
    state = history.undo(); QVERIFY(state); QVERIFY(sameProject(*state, *second.project));
    state = history.undo(); QVERIFY(state); QVERIFY(sameProject(*state, *first.project));
    state = history.undo(); QVERIFY(state); QVERIFY(sameProject(*state, initial));
    QVERIFY(!history.canUndo()); QVERIFY(!history.undo());
    state = history.redo(); QVERIFY(state); QVERIFY(sameProject(*state, *first.project));
    auto alternate = appendSource(*state, a.id); QVERIFY(alternate.ok());
    QVERIFY(history.apply(*alternate.project).changed); QVERIFY(!history.canRedo());
}

void HistoryTest::historyLimit()
{
    Project p;
    History history(p);
    for (int i = 1; i <= 105; ++i) {
        p.profile.width = 1920 + i;
        const auto result = history.apply(p);
        QVERIFY2(result.changed, result.validation.error.c_str());
    }
    int undos = 0;
    while (auto state = history.undo()) {
        ++undos;
        QCOMPARE(state->profile.width, 1920 + 105 - undos);
    }
    QCOMPARE(undos, int(History::maxStates) - 1);
    QCOMPARE(105 - undos, 6);
    int redos = 0;
    while (auto state = history.redo()) {
        ++redos;
        QCOMPARE(state->profile.width, 1920 + 6 + redos);
    }
    QCOMPARE(redos, undos);
}

void HistoryTest::importHistory()
{
    EditorController c;
    const QUrl a = QUrl::fromLocalFile(fixture("A.mp4"));
    const QUrl b = QUrl::fromLocalFile(fixture("B.mp4"));
    QVERIFY(QFileInfo::exists(a.toLocalFile())); QVERIFY(QFileInfo::exists(b.toLocalFile()));
    const auto hashA = digest(a.toLocalFile()), hashB = digest(b.toLocalFile());
    QVERIFY(!hashA.isEmpty()); QVERIFY(!hashB.isEmpty());
    c.importUrls({a, b});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
    QCOMPARE(c.project().sources.size(), std::size_t(2));
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    const auto both = c.project();
    QVERIFY(c.undo());
    QCOMPARE(c.project().sources.size(), std::size_t(1));
    QCOMPARE(c.sourceModel()->rowCount(), 1);
    QVERIFY(c.redo());
    QVERIFY(sameProject(c.project(), both));
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    QVERIFY(c.undo()); QVERIFY(c.undo());
    QVERIFY(c.project().sources.empty()); QCOMPARE(c.sourceModel()->rowCount(), 0);
    c.importUrls({a});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
    QCOMPARE(c.project().sources.size(), std::size_t(1));
    QCOMPARE(c.sourceModel()->rowCount(), 1);
    QVERIFY(!c.canRedo());
    c.importUrls({b});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
    QCOMPARE(c.project().sources.size(), std::size_t(2));
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    QVERIFY(sourceId(c, 0) != sourceId(c, 1));
    QCOMPARE(digest(a.toLocalFile()), hashA); QCOMPARE(digest(b.toLocalFile()), hashB);
}

void HistoryTest::windowHistory()
{
    const QString output = QDir(QString::fromUtf8(HISTORY_OUTPUT_PATH)).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output));
    qInfo().noquote() << "Dowody historii:" << output;
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(window); window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto* c = window->findChild<EditorController*>(); QVERIFY(c);
    auto* undo = window->findChild<QQuickItem*>(QStringLiteral("undoButton"));
    auto* redo = window->findChild<QQuickItem*>(QStringLiteral("redoButton"));
    QVERIFY2(undo && redo, "Brak przycisków historii undoButton i redoButton");
    QVERIFY(!undo->isEnabled()); QVERIFY(!redo->isEnabled());
    QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("historia-wylaczona.png"))));
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(fixture("B.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(), 30000);
    QCOMPARE(c->sourceModel()->rowCount(), 2);
    QVERIFY(c->openSource(sourceId(*c, 0)));
    QVERIFY(c->requestSourceFrame(30));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex() == 30 && c->canMarkSourceFrame(), 30000);
    QVERIFY(c->markSourceIn());
    QVERIFY(c->requestSourceFrame(89));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex() == 89 && c->canMarkSourceFrame(), 30000);
    QVERIFY(c->markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY(c->appendSourceRange());
    QVERIFY(c->appendSource(sourceId(*c, 1)));
    QCOMPARE(c->clipModel()->rowCount(), 4);
    c->showFilm();
    QVERIFY(c->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision() == c->documentRevision()
                             && c->frameGeneration() == c->requestGeneration(), 30000);
    const auto original = c->project();
    const auto selected = QString::fromStdString(original.clips.front().id);
    QVERIFY(c->selectClip(selected));
    QVERIFY2(c->splitSelectedClip(), qPrintable(c->splitError()));
    const auto before = c->project();
    QCOMPARE(c->clipModel()->rowCount(), 6);
    QVERIFY(!c->selectedClipId().isEmpty());
    QVERIFY(c->selectedClipId() != selected);
    QVERIFY(undo->isEnabled()); QVERIFY(!redo->isEnabled());
    QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("historia-wlaczona.png"))));
    auto* encoder = window->findChild<QQuickItem*>(QStringLiteral("exportEncoderSelector"));
    auto* exportButton = window->findChild<QQuickItem*>(QStringLiteral("exportButton"));
    QVERIFY(encoder && exportButton);
    const auto rect = [](QQuickItem* item) { return QRectF(item->mapToScene(QPointF()), QSizeF(item->width(), item->height())); };
    for (auto* historyButton : {undo, redo}) {
        QVERIFY(!rect(historyButton).intersects(rect(encoder)));
        QVERIFY(!rect(historyButton).intersects(rect(exportButton)));
    }
    const auto revision = c->documentRevision();
    QVERIFY(click(window, undo));
    QCOMPARE(c->clipModel()->rowCount(), 4); QVERIFY(c->documentRevision() > revision);
    QVERIFY(sameProject(c->project(), original));
    const auto undone = c->project();
    const auto failedRevision = c->documentRevision();
    QVERIFY(c->canRedo());
    QVERIFY(!c->appendSource(QStringLiteral("not-a-source")));
    QCOMPARE(c->documentRevision(), failedRevision);
    QVERIFY(c->canRedo()); QVERIFY(sameProject(c->project(), undone));
    QVERIFY(click(window, redo)); QVERIFY(sameProject(c->project(), before));
    for (const auto& clip : before.clips) {
        const auto info = c->clipModel()->clipById(QString::fromStdString(clip.id));
        QCOMPARE(info.value(QStringLiteral("clipId")).toString(), QString::fromStdString(clip.id));
        QCOMPARE(info.value(QStringLiteral("sourceId")).toString(), QString::fromStdString(clip.sourceId));
        QCOMPARE(info.value(QStringLiteral("linkId")).toString(), clip.linkId ? QString::fromStdString(*clip.linkId) : QString{});
    }
    window->requestActivate(); QTest::qWait(100);
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(c->clipModel()->rowCount(), 4, 5000);
    QTest::keyClick(window, Qt::Key_Y, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(sameProject(c->project(), before), 5000);
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nTextInput { width: 140; height: 30; text: 'abc' }", QUrl());
    auto* input = qobject_cast<QQuickItem*>(component.create());
    QVERIFY2(input, qPrintable(component.errorString()));
    input->setParent(window->contentItem()); input->setParentItem(window->contentItem());
    input->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), 5000);
    const auto focusRevision = c->documentRevision();
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_Y, Qt::ControlModifier);
    QTest::qWait(200);
    QCOMPARE(c->documentRevision(), focusRevision);
    QVERIFY(sameProject(c->project(), before));
    delete input;

    // Po zmianie dokumentu czekamy na prezentację o nowej rewizji, a nie na
    // przypadkowy, wcześniej zakolejkowany frameSwapped.
    quint64 presentedRevision = 0;
    QObject::connect(c, &EditorController::previewPresented, window,
                     [&](const montaz::diagnostics::PreviewPresentation& p) {
        presentedRevision = p.frame.revision;
    });
    QVERIFY(c->requestPreview(1500000));
    QVERIFY(c->undo());
    const auto newRevision = c->documentRevision();
    const auto newGeneration = c->requestGeneration();
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision() == newRevision
                             && c->frameGeneration() == newGeneration, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(presentedRevision, newRevision, 30000);
    QCOMPARE(c->frameTimeUs(), qint64(1500000));
    QCOMPARE(c->projectFrameIndex(), qint64(45));
    QCOMPARE(c->sourceFrameIndex(), qint64(75));
    const auto confirmedImage = c->previewImage(); QVERIFY(!confirmedImage.isNull());
    const auto pixel = confirmedImage.pixelColor(confirmedImage.width()/2, confirmedImage.height()/2);
    QVERIFY(pixel.isValid() && pixel.red() > 150 && pixel.blue() < 100);
    QTest::qWait(500);
    QCOMPARE(c->frameRevision(), newRevision);
    QCOMPARE(c->frameGeneration(), newGeneration);
    QCOMPARE(c->projectFrameIndex(), qint64(45));
    QVERIFY(sameProject(c->project(), original));
    window->close();
}

void HistoryTest::windowEmptyAndBranch()
{
    const QString output = QDir(QString::fromUtf8(HISTORY_OUTPUT_PATH)).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output)); qInfo().noquote() << "Dowody pustej osi:" << output;
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,5000));
    auto* c=window->findChild<EditorController*>(); QVERIFY(c);
    auto* view=window->findChild<montaz::preview::PreviewItem*>(QStringLiteral("previewItem")); QVERIFY(view);
    auto* play=window->findChild<QQuickItem*>(QStringLiteral("playPauseButton")); QVERIFY(play);
    auto* viewport=window->findChild<QQuickItem*>(QStringLiteral("timelineViewport")); QVERIFY(viewport);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);
    QCOMPARE(c->sourceModel()->rowCount(),1);
    const QString source=sourceId(*c,0); QVERIFY(!source.isEmpty());
    QVERIFY(c->appendSource(source));
    const auto appended=c->project(); QCOMPARE(c->clipModel()->rowCount(),2);
    const auto originalId=QString::fromStdString(appended.clips.front().id);
    c->showFilm(); QVERIFY(c->requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && !view->image().isNull(),30000);
    QVERIFY(click(window,play)); QTRY_VERIFY_WITH_TIMEOUT(c->playing(),5000);
    QTRY_VERIFY_WITH_TIMEOUT(c->frameTimeUs()>100000,15000);
    QTest::keyClick(window,Qt::Key_Z,Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(c->clipModel()->rowCount(),0,5000);
    QVERIFY(!c->playing());
    QTRY_VERIFY_WITH_TIMEOUT(view->image().isNull() && c->previewImage().isNull(),10000);
    QTRY_COMPARE_WITH_TIMEOUT(c->audioDiagnostics().deviceGeneration,quint64(0),10000);
    QCOMPARE(c->audioDiagnostics().queuedDeviceFrames,std::int64_t(0));
    QVERIFY(c->canRedo()); QCOMPARE(c->sourceModel()->rowCount(),1);
    QTest::keyClick(window,Qt::Key_Z,Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(c->sourceModel()->rowCount(),0,5000);
    QVERIFY(c->project().sources.empty()); QVERIFY(c->project().clips.empty());
    QTest::qWait(250); QVERIFY(view->image().isNull());
    QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("po-cofnieciu-prazdne.png"))));
    QTest::keyClick(window,Qt::Key_Y,Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(c->sourceModel()->rowCount(),1,5000); QCOMPARE(sourceId(*c,0),source);
    QTest::keyClick(window,Qt::Key_Y,Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(c->clipModel()->rowCount(),2,5000);
    QVERIFY(sameProject(c->project(),appended));
    QVERIFY(!c->clipModel()->clipById(originalId).isEmpty());
    QVERIFY(c->selectClip(originalId));
    QVERIFY(c->appendSource(source)); QVERIFY(c->appendSource(source)); QVERIFY(c->appendSource(source));
    QCOMPARE(c->clipModel()->rowCount(),8);
    const auto beforeViewChange=c->project(); const auto beforeRevision=c->documentRevision();
    QVERIFY(c->selectClip(originalId));
    QTRY_VERIFY_WITH_TIMEOUT(viewport->property("contentWidth").toReal()>viewport->width(),5000);
    QVERIFY(viewport->setProperty("contentX",100.0));
    QTRY_VERIFY_WITH_TIMEOUT(viewport->property("contentX").toReal()>0,5000);
    QCOMPARE(c->documentRevision(),beforeRevision); QVERIFY(sameProject(c->project(),beforeViewChange));
    QVERIFY(c->undo()); QCOMPARE(c->clipModel()->rowCount(),6);
    QVERIFY(c->canRedo()); const auto afterUndo=c->project(); const auto afterRevision=c->documentRevision();
    QVERIFY(!c->appendSource(QStringLiteral("missing-source")));
    QCOMPARE(c->documentRevision(),afterRevision); QVERIFY(c->canRedo());
    QVERIFY(sameProject(c->project(),afterUndo));
    QVERIFY(c->appendSource(source)); QVERIFY(!c->canRedo());
    QCOMPARE(c->clipModel()->rowCount(),8); QVERIFY(!sameProject(c->project(),beforeViewChange));
    QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("nowa-galaz.png"))));
    window->close();
}

QTEST_MAIN(HistoryTest)
#include "tst_history.moc"
