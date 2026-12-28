#include "core/Append.h"
#include "core/ChangeRate.h"
#include "core/Evaluate.h"
#include "core/History.h"
#include "core/Link.h"
#include "core/Remove.h"
#include "core/Trim.h"
#include "media/Probe.h"
#include "media/FrameIndex.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "app/EditorController.h"
#include "app/DocumentController.h"
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QElapsedTimer>
#include <QImage>
#include <functional>
#include <filesystem>
#include <cstdlib>
#include "core/Split.h"
#include "core/Validate.h"
#include "storage/ProjectJson.h"

#include <QDir>
#include <QTest>
#include <QUuid>
#include <stdexcept>
#include <utility>

using namespace montaz::core;

namespace {
Source source(bool audio)
{
    Source s; s.durationUs = 5000000; s.width = 640; s.height = 360; s.fpsNum = 30;
    Stream v; v.index = 0; v.kind = StreamKind::Video; v.width = 640; v.height = 360;
    v.fpsNum = 30; v.durationUs = s.durationUs; s.streams.push_back(v);
    if (audio) { Stream a; a.index = 1; a.kind = StreamKind::Audio; a.durationUs = s.durationUs; s.streams.push_back(a); }
    return s;
}
const Clip* find(const Project& p, const Id& id)
{
    for (const auto& c : p.clips) if (c.id == id) return &c;
    return nullptr;
}
struct Setup {
    Project p; Id first, second, sound;
    Setup() {
        auto a = source(false), b = source(true); p.sources = {a, b};
        auto x = appendSource(p, a.id); if (!x) throw std::runtime_error(x.error);
        p = *x.project; first = x.videoClipId;
        auto y = appendSource(p, b.id); if (!y) throw std::runtime_error(y.error);
        p = *y.project; second = y.videoClipId;
        for (const auto& c : p.clips) if (c.track == TrackKind::Original) sound = c.id;
        if (sound.empty()) throw std::runtime_error("Brak dźwięku następnego ujęcia");
    }
};
}

class RateTest : public QObject {
    Q_OBJECT
private slots:
    void rates_data();
    void rates();
    void invalidAndCollision();
    void repeatedAndSplit();
    void historyAndReopen();
    void linkRoundTrip();
    void mediaAndTrim();
    void windowWorkflow();
};

