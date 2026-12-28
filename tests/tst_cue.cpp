#include "core/Cue.h"
#include "core/Evaluate.h"
#include "core/History.h"
#include "app/EditorController.h"
#include "app/DocumentController.h"
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QFont>
#include <QMap>
#include <QCoreApplication>
#include <functional>
#include "storage/ProjectJson.h"
#include <QDir>
#include <QTest>
#include <QUuid>
#include <limits>

using namespace montaz::core;
using montaz::storage::ProjectJson;

class CueTest : public QObject {
    Q_OBJECT
private slots:
    void lifecycle();
    void boundariesAndPersistence();
    void invalidEdits();
    void windowWorkflow();
};

void CueTest::lifecycle()
{
    Project p; const Project empty = p; History history(p);
    CaptionStyle style; style.fontFamily = "Arial"; style.sizeRelative = 0.06;
    style.color = 0xff123456u; style.outlineColor = 0xffabcdefu;
    style.outlineRelative = 0.003; style.positionX = 0.4; style.positionY = 0.8;
    const auto added = addCue(p, 1000000, "Zażółć S\nGęślą jaźń", 2000000, style);
    QVERIFY2(added.project.has_value(), added.error.c_str()); QVERIFY(p == empty);
    p = *added.project; const Id id = added.cueId;
    QVERIFY(!id.empty()); QVERIFY(findCue(p, id)); QCOMPARE(findCue(p, id)->startUs, TimeUs(1000000));
    QCOMPARE(findCue(p, id)->endUs, TimeUs(3000000)); QVERIFY(findCue(p, id)->style == style);
    QVERIFY(history.apply(p).changed); const Project initial = p;
    const auto edited = setCueText(p, id, "Śląsk S\nspacja");
    QVERIFY2(edited.project.has_value(), edited.error.c_str()); p = *edited.project;
    QCOMPARE(findCue(p, id)->text, std::string("Śląsk S\nspacja")); QVERIFY(history.apply(p).changed);
    const auto moved = moveCue(p, id, 2000000);
    QVERIFY2(moved.project.has_value(), moved.error.c_str()); p = *moved.project;
    QCOMPARE(findCue(p, id)->startUs, TimeUs(2000000)); QCOMPARE(findCue(p, id)->endUs, TimeUs(4000000));
    QVERIFY(history.apply(p).changed);
    const auto ranged = setCueRange(p, id, 1000000, 3000000);
    QVERIFY2(ranged.project.has_value(), ranged.error.c_str()); p = *ranged.project;
    QVERIFY(history.apply(p).changed);
    const auto trimmed = trimCue(p, id, TrimEdge::End, 2500000);
    QVERIFY2(trimmed.project.has_value(), trimmed.error.c_str()); p = *trimmed.project;
    QCOMPARE(findCue(p, id)->endUs, TimeUs(2500000)); QVERIFY(history.apply(p).changed);
    const auto split = splitCue(p, id, 2000000);
    QVERIFY2(split.project.has_value(), split.error.c_str()); p = *split.project;
    QVERIFY(!split.cueId.empty()); QVERIFY(split.cueId != id);
    const auto* left = findCue(p, id); const auto* right = findCue(p, split.cueId);
    QVERIFY(left && right); QCOMPARE(left->startUs, TimeUs(1000000)); QCOMPARE(left->endUs, TimeUs(2000000));
    QCOMPARE(right->startUs, TimeUs(2000000)); QCOMPARE(right->endUs, TimeUs(2500000));
    QCOMPARE(left->text, right->text); QVERIFY(left->style == style); QVERIFY(right->style == style);
    QVERIFY(history.apply(p).changed); const Project beforeRemove = p;
    const auto removed = removeCue(p, split.cueId);
    QVERIFY2(removed.project.has_value(), removed.error.c_str()); p = *removed.project;
    QVERIFY(!findCue(p, split.cueId)); QVERIFY(findCue(p, id)); QVERIFY(history.apply(p).changed);
    auto undo = history.undo(); QVERIFY(undo && *undo == beforeRemove);
    auto redo = history.redo(); QVERIFY(redo && *redo == p);
    for (int i = 0; i < 6; ++i) QVERIFY(history.undo().has_value());
    auto back = history.undo(); QVERIFY(back && *back == empty);
    auto forward = history.redo(); QVERIFY(forward && *forward == initial);
    qInfo() << "Cykl napisu, styl, UUID i historia";
}

