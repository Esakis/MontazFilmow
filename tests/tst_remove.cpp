#include "app/EditorController.h"
#include "audio/AudioMixer.h"
#include "core/Append.h"
#include "core/Evaluate.h"
#include "core/History.h"
#include "core/Move.h"
#include "core/Remove.h"
#include "core/Trim.h"
#include "core/Validate.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <stdexcept>
#include <vector>

using namespace montaz;
using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;
namespace {
bool same(const Project& a, const Project& b) {
    return a.id==b.id && a.schemaVersion==b.schemaVersion && a.profile==b.profile
        && a.sources==b.sources && a.clips==b.clips && a.cues==b.cues && a.tracks==b.tracks;
}
const Clip* findClip(const Project& p, const Id& id) {
    for (const auto& c : p.clips) if (c.id==id) return &c;
    return nullptr;
}
const Clip* linked(const Project& p, const Clip& v) {
    for (const auto& c : p.clips)
        if (c.track==TrackKind::Original && c.linkId && c.linkId==v.linkId) return &c;
    return nullptr;
}
std::filesystem::path fixture(const char* name) {
    return std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)).toStdWString());
}
struct Setup {
    Project project; Id a,b,c,ba;
    Setup() {
        auto pa=media::probe(fixture("A.mp4")); auto pb=media::probe(fixture("B.mp4"));
        if (!pa || !pb) throw std::runtime_error("Brak testowych A.mp4 lub B.mp4");
        project.sources={pa.source,pb.source};
        auto x=appendSource(project,pa.source.id); if (!x) throw std::runtime_error(x.error); a=x.videoClipId; project=*x.project;
        x=appendSource(project,pb.source.id); if (!x) throw std::runtime_error(x.error); b=x.videoClipId; project=*x.project;
        x=appendSource(project,pa.source.id); if (!x) throw std::runtime_error(x.error); c=x.videoClipId; project=*x.project;
        auto* audio=linked(project,*findClip(project,b)); if (!audio) throw std::runtime_error("B nie ma audio"); ba=audio->id;
    }
};
QQuickItem* clipItem(QQuickItem* root, const Id& id) {
    if (root->objectName()==QStringLiteral("timelineClip") && root->property("clipId").toString()==QString::fromStdString(id) && root->isVisible()) return root;
    for (auto* child : root->childItems()) if (auto* found=clipItem(child,id)) return found;
    return nullptr;
}
QQuickItem* named(QQuickItem* root, const QString& name) {
    if (root->objectName()==name && root->isVisible()) return root;
    for (auto* child:root->childItems()) if (auto* found=named(child,name)) return found;
    return nullptr;
}
QPoint center(QQuickItem* item) { return item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint(); }
}

class RemoveTest : public QObject {
    Q_OBJECT
private slots:
    void model_data();
    void model();
    void independentAndCollision();
    void fractionalAndEarlierGap();
    void trimmedShiftAndUndo();
    void mediaBoundaries_data();
    void mediaBoundaries();
    void windowShortcut_data();
    void windowShortcut();
};