void RateTest::rates_data()
{
    QTest::addColumn<qint64>("num"); QTest::addColumn<qint64>("den");
    QTest::addColumn<qint64>("end");
    QTest::newRow("quarter") << qint64(1) << qint64(4) << qint64(20000000);
    QTest::newRow("half") << qint64(1) << qint64(2) << qint64(10000000);
    QTest::newRow("five-quarters") << qint64(5) << qint64(4) << qint64(4000000);
    QTest::newRow("four") << qint64(4) << qint64(1) << qint64(1250000);
}
void RateTest::rates()
{
    QFETCH(qint64, num); QFETCH(qint64, den); QFETCH(qint64, end);
    Setup f;
    auto music = *find(f.p, f.sound); music.id = newId(); music.track = TrackKind::Music; music.linkId.reset();
    auto voice = music; voice.id = newId(); voice.track = TrackKind::Voice;
    f.p.clips.push_back(music); f.p.clips.push_back(voice);
    Cue cue; cue.startUs = 1000000; cue.endUs = 2000000; cue.text = "napis"; f.p.cues.push_back(cue);
    QVERIFY2(validateProject(f.p).ok(), validateProject(f.p).error.c_str());
    const auto before = f.p; const auto changed = changeRate(f.p, f.first, num, den);
    QVERIFY2(changed.ok(), changed.error.c_str()); QVERIFY(f.p == before);
    const auto& p = *changed.project; const auto* a = find(p, f.first); const auto* b = find(p, f.second); const auto* audio = find(p, f.sound);
    QVERIFY(a && b && audio); QCOMPARE(clipEndUs(*a), end); QCOMPARE(b->startUs, end); QCOMPARE(audio->startUs, end);
    QCOMPARE(a->inUs, TimeUs(0)); QCOMPARE(a->outUs, TimeUs(5000000));
    QCOMPARE(a->rateNum, num); QCOMPARE(a->rateDen, den);
    QVERIFY(*find(p, music.id) == music); QVERIFY(*find(p, voice.id) == voice); QVERIFY(p.cues == before.cues);
    QVERIFY(b->linkId && audio->linkId && b->linkId == audio->linkId);
    qInfo() << "tempo" << num << "/" << den << "koniec i następna para" << end;
}
void RateTest::invalidAndCollision()
{
    Setup f; const auto before = f.p;
    for (const auto& r : {std::pair<qint64,qint64>{0,1}, {1,0}, {1,5}, {4001,1000}, {-1,1}}) {
        const auto result = changeRate(f.p, f.first, r.first, r.second);
        QVERIFY(!result.ok()); QVERIFY(!result.error.empty()); QVERIFY(f.p == before);
    }
    const auto linked = changeRate(f.p, f.second, 1, 2);
    QVERIFY2(linked.ok(), linked.error.c_str()); QVERIFY(f.p == before);
    QCOMPARE(find(*linked.project, f.second)->rateNum, std::int64_t(1));
    QCOMPARE(find(*linked.project, f.second)->rateDen, std::int64_t(2));
    QCOMPARE(find(*linked.project, f.sound)->rateNum, std::int64_t(1));
    QCOMPARE(find(*linked.project, f.sound)->rateDen, std::int64_t(2));
    QCOMPARE(clipEndUs(*find(*linked.project, f.second)), TimeUs(15000000));
    QCOMPARE(clipEndUs(*find(*linked.project, f.sound)), TimeUs(15000000));
    auto obstacle = *find(f.p, f.sound); obstacle.id = newId(); obstacle.linkId.reset(); obstacle.startUs = 11000000;
    f.p.clips.push_back(obstacle); const auto withObstacle = f.p;
    QVERIFY2(validateProject(f.p).ok(), validateProject(f.p).error.c_str());
    const auto collision = changeRate(f.p, f.first, 1, 2);
    QVERIFY(!collision.ok()); QVERIFY(!collision.error.empty()); QVERIFY(f.p == withObstacle);
}
void RateTest::repeatedAndSplit()
{
    Setup f; f.p.profile.fpsNum = 30000; f.p.profile.fpsDen = 1001;
    const auto original = f.p;
    for (int i = 0; i < 100; ++i) {
        auto slow = changeRate(f.p, f.first, 5, 4); QVERIFY2(slow.ok(), slow.error.c_str());
        auto normal = changeRate(*slow.project, f.first, 1, 1); QVERIFY2(normal.ok(), normal.error.c_str());
        f.p = *normal.project;
    }
    QVERIFY(f.p == original);
    auto changed = changeRate(f.p, f.first, 5, 4); QVERIFY2(changed.ok(), changed.error.c_str());
    const TimeUs cut = 1012345; auto split = splitClip(*changed.project, f.first, cut);
    QVERIFY2(split.project.has_value(), split.error.c_str());
    for (const TimeUs t : {cut-1, cut, cut+1, TimeUs(1999999), TimeUs(3999999)}) {
        auto before = evaluate(*changed.project, t); auto after = evaluate(*split.project, t);
        QVERIFY(before && before->video && after && after->video);
        QCOMPARE(after->video->clip.sourceUs, before->video->clip.sourceUs);
        qInfo() << "cięcie na" << cut << "czas" << t << "źródło" << after->video->clip.sourceUs;
    }
}
void RateTest::historyAndReopen()
{
    Setup f; auto changed = changeRate(f.p, f.first, 1, 2); QVERIFY2(changed.ok(), changed.error.c_str());
    History history(f.p); QVERIFY(history.apply(*changed.project).changed);
    auto undo = history.undo(); QVERIFY(undo && *undo == f.p);
    auto redo = history.redo(); QVERIFY(redo && *redo == *changed.project);
    const QString dir = QDir(QString::fromUtf8(RATE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir)); const QString path = QDir(dir).filePath("tempo.montaz");
    auto diskProject = *redo;
    diskProject.sources[0].path = QDir(dir).filePath("synthetic-silent.mp4").toStdWString();
    diskProject.sources[1].path = QDir(dir).filePath("synthetic-av.mp4").toStdWString();
    const auto saved = montaz::storage::ProjectJson::save(diskProject, path); QVERIFY2(saved, qPrintable(saved.error));
    const auto loaded = montaz::storage::ProjectJson::load(path); QVERIFY2(loaded && loaded.project, qPrintable(loaded.error));
    const auto* first = find(*loaded.project, f.first); const auto* second = find(*loaded.project, f.second);
    QVERIFY(first && second); QCOMPARE(first->rateNum, qint64(1)); QCOMPARE(first->rateDen, qint64(2));
    QCOMPARE(clipEndUs(*first), TimeUs(10000000)); QCOMPARE(second->startUs, TimeUs(10000000));
    qInfo().noquote() << "Projekt T44:" << path;
}