void CueTest::boundariesAndPersistence()
{
    Project p; p.profile.fpsNum = 30; p.profile.fpsDen = 1;
    CaptionStyle style; style.fontFamily = "Arial"; style.color = 0xff23a678u;
    auto a = addCue(p, 1000000, "Pierwszy S\nżółć", 2000000, style);
    QVERIFY2(a.project.has_value(), a.error.c_str()); p = *a.project;
    auto b = addCue(p, 1000000, "Drugi", 2000000);
    QVERIFY2(b.project.has_value(), b.error.c_str()); p = *b.project;
    auto c = addCue(p, 500000, "Wcześniejszy", 3500000);
    QVERIFY2(c.project.has_value(), c.error.c_str()); p = *c.project;
    auto d = addCue(p, 2000000, "Późniejszy", 2000000);
    QVERIFY2(d.project.has_value(), d.error.c_str()); p = *d.project;
    const QString dir = QDir(QString::fromUtf8(CUE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir)); const QString path = QDir(dir).filePath("napisy.montaz");
    const auto saved = ProjectJson::save(p, path); QVERIFY2(bool(saved), qPrintable(saved.error));
    const auto loaded = ProjectJson::load(path); QVERIFY2(bool(loaded), qPrintable(loaded.error));
    QVERIFY(loaded.project.has_value()); QVERIFY(*loaded.project == p);
    ProjectEvaluator eval(*loaded.project);
    auto ids = [](const FramePlan& plan) { QStringList out; for (const Cue& cue : plan.captions) out << QString::fromStdString(cue.id); return out; };
    const QString aid = QString::fromStdString(a.cueId), bid = QString::fromStdString(b.cueId);
    const QString cid = QString::fromStdString(c.cueId), did = QString::fromStdString(d.cueId);
    for (const auto& sample : {std::pair<TimeUs, QStringList>{999999, {cid}},
            {1000000, {cid, aid, bid}}, {2000000, {cid, aid, bid, did}},
            {2999999, {cid, aid, bid, did}}, {3000000, {cid, did}}}) {
        const auto plan = eval.evaluate(sample.first); QVERIFY(plan.has_value()); QCOMPARE(ids(*plan), sample.second);
    }
    for (const auto& sample : {std::pair<int, QStringList>{29, {cid}}, {30, {cid, aid, bid}},
            {89, {cid, aid, bid, did}}, {90, {cid, did}}}) {
        const auto plan = eval.evaluateFrame(sample.first); QVERIFY(plan.has_value()); QCOMPARE(ids(*plan), sample.second);
    }
    auto moved=moveCue(*loaded.project,d.cueId,1000000); QVERIFY2(moved.project,moved.error.c_str());
    ProjectEvaluator tied(*moved.project); const auto tie=tied.evaluate(1000000); QVERIFY(tie); QCOMPARE(ids(*tie),QStringList({cid,aid,bid,did}));
    Project fractional=*loaded.project; fractional.profile.fpsNum=30000; fractional.profile.fpsDen=1001; ProjectEvaluator fractionalEval(fractional);
    for (const auto& sample : {std::pair<int,QStringList>{29,{cid}}, {30,{cid,aid,bid}}, {89,{cid,aid,bid,did}}, {90,{cid,did}}}) {
        const auto plan=fractionalEval.evaluateFrame(sample.first); QVERIFY(plan); QCOMPARE(ids(*plan),sample.second);
    }
    qInfo()<<"Stable tied captions and frame boundaries checked at 30000/1001 fps";
    qInfo() << "Otwarty projekt" << path << "granice [1,3), kolejność remisów i klatki 29/30/89/90";
}

