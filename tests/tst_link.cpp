#include "audio/AudioMixer.h"
#include "core/Evaluate.h"
#include "app/EditorController.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <functional>
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "core/Append.h"
#include "core/History.h"
#include "core/Link.h"
#include "core/Move.h"
#include "core/Remove.h"
#include "core/Split.h"
#include "core/Trim.h"
#include "core/Validate.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "storage/ProjectJson.h"
#include <QDir>
#include <QElapsedTimer>
#include <QTest>
#include <QUuid>
#include <filesystem>
#include <stdexcept>

using namespace montaz;
using namespace montaz::core;
namespace {
const Clip* clip(const Project& p, const Id& id) {
    for (const auto& c : p.clips) if (c.id == id) return &c;
    return nullptr;
}
const Clip* partner(const Project& p, const Clip& v) {
    for (const auto& c : p.clips)
        if (c.track == TrackKind::Original && v.linkId && c.linkId == v.linkId) return &c;
    return nullptr;
}
std::filesystem::path fixture(const char* name) {
    return std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)).toStdWString());
}
struct Setup {
    Project p; Id a, b, audio;
    Setup() {
        auto x = media::probe(fixture("A.mp4")); auto y = media::probe(fixture("B.mp4"));
        if (!x || !y) throw std::runtime_error("Brak syntetycznych A.mp4 i B.mp4");
        p.sources = {x.source, y.source};
        auto first = appendSource(p, x.source.id);
        if (!first) throw std::runtime_error(first.error);
        p = *first.project; a = first.videoClipId;
        auto second = appendSource(p, y.source.id);
        if (!second) throw std::runtime_error(second.error);
        p = *second.project; b = second.videoClipId;
        auto* sound = partner(p, *clip(p, a));
        if (!sound) throw std::runtime_error("Brak pary A");
        audio = sound->id;
    }
};
}
class LinkTest : public QObject {
    Q_OBJECT
private slots:
    void lifecycle();
    void rejected_data();
    void rejected();
    void indexedTrimSplit();
    void persistence();
    void mediaUnchanged();
    void windowWorkflow();
};
void LinkTest::lifecycle() {
    Setup f;
    auto music = *clip(f.p, f.audio); music.id = newId(); music.linkId.reset(); music.track = TrackKind::Music;
    auto voice = music; voice.id = newId(); voice.track = TrackKind::Voice;
    f.p.clips.push_back(music); f.p.clips.push_back(voice);
    QVERIFY(validateProject(f.p).ok()); const auto before = f.p;
    const auto unlinked = unlinkClips(before, f.audio);
    QVERIFY2(unlinked.project.has_value(), unlinked.error.c_str());
    QVERIFY(before == f.p); auto detached = *unlinked.project;
    auto v = *clip(before, f.a); auto a = *clip(before, f.audio);
    v.linkId.reset(); a.linkId.reset();
    QVERIFY(*clip(detached, f.a) == v); QVERIFY(*clip(detached, f.audio) == a);
    QVERIFY(*clip(detached, music.id) == music); QVERIFY(*clip(detached, voice.id) == voice);
    History history(before); QVERIFY(history.apply(detached).changed);
    const auto moved = moveClip(detached, f.audio, {11000000,{}});
    QVERIFY2(moved.project.has_value(), moved.error.c_str());
    QVERIFY(*clip(*moved.project, f.a) == v);
    QVERIFY(history.apply(*moved.project).changed);
    const auto undoMove = history.undo(); QVERIFY(undoMove && *undoMove == detached);
    const auto redoMove = history.redo(); QVERIFY(redoMove && *redoMove == *moved.project);
    QVERIFY(history.undo().has_value());
    const auto removed = removeClip(detached, f.audio, false);
    QVERIFY2(removed.project.has_value(), removed.error.c_str());
    QVERIFY(!clip(*removed.project, f.audio)); QVERIFY(*clip(*removed.project, f.a) == v);
    QVERIFY(history.apply(*removed.project).changed);
    const auto undoRemove = history.undo(); QVERIFY(undoRemove && *undoRemove == detached);
    const auto linked = linkClips(detached, f.audio, f.a);
    QVERIFY2(linked.project.has_value(), linked.error.c_str());
    const auto* lv = clip(*linked.project, f.a); const auto* la = clip(*linked.project, f.audio);
    QVERIFY(lv && la && lv->linkId && lv->linkId == la->linkId);
    auto expectedV = v; auto expectedA = a; expectedV.linkId = lv->linkId; expectedA.linkId = lv->linkId;
    QVERIFY(*lv == expectedV); QVERIFY(*la == expectedA);
    QVERIFY(history.apply(*linked.project).changed); QVERIFY(!history.canRedo());
    auto back = history.undo(); QVERIFY(back && *back == detached);
    auto forward = history.redo(); QVERIFY(forward && *forward == *linked.project);
    const auto split = splitClip(*linked.project, f.a, 2020000);
    QVERIFY2(split.project.has_value(), split.error.c_str());
    QCOMPARE(split.project->clips.size(), linked.project->clips.size() + size_t(2));
    const auto* right = clip(*split.project, split.rightVideoClipId); QVERIFY(right);
    QVERIFY(partner(*split.project, *right)); QVERIFY(partner(*split.project, *clip(*split.project, f.a)));
    QVERIFY(*clip(*split.project, music.id) == music); QVERIFY(*clip(*split.project, voice.id) == voice);
    qInfo() << "Rozłączenie, ruch, usunięcie, historia i podział pary: UUID zachowane";
}
void LinkTest::rejected_data() {
    QTest::addColumn<int>("kind");
    QTest::newRow("zrodlo") << 0; QTest::newRow("poczatek") << 1;
    QTest::newRow("tempo") << 2; QTest::newRow("zakres") << 3;
    QTest::newRow("ulamek") << 4;
}
void LinkTest::rejected() {
    QFETCH(int, kind); Setup f;
    const auto shifted = moveClip(f.p, f.b, {7000000,{}});
    QVERIFY2(shifted.project.has_value(), shifted.error.c_str()); f.p = *shifted.project;
    auto result = unlinkClips(f.p, f.a); QVERIFY2(result.project.has_value(), result.error.c_str());
    auto p = *result.project;
    for (auto& c : p.clips) if (c.id == f.audio) {
        switch (kind) {
        case 0: c.sourceId = clip(p, f.b)->sourceId; break;
        case 1: c.startUs += 1; break;
        case 2: c.rateNum = 2; break;
        case 3: c.inUs += 1; break;
        case 4: c.startFraction = Submicrosecond(1, 3); break;
        }
    }
    QVERIFY(validateProject(p).ok());
    const auto snapshot = p;
    const auto reason = linkClipsError(p, f.a, f.audio);
    QVERIFY2(!reason.empty(), "Brak konkretnego powodu odmowy");
    const QString message = QString::fromStdString(reason).toLower();
    const QStringList words{QStringLiteral("\u017ar\u00f3de\u0142"), QStringLiteral("pocz\u0105t"), QStringLiteral("tempo"), QStringLiteral("granic"), QStringLiteral("pocz\u0105t")};
    QVERIFY2(message.contains(words.at(kind)), qPrintable(message));
    const auto rejected = linkClips(p, f.a, f.audio);
    QVERIFY(!rejected.project.has_value()); QVERIFY(!rejected.error.empty());
    QVERIFY(p == snapshot); QVERIFY(clip(p, f.a)); QVERIFY(clip(p, f.audio));
    qInfo().noquote() << QTest::currentDataTag() << QString::fromStdString(rejected.error);
}
void LinkTest::indexedTrimSplit() {
    Setup f; media::FrameIndex index(fixture("A.mp4"));
    const auto wait = [&](std::uint64_t id) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 30000) { auto r = index.takeResult(); if (r && r->requestId == id) return *r; QTest::qWait(5); }
        throw std::runtime_error("Brak odpowiedzi indeksu");
    };
    const auto first = wait(index.at(30)), last = wait(index.at(119)), end = wait(index.boundaryAfter(119));
    QVERIFY(first.entry && last.entry && end.boundary && first.entry->presentationUs && last.entry->presentationUs);
    const auto point = [](const media::FrameIndexEntry& e) { return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs}; };
    const FrameRange range{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,
                           point(*first.entry),point(*last.entry),{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed = trimClip(f.p, f.a, {range,true,true}); QVERIFY2(trimmed.project.has_value(), trimmed.error.c_str());
    QCOMPARE(clip(*trimmed.project,f.a)->startUs, TimeUs(1000000));
    QCOMPARE(clip(*trimmed.project,f.a)->inUs, TimeUs(1000000));
    const auto trimmedSound=partner(*trimmed.project,*clip(*trimmed.project,f.a)); QVERIFY(trimmedSound);
    const auto trimmedUnlinked=unlinkClips(*trimmed.project,f.a); QVERIFY2(trimmedUnlinked.project,trimmedUnlinked.error.c_str());
    const auto trimmedRelinked=linkClips(*trimmedUnlinked.project,f.a,trimmedSound->id); QVERIFY2(trimmedRelinked.project,trimmedRelinked.error.c_str());
    auto trimmedVideoExpected=*clip(*trimmed.project,f.a); auto trimmedAudioExpected=*trimmedSound;
    trimmedVideoExpected.linkId=clip(*trimmedRelinked.project,f.a)->linkId; trimmedAudioExpected.linkId=trimmedVideoExpected.linkId;
    QVERIFY(*clip(*trimmedRelinked.project,f.a)==trimmedVideoExpected); QVERIFY(*clip(*trimmedRelinked.project,trimmedSound->id)==trimmedAudioExpected);
    const auto split = splitClip(*trimmedRelinked.project, f.a, 1020000); QVERIFY2(split.project.has_value(), split.error.c_str());
    const auto* right = clip(*split.project, split.rightVideoClipId); QVERIFY(right && right->frameRange && right->trimTiming);
    const auto* sound = partner(*split.project, *right); QVERIFY(sound && sound->frameRange && sound->trimTiming);
    const Id rightId = right->id, soundId = sound->id;
    const auto detached = unlinkClips(*split.project, rightId); QVERIFY2(detached.project.has_value(), detached.error.c_str());
    const auto relinked = linkClips(*detached.project, rightId, soundId); QVERIFY2(relinked.project.has_value(), relinked.error.c_str());
    auto v = *right; auto a = *sound; v.linkId = clip(*relinked.project,rightId)->linkId; a.linkId = v.linkId;
    QVERIFY(*clip(*relinked.project,rightId) == v); QVERIFY(*clip(*relinked.project,soundId) == a);
    QCOMPARE(right->startUs, TimeUs(1020000)); QCOMPARE(sound->startUs, TimeUs(1020000));
    QCOMPARE(right->inUs, TimeUs(1020000)); QCOMPARE(sound->inUs, TimeUs(1020000));
    QCOMPARE(right->trimTiming->sourceIn.wholeUs, TimeUs(1020000)); QCOMPARE(sound->trimTiming->sourceIn.wholeUs, TimeUs(1020000));
    QCOMPARE(right->trimTiming->sourceIn.fraction.numerator(), 0u);
    QCOMPARE(right->outUs, TimeUs(4000000)); QCOMPARE(sound->outUs, TimeUs(4000000));
    QVERIFY(right->startFraction == sound->startFraction);
    qInfo() << "Exact split" << right->startUs << right->startFraction.numerator() << "/" << right->startFraction.denominator()
            << "source range" << right->inUs << right->outUs;
    const QString dir=QDir(QString::fromUtf8(LINK_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir)); const QString path=QDir(dir).filePath("trim-split.montaz");
    auto saved=storage::ProjectJson::save(*relinked.project,path); QVERIFY2(saved,qPrintable(saved.error));
    auto loaded=storage::ProjectJson::load(path); QVERIFY2(loaded && loaded.project,qPrintable(loaded.error));
    QVERIFY(*loaded.project==*relinked.project);
    QVERIFY(*clip(*loaded.project,rightId)==v); QVERIFY(*clip(*loaded.project,soundId)==a);
    for (qint64 pos : {qint64(47000),qint64(48960),qint64(50000),qint64(100000)}) {
        audio::AudioMixer before(*split.project), after(*relinked.project), restored(*loaded.project);
        const auto x=before.read(pos,1024), y=after.read(pos,1024), z=restored.read(pos,1024);
        QVERIFY2(bool(x),x.error.c_str()); QVERIFY2(bool(y),y.error.c_str()); QVERIFY2(bool(z),z.error.c_str());
        QCOMPARE(x.samples,y.samples); QCOMPARE(x.samples,z.samples);
    }
    ProjectEvaluator beforeVideo(*split.project), afterVideo(*relinked.project), restoredVideo(*loaded.project);
    media::VideoReader reader; QVERIFY(bool(reader.open(fixture("A.mp4"))));
    const auto gap=beforeVideo.evaluateFrame(29); QVERIFY(gap && !gap->video);
    for (int n : {30,31,32,60}) {
        const auto b=beforeVideo.evaluateFrame(n), a=afterVideo.evaluateFrame(n), r=restoredVideo.evaluateFrame(n);
        QVERIFY(b && b->video && a && a->video && r && r->video);
        const auto x=media::readPlannedVideoFrame(reader,b->video->clip), y=media::readPlannedVideoFrame(reader,a->video->clip), z=media::readPlannedVideoFrame(reader,r->video->clip);
        QVERIFY2(x.frame,x.error.c_str()); QVERIFY2(y.frame,y.error.c_str()); QVERIFY2(z.frame,z.error.c_str());
        QCOMPARE(x.frame->presentationIndex,y.frame->presentationIndex); QCOMPARE(x.frame->presentationIndex,z.frame->presentationIndex);
        const auto bx=render::renderCpuFrame(*x.frame,640,360), by=render::renderCpuFrame(*y.frame,640,360), bz=render::renderCpuFrame(*z.frame,640,360);
        QCOMPARE(bx.pixels,by.pixels); QCOMPARE(bx.pixels,bz.pixels);
    }
    qInfo().noquote() << "Trimmed and split pair saved; PCM and frames compared:" << path;

    qInfo() << "FrameRange po trimie i cięciu wewnątrz klatki: zachowane metadane i UUID";
}
void LinkTest::persistence() {
    Setup f; const auto detached = unlinkClips(f.p, f.a); QVERIFY2(detached.project.has_value(), detached.error.c_str());
    const auto linked = linkClips(*detached.project, f.a, f.audio); QVERIFY2(linked.project.has_value(), linked.error.c_str());
    const auto removed = removeClip(*detached.project, f.audio, false); QVERIFY2(removed.project.has_value(), removed.error.c_str());
    const QString dir = QDir(QString::fromUtf8(LINK_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    int n = 0;
    for (const Project* p : {&*detached.project, &*linked.project, &*removed.project}) {
        const QString path = QDir(dir).filePath(QString::number(n++) + QStringLiteral(".montaz"));
        const auto saved = storage::ProjectJson::save(*p, path); QVERIFY2(saved, qPrintable(saved.error));
        const auto loaded = storage::ProjectJson::load(path); QVERIFY2(loaded && loaded.project, qPrintable(loaded.error));
        QVERIFY(*loaded.project == *p);
    }
    qInfo().noquote() << "Zapis i odczyt:" << dir;
}
void LinkTest::mediaUnchanged() {
    Setup f;
    const auto detached = unlinkClips(f.p, f.a); QVERIFY2(detached.project.has_value(), detached.error.c_str());
    const auto linked = linkClips(*detached.project, f.a, f.audio); QVERIFY2(linked.project.has_value(), linked.error.c_str());
    audio::AudioMixer original(f.p), unlinked(*detached.project), relinked(*linked.project);
    for (const qint64 sample : {qint64(0), qint64(48000), qint64(192000), qint64(288000)}) {
        const auto a = original.read(sample,4096), b = unlinked.read(sample,4096), c = relinked.read(sample,4096);
        QVERIFY2(bool(a),a.error.c_str()); QVERIFY2(bool(b),b.error.c_str()); QVERIFY2(bool(c),c.error.c_str());
        QCOMPARE(a.samples,b.samples); QCOMPARE(a.samples,c.samples);
    }
    ProjectEvaluator originalVideo(f.p), unlinkedVideo(*detached.project), relinkedVideo(*linked.project);
    for (const int frame : {0, 30, 75, 149, 150, 200, 299}) {
        media::VideoReader reader; QVERIFY(bool(reader.open(fixture(frame < 150 ? "A.mp4" : "B.mp4"))));
        const auto a = originalVideo.evaluateFrame(frame), b = unlinkedVideo.evaluateFrame(frame), c = relinkedVideo.evaluateFrame(frame);
        QVERIFY(a && a->video && b && b->video && c && c->video);
        const auto x = media::readPlannedVideoFrame(reader,a->video->clip);
        const auto y = media::readPlannedVideoFrame(reader,b->video->clip);
        const auto z = media::readPlannedVideoFrame(reader,c->video->clip);
        QVERIFY2(x.frame,x.error.c_str()); QVERIFY2(y.frame,y.error.c_str()); QVERIFY2(z.frame,z.error.c_str());
        QCOMPARE(x.frame->presentationIndex,y.frame->presentationIndex); QCOMPARE(x.frame->presentationIndex,z.frame->presentationIndex);
        const auto px = render::renderCpuFrame(*x.frame,640,360), py = render::renderCpuFrame(*y.frame,640,360), pz = render::renderCpuFrame(*z.frame,640,360);
        QCOMPARE(px.pixels,py.pixels); QCOMPARE(px.pixels,pz.pixels);
    }
    qInfo() << "Compared PCM and pixels before unlink, after unlink and after link";
}
void LinkTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(LINK_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "T42 okno:" << dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c=w->findChild<app::EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(QString::fromStdWString(fixture("A.mp4").wstring())),QUrl::fromLocalFile(QString::fromStdWString(fixture("B.mp4").wstring()))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    auto id=[&](int i){auto* m=c->sourceModel(); return m->data(m->index(i,0),app::SourceModel::SourceIdRole).toString();};
    QVERIFY(c->appendSource(id(0))); QVERIFY(c->appendSource(id(1)));
    const Project initial=c->project(); const Clip* first=nullptr;
    for (const auto& entry:initial.clips) if(entry.track==TrackKind::Video && entry.startUs==0) first=&entry;
    QVERIFY(first); const Id videoId=first->id; const auto* a=partner(initial,*first); QVERIFY(a); const Id audioId=a->id;
    std::function<QQuickItem*(QQuickItem*,const std::function<bool(QQuickItem*)>&)> find;
    find=[&](QQuickItem* root,const std::function<bool(QQuickItem*)>& pred)->QQuickItem* {if(!root)return nullptr; if(pred(root))return root; for(auto* child:root->childItems()) if(auto* x=find(child,pred))return x; return nullptr;};
    auto named=[&](const QString& name){return find(w->contentItem(),[&](QQuickItem* x){return x->objectName()==name && x->isVisible();});};
    auto tile=[&](const Id& cid){return find(w->contentItem(),[&](QQuickItem* x){return x->objectName()==QStringLiteral("timelineClip") && x->isVisible() && x->property("clipId").toString()==QString::fromStdString(cid);});};
    auto center=[](QQuickItem* x){return x->mapToScene(QPointF(x->width()/2,x->height()/2)).toPoint();};
    auto click=[&](QQuickItem* x){QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(x));};
    auto choose=[&](const Id& cid){auto* t=tile(cid); if(!t)return false; click(t); return true;};
    auto openMenu=[&](){auto* button=named(QStringLiteral("linkMenuButton")); if(!button || !button->isEnabled())return false; click(button); return true;};
    QTRY_VERIFY_WITH_TIMEOUT(tile(videoId),5000); QVERIFY(choose(videoId)); QVERIFY(openMenu());
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("unlinkClipAction")),5000); click(named(QStringLiteral("unlinkClipAction")));
    QTRY_VERIFY_WITH_TIMEOUT(clip(c->project(),videoId) && !clip(c->project(),videoId)->linkId,5000);
    const Project detached=c->project(); QVERIFY(!clip(detached,audioId)->linkId);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("rozlaczone.png")));
    auto* audioTile=tile(audioId); QVERIFY(audioTile); const QPoint from=center(audioTile), to=from+QPoint(520,0);
    QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from); for(int n=1;n<=8;++n) QTest::mouseMove(w,from+(to-from)*n/8,30); QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to);
    QTRY_VERIFY_WITH_TIMEOUT(clip(c->project(),audioId) && clip(c->project(),audioId)->startUs>=9900000,5000);
    const Project moved=c->project(); QVERIFY(*clip(moved,videoId)==*clip(detached,videoId));
    QVERIFY(choose(videoId)); QVERIFY(openMenu()); QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("linkClipsAction")),5000); click(named(QStringLiteral("linkClipsAction")));
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("linkCandidatePicker")),5000);
    auto* picker=named(QStringLiteral("linkCandidatePicker"));
    const auto candidates=c->linkCandidates(QString::fromStdString(videoId)); int candidateIndex=-1;
    for (int i=0;i<candidates.size();++i) if(candidates[i].toMap().value(QStringLiteral("id")).toString()==QString::fromStdString(audioId)) candidateIndex=i;
    QVERIFY(candidateIndex>=0); QVERIFY(picker->setProperty("currentIndex",candidateIndex));
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("linkCandidateError")),5000);
    auto* err=named(QStringLiteral("linkCandidateError")); QVERIFY(err->property("text").toString().contains(QStringLiteral("Pocz\u0105tki"),Qt::CaseInsensitive));
    auto* confirm=named(QStringLiteral("confirmLinkButton")); QVERIFY(confirm && !confirm->isEnabled()); QVERIFY(c->project()==moved);
    qInfo().noquote() << "Odmowa:" << err->property("text").toString(); QVERIFY(w->grabWindow().save(QDir(dir).filePath("niedopasowana-para.png")));
    auto* cancel=named(QStringLiteral("cancelLinkButton")); QVERIFY(cancel); click(cancel);
    QVERIFY(c->undo()); QTRY_VERIFY_WITH_TIMEOUT(c->project()==detached,5000);
    QVERIFY(choose(audioId)); QTest::keyClick(w,Qt::Key_Delete);
    QTRY_VERIFY_WITH_TIMEOUT(!clip(c->project(),audioId),5000); QVERIFY(*clip(c->project(),videoId)==*clip(detached,videoId));
    QVERIFY(c->undo()); QTRY_VERIFY_WITH_TIMEOUT(c->project()==detached,5000);
    QVERIFY(choose(videoId)); QVERIFY(openMenu()); QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("linkClipsAction")),5000); click(named(QStringLiteral("linkClipsAction")));
    QTRY_VERIFY_WITH_TIMEOUT(named(QStringLiteral("confirmLinkButton")) && named(QStringLiteral("confirmLinkButton"))->isEnabled(),5000); click(named(QStringLiteral("confirmLinkButton")));
    QTRY_VERIFY_WITH_TIMEOUT(clip(c->project(),videoId)->linkId.has_value(),5000); const Project linked=c->project();
    QVERIFY(clip(linked,audioId)->linkId==clip(linked,videoId)->linkId);
    auto* t=tile(videoId); QVERIFY(t); const QPoint splitPoint=t->mapToScene(QPointF(104,t->height()/2)).toPoint(); QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,splitPoint);
    QTRY_VERIFY_WITH_TIMEOUT(c->canSplitSelectedClip(),30000);
    QTest::keyClick(w,Qt::Key_S); QTRY_COMPARE_WITH_TIMEOUT(c->project().clips.size(),linked.clips.size()+2,5000);
    QVERIFY(partner(c->project(),*clip(c->project(),videoId))); qInfo() << "Split after linking, clip count" << c->project().clips.size();
    QTest::qWait(500); QVERIFY(w->grabWindow().save(QDir(dir).filePath("polaczone-podzielone.png"))); w->close();
}

QTEST_MAIN(LinkTest)
#include "tst_link.moc"