void RateTest::linkRoundTrip() {
    const auto path=std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4").toStdWString());
    const auto source=montaz::media::probe(path); QVERIFY2(bool(source),source.error.c_str()); Project p; p.sources={source.source};
    auto appended=appendSource(p,source.source.id); QVERIFY2(appended.project,appended.error.c_str());
    const auto video=appended.videoClipId; Id audio; for(const auto& clip:appended.project->clips) if(clip.track==TrackKind::Original)audio=clip.id; QVERIFY(!audio.empty());
    const auto unlinked=unlinkClips(*appended.project,video); QVERIFY2(unlinked.project,unlinked.error.c_str());
    const auto originalAudio=*find(*unlinked.project,audio);
    const auto fast=changeRate(*unlinked.project,video,2,1); QVERIFY2(fast.ok(),fast.error.c_str());
    QVERIFY(*find(*fast.project,audio)==originalAudio);
    const auto normal=changeRate(*fast.project,video,1,1); QVERIFY2(normal.ok(),normal.error.c_str());
    QVERIFY(*find(*normal.project,audio)==originalAudio);
    const auto restored=linkClips(*normal.project,video,audio); QVERIFY2(restored.project,restored.error.c_str());
    QVERIFY(find(*restored.project,video)->linkId==find(*restored.project,audio)->linkId);
    qInfo()<<"A unlink 2x -> 1x and relink succeeded";
}