void CueTest::invalidEdits()
{
    Project p; auto added = addCue(p, 1000000, "tekst", 2000000);
    QVERIFY2(added.project.has_value(), added.error.c_str()); p = *added.project;
    const Project before = p; const auto id = added.cueId;
    for (const auto& result : {moveCue(p, id, -1), setCueRange(p, id, 3000000, 3000000),
            setCueRange(p, id, -1, 2000000), splitCue(p, id, 1000000), splitCue(p, id, 3000000),
            removeCue(p, newId()), addCue(p, std::numeric_limits<TimeUs>::max(), "x", 2)}) {
        QVERIFY(!result.project.has_value()); QVERIFY(!result.error.empty()); QVERIFY(p == before);
    }
}
void CueTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(CUE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); auto* c=w->findChild<montaz::app::EditorController*>(); QVERIFY(c);
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH)); c->importUrls({QUrl::fromLocalFile(fixtures.filePath("A.mp4")),QUrl::fromLocalFile(fixtures.filePath("B.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    auto id=[&](int row){auto* m=c->sourceModel();return m->data(m->index(row,0),montaz::app::SourceModel::SourceIdRole).toString();};
    QVERIFY(c->appendSource(id(0))); QVERIFY(c->appendSource(id(1))); const auto clips=c->project().clips;
    Id video; for(const auto& clip:clips)if(clip.track==TrackKind::Video && clip.startUs==0)video=clip.id; QVERIFY(!video.empty());
    QVERIFY(c->selectClip(QString::fromStdString(video))); QVERIFY(c->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==30 && c->canSplitSelectedClip(),30000);
    std::function<QQuickItem*(QQuickItem*,const QString&)> find; find=[&](QQuickItem* root,const QString& name)->QQuickItem*{if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=find(child,name))return x;return nullptr;};
    auto named=[&](const QString& name){return find(w->contentItem(),name);};
    auto center=[](QQuickItem* item){return item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint();};
    auto click=[&](QQuickItem* item){QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(item));};
    auto* add=named(QStringLiteral("addCueButton")); QVERIFY(add && add->isEnabled()); const Project beforeDraft=c->project(); const auto beforeRevision=c->documentRevision();
    click(add); QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("cueTextEditor")),5000); QVERIFY(c->project()==beforeDraft); QCOMPARE(c->documentRevision(),beforeRevision);
    auto* cancel=named(QStringLiteral("cancelCueButton")); QVERIFY(cancel); click(cancel); QTRY_VERIFY_WITH_TIMEOUT(!named(QStringLiteral("cueTextEditor")),5000); QVERIFY(c->project()==beforeDraft); QCOMPARE(c->documentRevision(),beforeRevision);
    click(add); QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("cueTextEditor")),5000); QTest::keyClick(w,Qt::Key_Escape); QTRY_VERIFY_WITH_TIMEOUT(!named(QStringLiteral("cueTextEditor")),5000); QVERIFY(c->project()==beforeDraft); QCOMPARE(c->documentRevision(),beforeRevision);
    QVERIFY(c->undo()); QCOMPARE(c->project().clips.size(),std::size_t(2)); QVERIFY(c->redo()); QVERIFY(c->project()==beforeDraft);
    QVERIFY(c->requestPreview(1000000)); QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->canSplitSelectedClip(),30000);
    click(add); QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("cueTextEditor")),5000); QVERIFY(c->project()==beforeDraft);
    QVERIFY(c->selectClip(QString::fromStdString(video))); QVERIFY(c->requestPreview(1000000)); QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->canSplitSelectedClip(),30000);
    auto* text=named(QStringLiteral("cueTextEditor")); QVERIFY(text); text->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(),5000);
    auto commit=[&](const QString& value){QInputMethodEvent event;event.setCommitString(value);QCoreApplication::sendEvent(w->focusObject(),&event);};
    auto upperS=[&](){QKeyEvent press(QEvent::KeyPress,Qt::Key_S,Qt::ShiftModifier,QStringLiteral("S")); QCoreApplication::sendEvent(w->focusObject(),&press); QKeyEvent release(QEvent::KeyRelease,Qt::Key_S,Qt::ShiftModifier,QStringLiteral("S")); QCoreApplication::sendEvent(w->focusObject(),&release);};
    commit(QStringLiteral("Za\u017c\u00f3\u0142\u0107")); const auto before=c->project(); QVERIFY(!c->playing());
    QTest::keyClick(w,Qt::Key_Space); QTest::keyClick(w,Qt::Key_S); upperS(); QTest::keyClick(w,Qt::Key_Return);
    QVERIFY(!c->playing()); QVERIFY(c->project()==before); QVERIFY(c->project().clips==clips);
    QVERIFY(c->play()); QTRY_VERIFY_WITH_TIMEOUT(c->playing(),5000); text->forceActiveFocus();
    commit(QStringLiteral("G\u0119\u015bl\u0105 ja\u017a\u0144")); QTest::keyClick(w,Qt::Key_Space); QTest::keyClick(w,Qt::Key_S); upperS();
    QVERIFY(c->playing()); QVERIFY(c->project().clips==clips); c->pause();
    const QString expected=QStringLiteral("Za\u017c\u00f3\u0142\u0107 sS\nG\u0119\u015bl\u0105 ja\u017a\u0144 sS");
    QCOMPARE(text->property("text").toString(),expected); QVERIFY(w->grabWindow().save(QDir(dir).filePath("editor-two-lines.png")));
    auto* apply=named(QStringLiteral("applyCueButton")); auto* endField=named(QStringLiteral("cueEndField")); QVERIFY(apply && endField);
    endField->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_0); QTest::keyClick(w,Qt::Key_Comma); QTest::keyClick(w,Qt::Key_5); click(apply);
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("cueEditorError")),5000); QVERIFY(c->project()==beforeDraft); QCOMPARE(text->property("text").toString(),expected);
    auto fontReport=[&](const char* stage){QMap<QString,int> counts;std::function<void(QQuickItem*)> walk;walk=[&](QQuickItem* item){if(!item || !item->isVisible())return;const auto value=item->property("font");if(value.isValid() && value.canConvert<QFont>()){const auto font=value.value<QFont>();counts[QStringLiteral("%1|px=%2|pt=%3").arg(font.family()).arg(font.pixelSize()).arg(font.pointSizeF())]++;}for(auto* child:item->childItems())walk(child);};walk(w->contentItem());qInfo()<<"Fonts"<<stage<<counts;for(const char* name:{"cueTextEditor","cueEditorError","cueStartField","cueEndField","applyCueButton"})if(auto* item=named(QString::fromLatin1(name)))qInfo()<<"Font item"<<stage<<name<<item->property("font").value<QFont>();};
    qInfo().noquote()<<"Invalid end:"<<c->cueError(); fontReport("before-grab"); QVERIFY(w->grabWindow().save(QDir(dir).filePath("invalid-end.png"))); fontReport("after-grab");
    endField->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_3); click(apply);
    qInfo()<<"UI stage: corrected end and submitted"; fontReport("after-dialog");
    QTRY_COMPARE_WITH_TIMEOUT(c->project().cues.size(),std::size_t(1),5000); const Id cueId=c->project().cues.front().id;
    QCOMPARE(c->project().cues.front().startUs,TimeUs(1000000)); QCOMPARE(c->project().cues.front().endUs,TimeUs(3000000)); QCOMPARE(QString::fromStdString(c->project().cues.front().text),expected);
    const Project created=c->project(); QVERIFY(c->undo()); QVERIFY(c->project()==beforeDraft); QVERIFY(c->redo()); QVERIFY(c->project()==created);
    auto cueItem=[&](){return named(QStringLiteral("cue_")+QString::fromStdString(cueId));};
    qInfo()<<"UI stage: undo and redo creation";
    QTRY_VERIFY_WITH_TIMEOUT(cueItem(),5000); auto* item=cueItem(); QPoint from=center(item),to=from+QPoint(52,0);
    QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from);for(int i=1;i<=8;++i)QTest::mouseMove(w,from+(to-from)*i/8,30);QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to);
    QTRY_VERIFY_WITH_TIMEOUT(findCue(c->project(),cueId)->startUs==2000000,5000); QCOMPARE(findCue(c->project(),cueId)->endUs,TimeUs(4000000));
    qInfo()<<"UI stage: moved";
    item=cueItem(); QVERIFY(item); from=item->mapToScene(QPointF(item->width()-3,item->height()/2)).toPoint();to=from-QPoint(52,0);
    QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from);for(int i=1;i<=8;++i)QTest::mouseMove(w,from+(to-from)*i/8,30);QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to);
    QTRY_VERIFY_WITH_TIMEOUT(findCue(c->project(),cueId)->endUs==3000000,5000);
    qInfo()<<"UI stage: trimmed";
    QVERIFY(c->selectCue(QString::fromStdString(cueId))); QVERIFY(c->requestPreview(2500000)); QTRY_VERIFY_WITH_TIMEOUT(c->canSplitSelectedCue(),5000);
    QTest::keyClick(w,Qt::Key_S); QTRY_COMPARE_WITH_TIMEOUT(c->project().cues.size(),std::size_t(2),5000);
    QCOMPARE(findCue(c->project(),cueId)->endUs,TimeUs(2500000)); const Id right=c->project().cues.back().id;
    qInfo()<<"UI stage: split";
    QVERIFY(c->selectCue(QString::fromStdString(right))); QTest::keyClick(w,Qt::Key_Delete); QTRY_COMPARE_WITH_TIMEOUT(c->project().cues.size(),std::size_t(1),5000);
    QVERIFY(c->undo()); QVERIFY(c->undo()); QVERIFY(c->undo()); QVERIFY(c->undo());
    const auto* restored=findCue(c->project(),cueId); QVERIFY(restored); QCOMPARE(restored->startUs,TimeUs(1000000)); QCOMPARE(restored->endUs,TimeUs(3000000)); QCOMPARE(QString::fromStdString(restored->text),expected);
    qInfo()<<"UI stage: delete and undo";
    QVERIFY(c->selectClip(QString::fromStdString(video))); auto* menu=named(QStringLiteral("cueMenuButton")); QVERIFY(menu && menu->isEnabled()); qInfo()<<"UI stage: opening cue menu"; click(menu);
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("chooseCueAction")),5000); qInfo()<<"UI stage: opening picker"; click(named(QStringLiteral("chooseCueAction")));
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("cuePickerCombo")) && named(QStringLiteral("selectCueButton")),5000);
    qInfo()<<"UI stage: picker ready";
    QCOMPARE(named(QStringLiteral("cuePickerCombo"))->property("count").toInt(),1); click(named(QStringLiteral("selectCueButton")));
    QTRY_COMPARE_WITH_TIMEOUT(c->selectedCueId(),QString::fromStdString(cueId),5000);
    QVERIFY(c->requestPreview(1500000)); QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==45 && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("cue-restored.png")));
    const QString path=QDir(dir).filePath("captions.montaz");const auto saved=ProjectJson::save(c->project(),path);QVERIFY2(saved,qPrintable(saved.error));
    montaz::app::EditorController reopened; montaz::app::DocumentController doc; doc.setEditor(&reopened); doc.openFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!doc.busy() && reopened.project()==c->project(),30000); ProjectEvaluator eval(reopened.project());
    for(auto time:{TimeUs(999999),TimeUs(1000000),TimeUs(2999999),TimeUs(3000000)}) {auto plan=eval.evaluate(time);QVERIFY(plan);QCOMPARE(plan->captions.size(),std::size_t(time>=1000000 && time<3000000));}
    qInfo().noquote()<<"T47 window and reopened project:"<<dir;w->close();
}

QTEST_MAIN(CueTest)
#include "tst_cue.moc"