void RemoveTest::model_data() {
    QTest::addColumn<bool>("close"); QTest::addColumn<bool>("audio");
    QTest::newRow("delete-video") << false << false;
    QTest::newRow("delete-audio") << false << true;
    QTest::newRow("ripple-video") << true << false;
    QTest::newRow("ripple-audio") << true << true;
}
void RemoveTest::model() {
    QFETCH(bool,close); QFETCH(bool,audio); Setup f; const auto original=f.project;
    QCOMPARE(projectEndUs(original),TimeUs(15000000));
    const auto result=removeClip(original,audio ? f.ba : f.b,close);
    QVERIFY2(result.ok(),result.error.c_str()); QVERIFY(same(original,f.project));
    const auto& p=*result.project; QVERIFY(validateProject(p).ok());
    QVERIFY(!findClip(p,f.b)); QVERIFY(!findClip(p,f.ba));
    QVERIFY(findClip(p,f.a)); QVERIFY(findClip(p,f.c));
    QVERIFY(*findClip(p,f.a)==*findClip(original,f.a));
    QCOMPARE(findClip(p,f.c)->startUs,TimeUs(close ? 5000000 : 10000000));
    const auto* oldC=findClip(original,f.c); const auto* newC=findClip(p,f.c);
    auto expected=*oldC; expected.startUs=close ? 5000000 : 10000000;
    if (close && expected.trimTiming) expected.trimTiming->audioTimelineOrigin=addSignedPreciseTime(expected.trimTiming->audioTimelineOrigin,{-5000000,{}});
    QVERIFY(*newC==expected); QVERIFY(linked(p,*newC));
    QCOMPARE(linked(p,*newC)->startUs,newC->startUs); QVERIFY(p.sources==original.sources);
    QCOMPARE(projectEndUs(p),TimeUs(close ? 10000000 : 15000000));
    History history(original); QVERIFY(history.apply(p).changed);
    const auto undone=history.undo(); QVERIFY(undone && same(*undone,original)); QVERIFY(!history.canUndo());
    const auto redone=history.redo(); QVERIFY(redone && same(*redone,p));
}
void RemoveTest::independentAndCollision() {
    Setup f; auto independent=*linked(f.project,*findClip(f.project,f.a));
    independent.id=newId(); independent.linkId.reset(); independent.track=TrackKind::Voice; independent.startUs=2000000;
    f.project.clips.push_back(independent);
    auto music=independent; music.id=newId(); music.track=TrackKind::Music; music.startUs=3000000; f.project.clips.push_back(music);
    Cue cue; cue.startUs=2000000; cue.endUs=3000000; cue.text="Napis"; f.project.cues.push_back(cue);
    const auto original=f.project; QVERIFY(validateProject(original).ok());
    const auto removed=removeClip(original,f.b,true); QVERIFY2(removed.ok(),removed.error.c_str());
    QVERIFY(*findClip(*removed.project,independent.id)==independent); QVERIFY(*findClip(*removed.project,music.id)==music); QVERIFY(removed.project->cues==original.cues);
    const auto soundOnly=removeClip(original,independent.id,true); QVERIFY2(soundOnly.ok(),soundOnly.error.c_str());
    QVERIFY(!findClip(*soundOnly.project,independent.id));
    for (const auto& c : original.clips) if (c.track==TrackKind::Video) QVERIFY(*findClip(*soundOnly.project,c.id)==c);
    QVERIFY(!removeClip(original,"nieznany-uuid",true).ok()); QVERIFY(same(f.project,original));
    // A pre-existing gap after B contains independent Original audio.
    auto collision=original;
    auto moved=moveClip(collision,f.c,{15000000,{}}); QVERIFY2(moved.ok(),moved.error.c_str()); collision=*moved.project;
    auto obstacle=independent; obstacle.id=newId(); obstacle.track=TrackKind::Original; obstacle.startUs=10000000; collision.clips.push_back(obstacle);
    QVERIFY(validateProject(collision).ok()); const auto before=collision;
    const auto rejected=removeClip(collision,f.b,true); QVERIFY(!rejected.ok()); QVERIFY(!rejected.error.empty()); QVERIFY(same(collision,before));
    const auto last=removeClip(original,f.c,true); QVERIFY2(last.ok(),last.error.c_str()); QCOMPARE(findClip(*last.project,f.b)->startUs,TimeUs(5000000));
    Setup clean;
    auto one=removeClip(clean.project,clean.c,true); QVERIFY2(one.ok(),one.error.c_str());
    auto two=removeClip(*one.project,clean.b,true); QVERIFY2(two.ok(),two.error.c_str());
    auto empty=removeClip(*two.project,clean.a,true); QVERIFY2(empty.ok(),empty.error.c_str());
    QVERIFY(empty.project->clips.empty()); QCOMPARE(projectEndUs(*empty.project),TimeUs(0));
    auto r1=removeClip(original,f.c,true); QVERIFY2(r1.ok(),r1.error.c_str());
    auto r2=removeClip(*r1.project,f.b,true); QVERIFY2(r2.ok(),r2.error.c_str());
    auto r3=removeClip(*r2.project,f.a,true); QVERIFY2(r3.ok(),r3.error.c_str());
    QCOMPARE(r3.project->clips.size(),size_t(2));
    QVERIFY(*findClip(*r3.project,music.id)==music); QVERIFY(*findClip(*r3.project,independent.id)==independent);
    QVERIFY(r3.project->cues==original.cues);
}
void RemoveTest::fractionalAndEarlierGap() {
    Setup f;
    auto shifted=moveClip(f.project,f.c,{17000000,{}}); QVERIFY2(shifted.ok(),shifted.error.c_str());
    auto shiftedB=moveClip(*shifted.project,f.b,{7000000,{}}); QVERIFY2(shiftedB.ok(),shiftedB.error.c_str());
    auto shiftedC=moveClip(*shiftedB.project,f.c,{12000000,{}}); QVERIFY2(shiftedC.ok(),shiftedC.error.c_str());
    auto gapResult=removeClip(*shiftedC.project,f.ba,true); QVERIFY2(gapResult.ok(),gapResult.error.c_str());
    QCOMPARE(findClip(*gapResult.project,f.c)->startUs,TimeUs(7000000));
    QCOMPARE(findClip(*gapResult.project,f.a)->startUs,TimeUs(0));
    // A real indexed single frame lasts 1/30 s, preserving a pre-existing gap.
    media::FrameIndex index(fixture("B.mp4"));
    const auto wait=[&](std::uint64_t id) { QElapsedTimer timer; timer.start();
        while(timer.elapsed()<30000) { auto value=index.takeResult(); if(value && value->requestId==id) return *value; QTest::qWait(5); }
        throw std::runtime_error("Brak odpowiedzi indeksu"); };
    const auto first=wait(index.at(0)), end=wait(index.boundaryAfter(0));
    QVERIFY(first.entry && first.entry->presentationUs && end.boundary);
    const auto& entry=*first.entry;
    const SourceFramePoint point{entry.presentationIndex,entry.pts,entry.bestEffortTimestamp,*entry.presentationUs};
    const FrameRange range{entry.streamIndex,entry.timeBase.num,entry.timeBase.den,point,point,{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed=trimClip(f.project,f.b,{range,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto p=*trimmed.project; QVERIFY(validateProject(p).ok());
    const PreciseTimeUs duration{33333,Submicrosecond(1,3)};
    const auto expected=subtractPreciseTime({10000000,{}},duration);
    auto r=removeClip(p,f.ba,true); QVERIFY2(r.ok(),r.error.c_str());
    const auto* v=findClip(*r.project,f.c); QVERIFY(v); QVERIFY((PreciseTimeUs{v->startUs,v->startFraction}==expected));
    const auto* a=linked(*r.project,*v); QVERIFY(a); QVERIFY((PreciseTimeUs{a->startUs,a->startFraction}==expected));
    // The gap following the trimmed frame stays present after ripple.
    QVERIFY(subtractPreciseTime({v->startUs,v->startFraction},{5000000,{}})==subtractPreciseTime({5000000,{}},duration));
    History h(p); QVERIFY(h.apply(*r.project).changed); const auto undo=h.undo(); QVERIFY(undo && same(*undo,p));
}
void RemoveTest::trimmedShiftAndUndo() {
    Setup f; media::FrameIndex index(fixture("A.mp4"));
    const auto wait=[&](std::uint64_t id) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed()<30000) { auto result=index.takeResult(); if (result && result->requestId==id) return *result; QTest::qWait(5); }
        throw std::runtime_error("Brak odpowiedzi indeksu");
    };
    const auto first=wait(index.at(30)), last=wait(index.at(119)), end=wait(index.boundaryAfter(119));
    QVERIFY(first.entry && last.entry && end.boundary && first.entry->presentationUs && last.entry->presentationUs);
    const auto point=[](const media::FrameIndexEntry& e) { return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs}; };
    const FrameRange range{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,
                           point(*first.entry),point(*last.entry),{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed=trimClip(f.project,f.c,{range,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto original=*trimmed.project; const auto* oldVideo=findClip(original,f.c); QVERIFY(oldVideo && oldVideo->trimTiming);
    const auto* oldAudio=linked(original,*oldVideo); QVERIFY(oldAudio && oldAudio->trimTiming);
    const auto removed=removeClip(original,f.ba,true); QVERIFY2(removed.ok(),removed.error.c_str());
    const auto& p=*removed.project;
    for (const Clip* old : {oldVideo,oldAudio}) {
        const auto* now=findClip(p,old->id); QVERIFY(now && now->trimTiming);
        const auto delta=subtractPreciseTime({now->startUs,now->startFraction},{old->startUs,old->startFraction});
        QVERIFY(now->trimTiming->audioTimelineOrigin==addSignedPreciseTime(old->trimTiming->audioTimelineOrigin,delta));
        QVERIFY(now->trimTiming->sourceIn==old->trimTiming->sourceIn); QVERIFY(now->trimTiming->sourceOut==old->trimTiming->sourceOut);
        QVERIFY(now->trimTiming->frameIn==old->trimTiming->frameIn); QVERIFY(now->trimTiming->audioSourceOrigin==old->trimTiming->audioSourceOrigin);
        QVERIFY(now->trimTiming->audioSourceEnd==old->trimTiming->audioSourceEnd);
    }
    const auto* v=findClip(p,f.c); QVERIFY(v); QCOMPARE(v->startUs,oldVideo->startUs-5000000);
    audio::AudioMixer before(original), after(p); auto oldPcm=before.read(oldVideo->startUs*48000/1000000,48000);
    auto newPcm=after.read(v->startUs*48000/1000000,48000);
    QVERIFY2(bool(oldPcm),oldPcm.error.c_str()); QVERIFY2(bool(newPcm),newPcm.error.c_str()); QCOMPARE(oldPcm.samples,newPcm.samples);
    QVERIFY(std::any_of(newPcm.samples.begin(),newPcm.samples.end(),[](float x){return x>0.001f || x< -0.001f;}));
    ProjectEvaluator beforeVideo(original), afterVideo(p); media::VideoReader reader; QVERIFY(bool(reader.open(fixture("A.mp4"))));
    for (int offset : {0,45,89}) {
        auto b=beforeVideo.evaluateFrame(oldVideo->startUs*30/1000000+offset), a=afterVideo.evaluateFrame(v->startUs*30/1000000+offset);
        QVERIFY(a && a->video && b && b->video);
        auto x=media::readPlannedVideoFrame(reader,a->video->clip), y=media::readPlannedVideoFrame(reader,b->video->clip);
        QVERIFY2(x.frame,x.error.c_str()); QVERIFY2(y.frame,y.error.c_str()); QCOMPARE(x.frame->presentationIndex,y.frame->presentationIndex);
    }
    History history(original); QVERIFY(history.apply(p).changed); const auto restored=history.undo(); QVERIFY(restored && same(*restored,original));
    audio::AudioMixer undo(*restored); auto undoPcm=undo.read(oldVideo->startUs*48000/1000000,48000);
    QVERIFY2(bool(undoPcm),undoPcm.error.c_str()); QCOMPARE(undoPcm.samples,oldPcm.samples);
}
void RemoveTest::mediaBoundaries_data() { QTest::addColumn<bool>("close"); QTest::newRow("gap") << false; QTest::newRow("ripple") << true; }
void RemoveTest::mediaBoundaries() {
    QFETCH(bool,close); Setup f; const auto result=removeClip(f.project,f.b,close); QVERIFY2(result.ok(),result.error.c_str());
    ProjectEvaluator e(*result.project), reference(f.project);
    media::VideoReader reader; QVERIFY(bool(reader.open(fixture("A.mp4"))));
    const std::vector<int> frames=close ? std::vector<int>{0,75,149,150,225,299} : std::vector<int>{0,75,149,150,225,299,300,375,449};
    for (int n:frames) {
        auto p=e.evaluateFrame(n); QVERIFY(p);
        const bool gap=!close && n>=150 && n<300;
        if (gap) { QVERIFY(!p->video); QVERIFY(p->audio.empty()); continue; }
        QVERIFY(p->video); QCOMPARE(p->video->clip.clipId,n<150 ? f.a : f.c);
        auto actual=media::readPlannedVideoFrame(reader,p->video->clip); QVERIFY2(actual.frame,actual.error.c_str());
        auto prior=reference.evaluateFrame(n<150 ? n : (close ? n+150 : n)); QVERIFY(prior && prior->video);
        auto expected=media::readPlannedVideoFrame(reader,prior->video->clip); QVERIFY2(expected.frame,expected.error.c_str());
        QCOMPARE(actual.frame->presentationIndex,expected.frame->presentationIndex);
        const auto image=render::renderCpuFrame(*actual.frame,640,360), original=render::renderCpuFrame(*expected.frame,640,360);
        QCOMPARE(image.pixels,original.pixels);
    }
    if (!close) {
        for (int n=150;n<300;++n) {
            const auto plan=e.evaluateFrame(n); QVERIFY(plan && !plan->video && plan->audio.empty());
            const auto black=render::renderCpuFrame(*plan); QVERIFY(!black.pixels.empty());
            for (std::size_t i=0;i<black.pixels.size();i+=4) {
                QVERIFY(black.pixels[i]==0 && black.pixels[i+1]==0 && black.pixels[i+2]==0 && black.pixels[i+3]==255);
            }
        }
        qInfo()<<"150 wyrenderowanych czarnych klatek luki";
    }
    QVERIFY(!e.evaluateFrame(close ? 300 : 450));
    audio::AudioMixer mixer(*result.project), before(f.project);
    QCOMPARE(mixer.endSample(),std::int64_t(close ? 480000 : 720000));
    if (!close) {
        const auto silence=mixer.read(240000,240000); QVERIFY2(bool(silence),silence.error.c_str());
        QCOMPARE(silence.samples.size(),size_t(480000));
        QVERIFY(std::all_of(silence.samples.begin(),silence.samples.end(),[](float v){return v==0.0f;}));
        qInfo()<<"240000 ramek PCM stereo ciszy";
    }
    for (const auto sample : {std::int64_t(0),std::int64_t(120000),std::int64_t(239999),std::int64_t(240000),std::int64_t(360000),std::int64_t(479999),std::int64_t(480000)}) {
        auto got=mixer.read(sample,1); QVERIFY2(bool(got),got.error.c_str()); QCOMPARE(got.samples.size(),size_t(2));
        if ((!close && sample>=240000 && sample<480000) || (close && sample>=480000)) {
            QCOMPARE(got.samples[0],0.0f); QCOMPARE(got.samples[1],0.0f);
        } else {
            const auto source=close && sample>=240000 ? sample+240000 : sample;
            auto prior=before.read(source,1); QVERIFY2(bool(prior),prior.error.c_str()); QCOMPARE(got.samples,prior.samples);
        }
    }
    for (const std::int64_t start : (close ? std::vector<std::int64_t>{230400,249600} : std::vector<std::int64_t>{230400,489600})) {
        const auto actual=mixer.read(start,4800); QVERIFY2(bool(actual),actual.error.c_str());
        const auto referenceStart=close && start>=240000 ? start+240000 : start;
        const auto referencePcm=before.read(referenceStart,4800); QVERIFY2(bool(referencePcm),referencePcm.error.c_str());
        QCOMPARE(actual.samples,referencePcm.samples);
        for (int channel=0;channel<2;++channel) {
            const auto amplitude=[&](double hz) { double re=0, im=0; for(int i=0;i<4800;++i) {
                const double angle=2*std::numbers::pi*hz*i/48000.0;
                re+=actual.samples[2*i+channel]*std::cos(angle); im+=actual.samples[2*i+channel]*std::sin(angle);
            } return 2*std::hypot(re,im)/4800.0; };
            const auto tone=amplitude(440), other=amplitude(880);
            qInfo()<<"Granica"<<start<<"kanal"<<channel<<"440 Hz"<<tone<<"880 Hz"<<other;
            QVERIFY(tone>0.015 && tone>other*2);
        }
    }
}
void RemoveTest::windowShortcut_data() {
    QTest::addColumn<bool>("close"); QTest::addColumn<bool>("menu");
    QTest::newRow("delete") << false << false; QTest::newRow("shift-delete") << true << false;
    QTest::newRow("menu-delete") << false << true; QTest::newRow("menu-ripple") << true << true;
}
void RemoveTest::windowShortcut() {
    QFETCH(bool,close); QFETCH(bool,menu); const QString dir=QDir(QString::fromUtf8(REMOVE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    qInfo().noquote()<<"Zrzuty T36:"<<dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    const auto empty=c->project(); QTest::keyClick(w,Qt::Key_Delete); QTest::keyClick(w,Qt::Key_Delete,Qt::ShiftModifier); QVERIFY(same(c->project(),empty));
    c->importUrls({QUrl::fromLocalFile(QString::fromStdWString(fixture("A.mp4").wstring())),QUrl::fromLocalFile(QString::fromStdWString(fixture("B.mp4").wstring()))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    auto id=[&](int row) { auto* m=c->sourceModel(); return m->data(m->index(row,0),SourceModel::SourceIdRole).toString(); };
    QVERIFY(c->appendSource(id(0))); QVERIFY(c->appendSource(id(1))); QVERIFY(c->appendSource(id(0)));
    const Project original=c->project(); std::vector<Clip> videos; for (const auto& clip:original.clips) if (clip.track==TrackKind::Video) videos.push_back(clip);
    std::sort(videos.begin(),videos.end(),[](const Clip& a,const Clip& b){return a.startUs<b.startUs;}); QCOMPARE(videos.size(),size_t(3));
    auto* item=clipItem(w->contentItem(),videos[1].id); QVERIFY(item);
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
    QTRY_COMPARE(c->selectedClipId(),QString::fromStdString(videos[1].id));
    QQmlComponent textInput(&engine); textInput.setData("import QtQuick\nTextInput { width: 120; height: 30; text: 'abcd'; z: 10000 }",QUrl());
    QObject* textObject=textInput.create(); QVERIFY2(textObject,qPrintable(textInput.errorString()));
    auto* textItem=qobject_cast<QQuickItem*>(textObject); QVERIFY(textItem); textItem->setParent(w->contentItem()); textItem->setParentItem(w->contentItem());
    textItem->forceActiveFocus(); QTRY_VERIFY(textItem->hasActiveFocus());
    QTest::keyClick(w,Qt::Key_Home); QTest::keyClick(w,Qt::Key_Delete);
    QCOMPARE(textItem->property("text").toString(),QStringLiteral("bcd")); QVERIFY(same(c->project(),original));
    QTest::keyClick(w,Qt::Key_Delete,Qt::ShiftModifier); QVERIFY(same(c->project(),original));
    textItem->setVisible(false); textItem->deleteLater();
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(item));
    if (menu) {
        auto* button=named(w->contentItem(),QStringLiteral("removeMenuButton")); QVERIFY2(button,"Brak removeMenuButton w QML");
        QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(button));
        QQuickItem* option=nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((option=named(w->contentItem(),close ? QStringLiteral("removeAndCloseGapAction") : QStringLiteral("removeClipAction")))!=nullptr,5000);
        QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("menu.png"))));
        QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(option));
    } else QTest::keyClick(w,Qt::Key_Delete,close ? Qt::ShiftModifier : Qt::NoModifier);
    QTRY_VERIFY_WITH_TIMEOUT(!findClip(c->project(),videos[1].id),5000);
    QVERIFY(c->selectedClipId().isEmpty() || findClip(c->project(),c->selectedClipId().toStdString()));
    QCOMPARE(projectEndUs(c->project()),TimeUs(close ? 10000000 : 15000000));
    QCOMPARE(findClip(c->project(),videos[2].id)->startUs,TimeUs(close ? 5000000 : 10000000));
    c->showFilm(); QVERIFY(c->requestPreview(7000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameGeneration()==c->requestGeneration() && c->frameRevision()==c->documentRevision(),30000);
    const auto image=c->previewImage(); QVERIFY(!image.isNull()); const auto color=image.pixelColor(image.width()/2,image.height()/2);
    QVERIFY(color.isValid() && color.alpha()==255);
    if (close) QVERIFY(color.red()>160 && color.green()<90 && color.blue()<90);
    else {
        QVERIFY(color.red()<10 && color.green()<10 && color.blue()<10);
        auto* label=named(w->contentItem(),QStringLiteral("previewFrameSource")); QVERIFY(label);
        QTRY_COMPARE_WITH_TIMEOUT(label->property("text").toString(),QStringLiteral("Przerwa"),5000);
    }
    QTest::qWait(150);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("usunieto.png"))));
    auto state=[&](const char* when){auto* focus=w->activeFocusItem(); qInfo()<<"Undo diagnostic"<<when<<"active"<<w->isActive()<<"focus"<<(focus?focus->objectName():QStringLiteral("<none>"))<<"canUndo"<<c->canUndo()<<"playing"<<c->playing()<<"revision"<<c->documentRevision();};
    state("before activation"); if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000)); state("before key");
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTest::qWait(100); state("after key"); QTRY_VERIFY_WITH_TIMEOUT(same(c->project(),original),5000);
    state("redo before activation"); if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000)); state("redo before key");
    QTest::keyClick(w,Qt::Key_Y,Qt::ControlModifier); QTest::qWait(100); state("redo after key"); QTRY_VERIFY_WITH_TIMEOUT(!findClip(c->project(),videos[1].id),5000);
    QVERIFY(c->selectedClipId().isEmpty() || findClip(c->project(),c->selectedClipId().toStdString()));
    w->close();
}
QTEST_MAIN(RemoveTest)
#include "tst_remove.moc"
