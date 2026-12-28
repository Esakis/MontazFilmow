#include "core/Append.h"
#include "core/CueAnchor.h"
#include "core/ChangeRate.h"
#include "core/Move.h"
#include "core/Split.h"
#include "core/Remove.h"
#include "core/History.h"
#include "core/Validate.h"
#include "core/Evaluate.h"
#include "media/Probe.h"
#include "media/FrameIndex.h"
#include "app/EditorController.h"
#include "app/DocumentController.h"
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QElapsedTimer>
#include <functional>
#include <filesystem>
#include "storage/ProjectJson.h"
#include <QDir>
#include <QTest>
#include <QUuid>
#include <stdexcept>

using namespace montaz::core;
using montaz::storage::ProjectJson;
namespace {
struct Fixture {
    Project p; Id clip, second, anchored, absolute;
    Fixture() {
        Source s; s.durationUs=5000000; s.width=640; s.height=360; s.fpsNum=30;
        Stream v; v.index=0; v.kind=StreamKind::Video; v.width=640; v.height=360; v.fpsNum=30; v.durationUs=s.durationUs; s.streams.push_back(v);
        p.sources.push_back(s);
        auto a=appendSource(p,s.id); if(!a.project) throw std::runtime_error(a.error); p=*a.project; clip=a.videoClipId;
        auto b=appendSource(p,s.id); if(!b.project) throw std::runtime_error(b.error); p=*b.project; second=b.videoClipId;
        auto c=addCue(p,1000000,"przypięty",1000000); if(!c.project) throw std::runtime_error(c.error); p=*c.project; anchored=c.cueId;
        auto d=addCue(p,1000000,"absolutny",1000000); if(!d.project) throw std::runtime_error(d.error); p=*d.project; absolute=d.cueId;
    }
};
}
class AnchorTest : public QObject {
    Q_OBJECT
private slots:
    void rateMoveReorder();
    void splitAndRemove();
    void fractionalAndPersistence();
    void invalidAnchor();
    void trimHideRestore();
    void windowWorkflow();
};
void AnchorTest::rateMoveReorder() {
    Fixture f; const auto original=f.p;
    auto pin=pinCue(f.p,f.anchored,f.clip); QVERIFY2(pin.project.has_value(),pin.error.c_str()); QVERIFY(f.p==original);
    f.p=*pin.project; QVERIFY(findCue(f.p,f.anchored)->anchor.has_value());
    QVERIFY((findCue(f.p,f.anchored)->anchor->sourceIn==PreciseTimeUs{1000000,{}})); QVERIFY((findCue(f.p,f.anchored)->anchor->sourceOut==PreciseTimeUs{2000000,{}}));
    auto rate=changeRate(f.p,f.clip,1,2); QVERIFY2(rate.project.has_value(),rate.error.c_str()); f.p=*rate.project;
    auto visible=visibleCueRange(f.p,*findCue(f.p,f.anchored)); QVERIFY(visible); QVERIFY((visible->start==PreciseTimeUs{2000000,{}})); QVERIFY((visible->end==PreciseTimeUs{4000000,{}}));
    auto absolute=visibleCueRange(f.p,*findCue(f.p,f.absolute)); QVERIFY(absolute); QVERIFY((absolute->start==PreciseTimeUs{1000000,{}})); QVERIFY((absolute->end==PreciseTimeUs{2000000,{}}));
    auto reorder=reorderClip(f.p,f.clip,{}); QVERIFY2(reorder.project.has_value(),reorder.error.c_str()); f.p=*reorder.project;
    visible=visibleCueRange(f.p,*findCue(f.p,f.anchored)); QVERIFY(visible); QVERIFY((visible->start==PreciseTimeUs{7000000,{}})); QVERIFY((visible->end==PreciseTimeUs{9000000,{}}));
    auto moved=moveClip(f.p,f.clip,{6000000,{}}); QVERIFY2(moved.project.has_value(),moved.error.c_str()); f.p=*moved.project;
    visible=visibleCueRange(f.p,*findCue(f.p,f.anchored)); QVERIFY(visible); QVERIFY((visible->start==PreciseTimeUs{8000000,{}})); QVERIFY((visible->end==PreciseTimeUs{10000000,{}}));
    auto unpin=unpinCue(f.p,f.anchored); QVERIFY2(unpin.project.has_value(),unpin.error.c_str()); QVERIFY(!findCue(*unpin.project,f.anchored)->anchor); auto detached=visibleCueRange(*unpin.project,*findCue(*unpin.project,f.anchored)); QVERIFY(detached); QVERIFY(*detached==*visible);
    qInfo()<<"Przypięcie, tempo, kolejność, ruch i odpięcie sprawdzone";
}
void AnchorTest::splitAndRemove() {
    Fixture f; auto pin=pinCue(f.p,f.anchored,f.clip); QVERIFY2(pin.project.has_value(),pin.error.c_str()); f.p=*pin.project;
    auto split=splitClip(f.p,f.clip,1500000); QVERIFY2(split.project.has_value(),split.error.c_str()); f.p=*split.project;
    QCOMPARE(f.p.cues.size(),std::size_t(3)); const Cue* left=findCue(f.p,f.anchored); QVERIFY(left && left->anchor); const Cue* right=nullptr;
    for(const auto& cue:f.p.cues) if(cue.id!=f.anchored && cue.id!=f.absolute) right=&cue;
    QVERIFY(right && right->anchor); QCOMPARE(right->anchor->clipId,split.rightVideoClipId); const Id rightId=right->id;
    auto l=visibleCueRange(f.p,*left), r=visibleCueRange(f.p,*right); QVERIFY(l && r); QVERIFY((l->start==PreciseTimeUs{1000000,{}})); QVERIFY((l->end==PreciseTimeUs{1500000,{}})); QVERIFY((r->start==PreciseTimeUs{1500000,{}})); QVERIFY((r->end==PreciseTimeUs{2000000,{}}));
    auto move=moveClip(f.p,split.rightVideoClipId,{11000000,{}}); QVERIFY2(move.project.has_value(),move.error.c_str()); f.p=*move.project;
    l=visibleCueRange(f.p,*findCue(f.p,f.anchored)); r=visibleCueRange(f.p,*findCue(f.p,rightId)); QVERIFY(l && r); QVERIFY((l->start==PreciseTimeUs{1000000,{}})); QVERIFY((r->start==PreciseTimeUs{11000000,{}})); QVERIFY((r->end==PreciseTimeUs{11500000,{}}));
    History history(f.p); const Project before=f.p; auto removed=removeClip(f.p,split.rightVideoClipId,false); QVERIFY2(removed.project.has_value(),removed.error.c_str()); QVERIFY(!findCue(*removed.project,rightId)); QVERIFY(findCue(*removed.project,f.anchored)); QVERIFY(findCue(*removed.project,f.absolute)); QVERIFY(history.apply(*removed.project).changed); auto undone=history.undo(); QVERIFY(undone && *undone==before); auto redone=history.redo(); QVERIFY(redone && *redone==*removed.project);
}
void AnchorTest::fractionalAndPersistence() {
    Fixture f; f.p.profile.fpsNum=30000; f.p.profile.fpsDen=1001;
    auto pin=pinCue(f.p,f.anchored,f.clip); QVERIFY2(pin.project.has_value(),pin.error.c_str());
    auto rate=changeRate(*pin.project,f.clip,3,2); QVERIFY2(rate.project.has_value(),rate.error.c_str());
    const auto* cue=findCue(*rate.project,f.anchored); QVERIFY(cue && cue->anchor); auto range=visibleCueRange(*rate.project,*cue); QVERIFY(range);
    QVERIFY((range->start==PreciseTimeUs{666666,Submicrosecond(2,3)})); QVERIFY((range->end==PreciseTimeUs{1333333,Submicrosecond(1,3)}));
    const QString dir=QDir(QString::fromUtf8(ANCHOR_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir)); const QString path=QDir(dir).filePath("anchor.montaz");
    auto disk=*rate.project; disk.sources[0].path=std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("silent.mp4").toStdWString());
    auto saved=ProjectJson::save(disk,path); QVERIFY2(bool(saved),qPrintable(saved.error)); auto loaded=ProjectJson::load(path); QVERIFY2(bool(loaded),qPrintable(loaded.error)); QVERIFY(loaded.project && *loaded.project==disk); auto again=visibleCueRange(*loaded.project,*findCue(*loaded.project,f.anchored)); QVERIFY(again && *again==*range);
    qInfo()<<"Ułamkowe tempo i ponowne otwarcie"<<path;
}
void AnchorTest::invalidAnchor() {
    Fixture f; const Project before=f.p; auto bad=pinCue(f.p,f.anchored,newId()); QVERIFY(!bad.project); QVERIFY(!bad.error.empty()); QVERIFY(f.p==before);
    const auto outside=pinCue(f.p,f.anchored,f.second); QVERIFY(!outside.project); QVERIFY(!outside.error.empty()); QVERIFY(f.p==before);
    auto invalid=f.p; auto* cue=const_cast<Cue*>(findCue(invalid,f.anchored)); QVERIFY(cue); cue->anchor=CueAnchor{newId(),{1000000,{}},{2000000,{}}}; QVERIFY(!validateProject(invalid).ok());
    cue->anchor=CueAnchor{f.clip,{2000000,{}},{1000000,{}}}; QVERIFY(!validateProject(invalid).ok());
    cue->anchor=CueAnchor{f.clip,{-1,{}},{1000000,{}}}; QVERIFY(!validateProject(invalid).ok());
}
void AnchorTest::trimHideRestore() {
    const QString fixture=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("silent.mp4"); const std::filesystem::path sourcePath(fixture.toStdWString());
    const auto source=montaz::media::probe(sourcePath); QVERIFY2(bool(source),source.error.c_str()); Project p; p.sources={source.source};
    const auto appended=appendSource(p,source.source.id); QVERIFY2(appended.project,appended.error.c_str());
    const auto cue=addCue(*appended.project,1000000,"anchored",1000000); QVERIFY2(cue.project,cue.error.c_str());
    const auto pin=pinCue(*cue.project,cue.cueId,appended.videoClipId); QVERIFY2(pin.project,pin.error.c_str());
    const auto anchor=*findCue(*pin.project,cue.cueId)->anchor;
    montaz::media::FrameIndex index(sourcePath); auto wait=[&](std::uint64_t id){QElapsedTimer timer;timer.start();while(timer.elapsed()<30000){auto r=index.takeResult();if(r && r->requestId==id)return *r;QTest::qWait(5);}throw std::runtime_error("Frame index timeout");};
    const auto first=wait(index.at(0)), end15=wait(index.at(14)), bound15=wait(index.boundaryAfter(14)),end45=wait(index.at(44)),bound45=wait(index.boundaryAfter(44)),last=wait(index.at(149)),boundLast=wait(index.boundaryAfter(149));
    QVERIFY(first.entry && first.entry->presentationUs && end15.entry && end15.entry->presentationUs && bound15.boundary && end45.entry && end45.entry->presentationUs && bound45.boundary && last.entry && last.entry->presentationUs && boundLast.boundary);
    const auto point=[](const montaz::media::FrameIndexEntry& e){return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};};
    const auto range=[&](const auto& out,const auto& end){return FrameRange{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,point(*first.entry),point(*out.entry),{end.boundary->pts,end.boundary->timeUs}};};
    const auto partial=trimClip(*pin.project,appended.videoClipId,{range(end45,bound45),true,true}); QVERIFY2(partial.project,partial.error.c_str());
    auto visible=visibleCueRange(*partial.project,*findCue(*partial.project,cue.cueId)); QVERIFY(visible); QVERIFY((visible->start==PreciseTimeUs{1000000,{}})); QVERIFY((visible->end==PreciseTimeUs{1500000,{}}));
    QVERIFY(*findCue(*partial.project,cue.cueId)->anchor==anchor);
    const auto hidden=trimClip(*partial.project,appended.videoClipId,{range(end15,bound15),true,true}); QVERIFY2(hidden.project,hidden.error.c_str());
    QVERIFY(!visibleCueRange(*hidden.project,*findCue(*hidden.project,cue.cueId))); QVERIFY(*findCue(*hidden.project,cue.cueId)->anchor==anchor);
    QCOMPARE(projectEndUs(*hidden.project),TimeUs(500000));
    const QString dir=QDir(QString::fromUtf8(ANCHOR_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir)); const QString path=QDir(dir).filePath("hidden-anchor.montaz");
    const auto saved=ProjectJson::save(*hidden.project,path); QVERIFY2(saved,qPrintable(saved.error)); const auto loaded=ProjectJson::load(path); QVERIFY2(loaded && loaded.project,qPrintable(loaded.error)); QVERIFY(*loaded.project==*hidden.project);
    QVERIFY(*findCue(*loaded.project,cue.cueId)->anchor==anchor); QVERIFY(!visibleCueRange(*loaded.project,*findCue(*loaded.project,cue.cueId)));
    const auto expanded=trimClip(*loaded.project,appended.videoClipId,{range(last,boundLast),true,true}); QVERIFY2(expanded.project,expanded.error.c_str());
    visible=visibleCueRange(*expanded.project,*findCue(*expanded.project,cue.cueId)); QVERIFY(visible); QVERIFY((visible->start==PreciseTimeUs{1000000,{}})); QVERIFY((visible->end==PreciseTimeUs{2000000,{}}));
    QCOMPARE(projectEndUs(*expanded.project),TimeUs(5000000)); QVERIFY(*findCue(*expanded.project,cue.cueId)->anchor==anchor);
    qInfo().noquote()<<"Partial, hidden, saved and restored anchored cue:"<<path;
}

void AnchorTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(ANCHOR_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine;engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(engine.rootObjects().size(),1);
    auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();
    auto* c=w->findChild<montaz::app::EditorController*>();QVERIFY(c);const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    c->importUrls({QUrl::fromLocalFile(fixtures.filePath("A.mp4")),QUrl::fromLocalFile(fixtures.filePath("B.mp4"))});QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);QCOMPARE(c->sourceModel()->rowCount(),2);
    auto sourceId=[&](int row){auto* m=c->sourceModel();return m->data(m->index(row,0),montaz::app::SourceModel::SourceIdRole).toString();};
    QVERIFY(c->appendSource(sourceId(0))); QVERIFY(c->appendSource(sourceId(1))); Id video; for(const auto& clip:c->project().clips)if(clip.track==TrackKind::Video && clip.startUs==0)video=clip.id; QVERIFY(!video.empty());
    const auto one=addCue(c->project(),1000000,"anchored",1000000); QVERIFY2(one.project,one.error.c_str()); const auto two=addCue(*one.project,1000000,"absolute",1000000); QVERIFY2(two.project,two.error.c_str());
    QString error; QVERIFY2(c->apply(*two.project,&error),qPrintable(error)); const auto baseline=c->project(); const Id cue=one.cueId,absolute=two.cueId;
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;find=[&](QQuickItem* root,const QString& name)->QQuickItem*{if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=find(child,name))return x;return nullptr;};
    auto named=[&](const char* name){return find(w->contentItem(),QString::fromLatin1(name));}; auto center=[](QQuickItem* item){return item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint();};
    auto click=[&](QQuickItem* item){QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(item));};
    QVERIFY(c->selectCue(QString::fromStdString(cue))); QTRY_VERIFY_WITH_TIMEOUT(find(w->contentItem(),QStringLiteral("cue_")+QString::fromStdString(cue)),5000); auto* item=find(w->contentItem(),QStringLiteral("cue_")+QString::fromStdString(cue)); click(item);
    auto* menu=named("cueMenuButton"); QVERIFY(menu && menu->isEnabled()); click(menu); QTRY_VERIFY_WITH_TIMEOUT(named("pinCueAction"),5000); click(named("pinCueAction"));
    QTRY_VERIFY_WITH_TIMEOUT(named("cueAnchorClipCombo") && named("pinCueButton"),5000); auto* combo=named("cueAnchorClipCombo"); QCOMPARE(combo->property("count").toInt(),2); QCOMPARE(combo->property("currentIndex").toInt(),0);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("wybor-ujecia.png"))); click(named("pinCueButton"));
    QTRY_VERIFY_WITH_TIMEOUT(findCue(c->project(),cue) && findCue(c->project(),cue)->anchor.has_value(),5000); QCOMPARE(findCue(c->project(),cue)->anchor->clipId,video);
    const auto pinned=c->project(); QVERIFY(c->undo()); QVERIFY(c->project()==baseline); QVERIFY(c->redo()); QVERIFY(c->project()==pinned);
    QVERIFY(c->selectClip(QString::fromStdString(video))); QTRY_VERIFY_WITH_TIMEOUT(named("videoRateField"),5000); auto* field=named("videoRateField"); field->forceActiveFocus();
    QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_0);QTest::keyClick(w,Qt::Key_Comma);QTest::keyClick(w,Qt::Key_5);QTest::keyClick(w,Qt::Key_Return);
    auto movedRange=[&](){const auto* current=findCue(c->project(),cue);if(!current)return false;const auto range=visibleCueRange(c->project(),*current);return range && range->start.wholeUs==2000000;}; QTRY_VERIFY_WITH_TIMEOUT(movedRange(),5000);
    auto anchored=visibleCueRange(c->project(),*findCue(c->project(),cue));auto fixed=visibleCueRange(c->project(),*findCue(c->project(),absolute)); QVERIFY(anchored && fixed);
    QVERIFY((anchored->start==PreciseTimeUs{2000000,{}})); QVERIFY((anchored->end==PreciseTimeUs{4000000,{}})); QVERIFY((fixed->start==PreciseTimeUs{1000000,{}})); QVERIFY((fixed->end==PreciseTimeUs{2000000,{}}));
    QVERIFY(c->requestPreview(2500000));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("przypiety-zwolniony.png")));
    QVERIFY(c->selectCue(QString::fromStdString(cue))); menu=named("cueMenuButton"); QVERIFY(menu);click(menu);QTRY_VERIFY_WITH_TIMEOUT(named("unpinCueAction"),5000); click(named("unpinCueAction"));
    QTRY_VERIFY_WITH_TIMEOUT(!findCue(c->project(),cue)->anchor,5000); QCOMPARE(findCue(c->project(),cue)->startUs,TimeUs(2000000)); QCOMPARE(findCue(c->project(),cue)->endUs,TimeUs(4000000));
    const auto unpinned=c->project(); QVERIFY(w->grabWindow().save(QDir(dir).filePath("odpiety.png"))); QVERIFY(c->undo()); QVERIFY(findCue(c->project(),cue)->anchor); QVERIFY(c->redo()); QVERIFY(c->project()==unpinned); QVERIFY(c->undo());
    const QString path=QDir(dir).filePath("anchor.montaz");const auto saved=ProjectJson::save(c->project(),path);QVERIFY2(saved,qPrintable(saved.error));
    montaz::app::EditorController reopened;montaz::app::DocumentController doc;doc.setEditor(&reopened);doc.openFile(QUrl::fromLocalFile(path));QTRY_VERIFY_WITH_TIMEOUT(!doc.busy() && reopened.project()==c->project(),30000);
    const auto* restored=findCue(reopened.project(),cue);QVERIFY(restored && restored->anchor);auto again=visibleCueRange(reopened.project(),*restored);QVERIFY(again && *again==*anchored);
    qInfo().noquote()<<"T48 pin, rate, unpin, history and reopen:"<<dir;w->close();
}

QTEST_MAIN(AnchorTest)
#include "tst_anchor.moc"