void RateTest::mediaAndTrim() {
    const QString fixturePath=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("t17-numbered-30.mp4");
    const std::filesystem::path sourcePath(fixturePath.toStdWString()); const auto source=montaz::media::probe(sourcePath); QVERIFY2(bool(source),source.error.c_str());
    Project p; p.profile.fpsNum=30000; p.profile.fpsDen=1001; p.sources={source.source};
    const auto appended=appendSource(p,source.source.id); QVERIFY2(appended.project,appended.error.c_str());
    auto fractional=*appended.project; fractional.profile.fpsNum=30000; fractional.profile.fpsDen=1001;
    QCOMPARE(fractional.profile.fpsNum,std::int64_t(30000)); QCOMPARE(fractional.profile.fpsDen,std::int64_t(1001));
    const auto unlinked=unlinkClips(fractional,appended.videoClipId); QVERIFY2(unlinked.project,unlinked.error.c_str());
    Id audio; for(const auto& clip:unlinked.project->clips) if(clip.track==TrackKind::Original)audio=clip.id;
    const auto removed=removeClip(*unlinked.project,audio,false); QVERIFY2(removed.project,removed.error.c_str());
    montaz::media::FrameIndex index(sourcePath); auto wait=[&](std::uint64_t id){QElapsedTimer timer;timer.start();while(timer.elapsed()<30000){auto r=index.takeResult();if(r && r->requestId==id)return *r;QTest::qWait(5);}throw std::runtime_error("Frame index timeout");};
    const auto first=wait(index.at(30)), last=wait(index.at(119)), end=wait(index.boundaryAfter(119));
    QVERIFY(first.entry && last.entry && end.boundary && first.entry->presentationUs && last.entry->presentationUs);
    const auto point=[](const montaz::media::FrameIndexEntry& e){return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};};
    const FrameRange range{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,point(*first.entry),point(*last.entry),{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed=trimClip(*removed.project,appended.videoClipId,{range,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto changed=changeRate(*trimmed.project,appended.videoClipId,5,4); QVERIFY2(changed.ok(),changed.error.c_str());
    const Rate fps(30000,1001); const auto cut=frameStartUs(60,fps); QCOMPARE(cut,TimeUs(2002000));
    const auto split=splitClip(*changed.project,appended.videoClipId,cut); QVERIFY2(split.project,split.error.c_str());
    const QString out=QDir(QString::fromUtf8(RATE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(out));
    const QString projectPath=QDir(out).filePath("rate.montaz"), target=QDir(out).filePath("rate.mp4");
    const auto saved=montaz::storage::ProjectJson::save(*split.project,projectPath); QVERIFY2(saved,qPrintable(saved.error));
    montaz::app::EditorController editor; montaz::app::DocumentController doc; doc.setEditor(&editor); doc.openFile(QUrl::fromLocalFile(projectPath));
    QTRY_VERIFY_WITH_TIMEOUT(!doc.busy() && editor.project()==*split.project,30000); QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(),30000);
    QCOMPARE(editor.project().profile.fpsNum,std::int64_t(30000)); QCOMPARE(editor.project().profile.fpsDen,std::int64_t(1001));
    auto frameNumber=[](const QImage& image){if(image.width()<64 || image.height()<36)return -1;int value=0;for(int bit=0;bit<8;++bit){const int x=qRound((36+bit*48)*image.width()/640.0),y=qRound(320*image.height()/360.0);int sum=0;for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx)sum+=qGray(image.pixel(x+dx,y+dy));if(sum/9>180)value|=1<<bit;else if(sum/9>70)return -1;}return value;};
    montaz::media::VideoReader reader; QVERIFY(bool(reader.open(sourcePath))); ProjectEvaluator before(*changed.project), after(editor.project());
    std::vector<int> expected;
    for(int n : {59,60,61}) {
        const auto b=before.evaluateFrame(n), a=after.evaluateFrame(n); QVERIFY(b && b->video && a && a->video);
        QCOMPARE(a->video->clip.sourceUs,b->video->clip.sourceUs);
        const TimeUs independent=1000000+(std::int64_t(n)*1001000-30000000)*5/120;
        qInfo()<<"Diagnostic"<<n<<"actual"<<a->video->clip.sourceUs<<"expected"<<independent<<"trim start"<<find(*trimmed.project,appended.videoClipId)->startUs<<"trim in"<<find(*trimmed.project,appended.videoClipId)->inUs;
        QCOMPARE(a->video->clip.sourceUs,independent);
        const auto x=montaz::media::readPlannedVideoFrame(reader,b->video->clip), y=montaz::media::readPlannedVideoFrame(reader,a->video->clip);
        QVERIFY2(x.frame,x.error.c_str()); QVERIFY2(y.frame,y.error.c_str()); QCOMPARE(x.frame->presentationPts,y.frame->presentationPts);
        QCOMPARE(x.frame->presentationIndex,y.frame->presentationIndex);
        const auto expectedIndex=std::uint64_t(independent*30/1000000); QCOMPARE(x.frame->presentationIndex,expectedIndex);
        QVERIFY(x.frame->presentationPts); QCOMPARE(*x.frame->presentationPts,std::int64_t(expectedIndex*512));
        const auto raw=montaz::render::renderCpuFrame(*x.frame,640,360); const QImage image(raw.pixels.data(),raw.width,raw.height,raw.stride,QImage::Format_ARGB32);
        const int number=frameNumber(image); QVERIFY(number>0); expected.push_back(number);
        QVERIFY(editor.requestPreview(frameStartUs(n,fps))); QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.projectFrameIndex()==n && editor.frameGeneration()==editor.requestGeneration(),30000);
        QCOMPARE(frameNumber(editor.previewImage()),number);
        qInfo()<<"Cut frame"<<n<<"source us"<<a->video->clip.sourceUs<<"source PTS"<<x.frame->presentationPts.value_or(-1)<<"number"<<number;
    }
    try {montaz::exporting::RenderJob job(editor.project()); const auto result=job.run(std::filesystem::path(target.toStdWString()),[&](const auto& file,const auto& r){return montaz::exporting::verifyOutput(file,editor.project().profile,r);});
        QCOMPARE(result.videoFrames,std::int64_t(102));
    } catch(const std::exception& e){QFAIL(e.what());}
    montaz::media::VideoReader output; QVERIFY(bool(output.open(std::filesystem::path(target.toStdWString())))); int i=0;
    for(int n : {59,60,61}) {const auto frame=output.seekByIndex(n); QVERIFY2(frame.frame,frame.error.c_str()); const auto raw=montaz::render::renderCpuFrame(*frame.frame,640,360); const QImage image(raw.pixels.data(),raw.width,raw.height,raw.stride,QImage::Format_ARGB32); QCOMPARE(frameNumber(image),expected[i++]);}
    qInfo().noquote()<<"T44 trimmed fractional fps project and export:"<<out;
}

void RateTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(RATE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c=w->findChild<montaz::app::EditorController*>(); QVERIFY(c); const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    c->importUrls({QUrl::fromLocalFile(fixtures.filePath("silent.mp4")),QUrl::fromLocalFile(fixtures.filePath("A.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    auto id=[&](int row){auto* m=c->sourceModel();return m->data(m->index(row,0),montaz::app::SourceModel::SourceIdRole).toString();};
    QVERIFY(c->appendSource(id(0))); QVERIFY(c->appendSource(id(1))); const Project initial=c->project();
    Id first,second,secondAudio; for(const auto& clip:initial.clips) {if(clip.track==TrackKind::Video && clip.startUs==0)first=clip.id; if(clip.track==TrackKind::Video && clip.startUs==5000000)second=clip.id; if(clip.track==TrackKind::Original)secondAudio=clip.id;}
    QVERIFY(!first.empty() && !second.empty() && !secondAudio.empty());
    std::function<QQuickItem*(QQuickItem*,const QString&)> findItem; findItem=[&](QQuickItem* root,const QString& name)->QQuickItem*{if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=findItem(child,name))return x;return nullptr;};
    auto named=[&](const char* name){return findItem(w->contentItem(),QString::fromLatin1(name));};
    QVERIFY(c->selectClip(QString::fromStdString(second))); QTRY_VERIFY_WITH_TIMEOUT(named("videoRateField"),5000);
    QVERIFY(c->setClipRateText(QString::fromStdString(second),QStringLiteral("0.5")));
    QCOMPARE(find(c->project(),second)->rateDen,std::int64_t(2));
    QCOMPARE(find(c->project(),secondAudio)->rateDen,std::int64_t(2));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("para-polowa-tempa.png")));
    QVERIFY(c->undo()); QVERIFY(c->project()==initial);
    QVERIFY(c->selectClip(QString::fromStdString(first))); QTRY_VERIFY_WITH_TIMEOUT(named("videoRateField"),5000);
    auto enter=[&](const char* text){auto* field=named("videoRateField"); if(!field)return false; field->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); for(const char* x=text;*x;++x){int key=*x>='0' && *x<='9' ? Qt::Key_0+(*x-'0') : *x==',' ? Qt::Key_Comma : Qt::Key_Slash;QTest::keyClick(w,Qt::Key(key));} QTest::keyClick(w,Qt::Key_Return);return true;};
    QVERIFY(enter("0,5")); QTRY_COMPARE_WITH_TIMEOUT(find(c->project(),first)->rateDen,std::int64_t(2),5000);
    QCOMPARE(find(c->project(),second)->startUs,TimeUs(10000000)); QCOMPARE(find(c->project(),secondAudio)->startUs,TimeUs(10000000));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("polowa-tempa.png")));
    QVERIFY(enter("5/4")); QTRY_COMPARE_WITH_TIMEOUT(find(c->project(),first)->rateNum,std::int64_t(5),5000);
    QCOMPARE(find(c->project(),first)->rateDen,std::int64_t(4)); QCOMPARE(find(c->project(),second)->startUs,TimeUs(4000000));
    const Project changed=c->project(); QVERIFY(enter("0")); QTRY_VERIFY_WITH_TIMEOUT(!c->rateEditError().isEmpty(),5000); QVERIFY(c->project()==changed);
    qInfo().noquote()<<"Invalid rate:"<<c->rateEditError(); QVERIFY(w->grabWindow().save(QDir(dir).filePath("zero-blad.png")));
    QVERIFY(c->undo()); QCOMPARE(find(c->project(),second)->startUs,TimeUs(10000000)); QVERIFY(c->redo()); QCOMPARE(find(c->project(),second)->startUs,TimeUs(4000000));
    QTest::qWait(250); QVERIFY(w->grabWindow().save(QDir(dir).filePath("piec-czwartych.png"))); qInfo().noquote()<<"T44 window:"<<dir; w->close();
}

QTEST_MAIN(RateTest)
#include "tst_rate.moc"
