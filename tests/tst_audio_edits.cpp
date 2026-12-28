#include "core/Append.h"
#include "core/AudioEdits.h"
#include "core/History.h"
#include "core/Move.h"
#include "core/Split.h"
#include "core/Remove.h"
#include "core/Validate.h"
#include "media/Probe.h"
#include "storage/ProjectJson.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "audio/AudioReader.h"
#include "export/RenderJob.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <filesystem>
#include <algorithm>
#include <functional>
#include <stdexcept>
#include <cmath>
#include <numbers>

using namespace montaz;
using namespace montaz::core;
namespace {
std::filesystem::path fixture(const char* name) {
    return std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)).toStdWString());
}
const Clip* clip(const Project& p, const Id& id) {
    for (const auto& c : p.clips) if (c.id == id) return &c;
    return nullptr;
}
struct Setup {
    Project p; Id a, music, voice;
    Setup() {
        auto aProbe = media::probe(fixture("A.mp4"));
        auto bProbe = media::probe(fixture("B.mp4"));
        auto musicProbe = media::probe(fixture("music.wav"));
        auto voiceProbe = media::probe(fixture("voice.mp3"));
        if (!aProbe || !bProbe || !musicProbe || !voiceProbe) throw std::runtime_error("Brak poprawnych syntetycznych fixtures A, B, music lub voice");
        a = aProbe.source.id; music = musicProbe.source.id; voice = voiceProbe.source.id;
        p.sources = {aProbe.source, bProbe.source, musicProbe.source, voiceProbe.source};
        auto first = appendSource(p, a); if (!first) throw std::runtime_error(first.error);
        auto second = appendSource(*first.project, bProbe.source.id); if (!second) throw std::runtime_error(second.error);
        p = *second.project;
    }
};
double amplitude(const std::vector<float>& samples, int channel, double hz) {
    const auto count=samples.size()/2; double re=0, im=0;
    for (size_t i=0;i<count;++i) {
        const auto angle=2*std::numbers::pi*hz*double(i)/48000.0;
        re+=samples[2*i+channel]*std::cos(angle); im+=samples[2*i+channel]*std::sin(angle);
    }
    return 2*std::hypot(re,im)/double(count);
}
QQuickItem* findItem(QQuickItem* root, const std::function<bool(QQuickItem*)>& predicate) {
    if (!root) return nullptr; if (predicate(root)) return root;
    for (auto* child:root->childItems()) if (auto* found=findItem(child,predicate)) return found;
    return nullptr;
}
QQuickItem* named(QQuickWindow* w,const QString& name) {
    return findItem(w->contentItem(),[&](QQuickItem* i){ return i->objectName()==name && i->isVisible(); });
}
QPoint center(QQuickItem* item) { return item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint(); }
void moveMouse(QQuickWindow* w,const QPoint& from,const QPoint& to) {
    for (int step=1;step<=8;++step) QTest::mouseMove(w,from+(to-from)*step/8,30);
}
}
class AudioEditsTest : public QObject {
    Q_OBJECT
private slots:
    void addTrimSaveAndHistory();
    void videoAudioAndCollisions();
    void exportAndReopen();
    void windowWorkflow();
    void legacyProject();
};
void AudioEditsTest::addTrimSaveAndHistory() {
    Setup f;
    QCOMPARE(projectEndUs(f.p), TimeUs(10000000));
    const auto original = f.p;
    auto music = addAudioClip(f.p, f.music, TrackKind::Music, 1000000);
    QVERIFY2(music.project.has_value(), music.error.c_str());
    QVERIFY(f.p == original);
    auto trimmedMusic = trimAudioClip(*music.project, music.clipId, TrimEdge::End, 10000000);
    QVERIFY2(trimmedMusic.project.has_value(), trimmedMusic.error.c_str());
    auto voice = addAudioClip(*trimmedMusic.project, f.voice, TrackKind::Voice, 3000000);
    QVERIFY2(voice.project.has_value(), voice.error.c_str());
    auto trimmedVoice = trimAudioClip(*voice.project, voice.clipId, TrimEdge::End, 10000000);
    QVERIFY2(trimmedVoice.project.has_value(), trimmedVoice.error.c_str());
    const auto& p = *trimmedVoice.project;
    QVERIFY(validateProject(p).ok());
    const Clip* m = clip(p, music.clipId); const Clip* v = clip(p, voice.clipId);
    QVERIFY(m); QVERIFY(v);
    QVERIFY(m->track == TrackKind::Music); QVERIFY(v->track == TrackKind::Voice);
    QVERIFY(!m->linkId); QVERIFY(!v->linkId);
    QCOMPARE(m->startUs, TimeUs(1000000)); QCOMPARE(clipEndUs(*m), TimeUs(10000000));
    QCOMPARE(v->startUs, TimeUs(3000000)); QCOMPARE(clipEndUs(*v), TimeUs(10000000));
    QCOMPARE(m->inUs, TimeUs(0)); QCOMPARE(v->inUs, TimeUs(0));
    QCOMPARE(m->outUs, TimeUs(9000000)); QCOMPARE(v->outUs, TimeUs(7000000));
    auto moved=moveClip(p,voice.clipId,{2000000,{}}); QVERIFY2(moved.project.has_value(),moved.error.c_str());
    QCOMPARE(clip(*moved.project,voice.clipId)->startUs,TimeUs(2000000));
    QCOMPARE(clipEndUs(*clip(*moved.project,voice.clipId)),TimeUs(9000000));
    auto split=splitClip(*moved.project,voice.clipId,5000000); QVERIFY2(split.project.has_value(),split.error.c_str());
    const auto* left=clip(*split.project,voice.clipId); const auto* right=clip(*split.project,split.rightVideoClipId);
    QVERIFY(left && right); QCOMPARE(clipEndUs(*left),TimeUs(5000000)); QCOMPARE(right->startUs,TimeUs(5000000));
    QCOMPARE(clipEndUs(*right),TimeUs(9000000));
    auto collision=moveClip(*split.project,split.rightVideoClipId,{4000000,{}}); QVERIFY(!collision.project);
    auto deleted=removeClip(*split.project,split.rightVideoClipId); QVERIFY2(deleted.project.has_value(),deleted.error.c_str());
    QVERIFY(!clip(*deleted.project,split.rightVideoClipId)); QVERIFY(clip(*deleted.project,voice.clipId));
    History edits(*moved.project); QVERIFY(edits.apply(*split.project).changed); QVERIFY(edits.apply(*deleted.project).changed);
    QVERIFY(edits.undo().value()==*split.project); QVERIFY(edits.undo().value()==*moved.project);
    QVERIFY(edits.redo().value()==*split.project); QVERIFY(edits.redo().value()==*deleted.project);
    History history(original); QVERIFY(history.apply(p).changed);
    auto undone = history.undo(); QVERIFY(undone && *undone == original);
    auto redone = history.redo(); QVERIFY(redone && *redone == p);
    const QString dir = QDir(QString::fromUtf8(AUDIO_EDITS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("audio.montaz"));
    auto saved = storage::ProjectJson::save(p, path); QVERIFY2(saved, qPrintable(saved.error));
    auto loaded = storage::ProjectJson::load(path); QVERIFY2(loaded && loaded.project, qPrintable(loaded.error));
    const Clip* lm = clip(*loaded.project, music.clipId); const Clip* lv = clip(*loaded.project, voice.clipId);
    QVERIFY(lm); QVERIFY(lv); QVERIFY(*lm == *m); QVERIFY(*lv == *v);
    auto removed = removeClip(p, voice.clipId); QVERIFY2(removed.project.has_value(), removed.error.c_str());
    QVERIFY(!clip(*removed.project, voice.clipId)); QVERIFY(clip(*removed.project, music.clipId));
    QVERIFY(history.apply(*removed.project).changed); undone = history.undo(); QVERIFY(undone && *undone == p);
}

void AudioEditsTest::legacyProject() {
    Setup f;
    const QString dir=QDir(QString::fromUtf8(AUDIO_EDITS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path=QDir(dir).filePath("legacy.montaz");
    auto saved=storage::ProjectJson::save(f.p,path); QVERIFY2(saved,qPrintable(saved.error));
    QFile file(path); QVERIFY(file.open(QIODevice::ReadOnly));
    auto doc=QJsonDocument::fromJson(file.readAll()); file.close();
    auto root=doc.object(); auto sources=root.value("sources").toArray(); int removed=0;
    for (int i=0;i<sources.size();++i) {
        auto source=sources[i].toObject(); auto streams=source.value("streams").toArray();
        for (int j=0;j<streams.size();++j) { auto stream=streams[j].toObject(); if (stream.contains("decodedAudioEndUs")) { ++removed; stream.remove("decodedAudioEndUs"); } streams[j]=stream; }
        source["streams"]=streams; sources[i]=source;
    }
    QVERIFY(removed>0); root["sources"]=sources;
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate)); QVERIFY(file.write(QJsonDocument(root).toJson())>0); file.close();
    auto loaded=storage::ProjectJson::load(path); QVERIFY2(loaded && loaded.project,qPrintable(loaded.error));
    QVERIFY(*loaded.project==f.p);
}

void AudioEditsTest::exportAndReopen() {
    Setup f;
    auto m=addAudioClip(f.p,f.music,TrackKind::Music,1000000); QVERIFY(m.project);
    auto mt=trimAudioClip(*m.project,m.clipId,TrimEdge::End,10000000); QVERIFY(mt.project);
    auto v=addAudioClip(*mt.project,f.voice,TrackKind::Voice,3000000); QVERIFY(v.project);
    auto vt=trimAudioClip(*v.project,v.clipId,TrimEdge::End,10000000); QVERIFY(vt.project);
    auto moved=moveClip(*vt.project,v.clipId,{2000000,{}}); QVERIFY2(moved.project.has_value(),moved.error.c_str());
    const QString dir=QDir(QString::fromUtf8(AUDIO_EDITS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "T41 eksport i zapis:" << dir;
    const QString projectPath=QDir(dir).filePath("audio.montaz"), target=QDir(dir).filePath("film.mp4");
    auto saved=storage::ProjectJson::save(*moved.project,projectPath); QVERIFY2(saved,qPrintable(saved.error));
    app::EditorController editor; app::DocumentController doc; doc.setEditor(&editor); doc.openFile(QUrl::fromLocalFile(projectPath));
    QTRY_VERIFY_WITH_TIMEOUT(!doc.busy() && editor.project()==*moved.project,30000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(),30000); QVERIFY(!doc.dirty());
    QVERIFY(clip(editor.project(),m.clipId) && *clip(editor.project(),m.clipId)==*clip(*moved.project,m.clipId));
    QVERIFY(clip(editor.project(),v.clipId) && *clip(editor.project(),v.clipId)==*clip(*moved.project,v.clipId));
    try {
        exporting::RenderJob job(editor.project());
        const auto result=job.run(std::filesystem::path(target.toStdWString()),[](const auto&,const auto& r){ return r.videoFrames==300 && r.audioSamples==480000; });
        QCOMPARE(result.videoFrames,std::int64_t(300)); QCOMPARE(result.audioSamples,std::int64_t(480000));
    } catch (const std::exception& e) { QFAIL(e.what()); }
    audio::AudioReader reader; auto opened=reader.open(std::filesystem::path(target.toStdWString())); QVERIFY2(bool(opened),opened.error.c_str());
    // 0.5 s: A; 1.5 s: A+muzyka; 3.5 s: A+muzyka+lektor; 7 s: B+muzyka+lektor; 9.5 s: B+muzyka.
    for (const auto& zone : {std::pair<int,int>{0,0}, {1,1}, {3,2}, {7,3}, {9,4}}) {
        auto block=reader.read(std::int64_t(zone.first)*48000+24000,12000); QVERIFY2(bool(block),block.error.c_str()); QCOMPARE(block.samples.size(),size_t(24000));
        for (int channel=0;channel<2;++channel) {
            const auto a220=amplitude(block.samples,channel,220), a440=amplitude(block.samples,channel,440);
            const auto a660=amplitude(block.samples,channel,660), a880=amplitude(block.samples,channel,880);
            qInfo() << "PCM sekunda" << zone.first << "kanal" << channel << "220/440/660/880" << a220 << a440 << a660 << a880;
            QVERIFY((zone.second==0 ? a220<0.005 : a220>0.02));
            QVERIFY((zone.second<2 || zone.second==4 ? a660<0.005 : a660>0.02));
            QVERIFY((zone.second<3 ? a440>0.02 && a880<0.005 : a880>0.02 && a440<0.005));
        }
    }
}

void AudioEditsTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(AUDIO_EDITS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "T41 okno:" << dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* editor=w->findChild<app::EditorController*>(); QVERIFY(editor);
    editor->importUrls({QUrl::fromLocalFile(QString::fromStdWString(fixture("A.mp4").wstring())),
                        QUrl::fromLocalFile(QString::fromStdWString(fixture("B.mp4").wstring())),
                        QUrl::fromLocalFile(QString::fromStdWString(fixture("music.wav").wstring())),
                        QUrl::fromLocalFile(QString::fromStdWString(fixture("voice.mp3").wstring()))});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(),30000); QCOMPARE(editor->sourceModel()->rowCount(),4);
    const auto sourceId=[&](int row){return editor->sourceModel()->data(editor->sourceModel()->index(row,0),app::SourceModel::SourceIdRole).toString();};
    QVERIFY(editor->appendSource(sourceId(0))); QVERIFY(editor->appendSource(sourceId(1)));
    const auto base=editor->project();
    auto* musicLane=named(w,QStringLiteral("musicLane")); auto* voiceLane=named(w,QStringLiteral("voiceLane"));
    QVERIFY(musicLane && voiceLane);
    for (auto* item : {musicLane,voiceLane}) {
        const QRectF bounds(item->mapToScene(QPointF(0,0)),QSizeF(item->width(),item->height()));
        QVERIFY2(QRectF(QPointF(0,0),QSizeF(w->size())).contains(bounds),"Ścieżka poza oknem 1100×700");
    }
    auto row=[&](int index){return findItem(w->contentItem(),[&](QQuickItem* i){return i->objectName()==QStringLiteral("sourceRow") && i->isVisible() && i->property("sourceId").toString()==sourceId(index);});};
    auto* list=named(w,QStringLiteral("sourceList")); QVERIFY(list);
    list->setProperty("contentY",std::max(0.0,list->property("contentHeight").toDouble()-list->height())); QTest::qWait(100);
    auto drag=[&](QQuickItem* from,QQuickItem* lane,int x){
        if (!from || !lane) return false;
        const QPoint a=center(from), b=lane->mapToScene(QPointF(x,lane->height()/2)).toPoint();
        if (!QRect(QPoint(),w->size()).contains(a) || !QRect(QPoint(),w->size()).contains(b)) return false;
        qInfo() << "Przeciąganie" << a << b; QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,a); moveMouse(w,a,b);
        QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,b); return true;
    };
    QVERIFY(row(2));
    const QPoint cancelFrom=center(row(2)), cancelTo=musicLane->mapToScene(QPointF(52,musicLane->height()/2)).toPoint();
    QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,cancelFrom); moveMouse(w,cancelFrom,cancelTo);
    QTRY_VERIFY_WITH_TIMEOUT(editor->moveActive(),5000); QTest::keyClick(w,Qt::Key_Escape);
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,cancelTo);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->moveActive(),5000); QVERIFY(editor->project()==base);
    QVERIFY(drag(row(2),musicLane,52));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.size()==base.clips.size()+1,10000);
    const auto withMusic=editor->project();
    const auto music=std::find_if(withMusic.clips.begin(),withMusic.clips.end(),[](const auto& c){return c.track==TrackKind::Music;});
    QVERIFY(music!=withMusic.clips.end()); QVERIFY(qAbs(music->startUs-1000000)<25000);
    QVERIFY(row(3)); QVERIFY(drag(row(3),voiceLane,156));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.size()==withMusic.clips.size()+1,10000);
    const auto both=editor->project();
    const auto voice=std::find_if(both.clips.begin(),both.clips.end(),[](const auto& c){return c.track==TrackKind::Voice;});
    QVERIFY(voice!=both.clips.end()); QVERIFY(qAbs(voice->startUs-3000000)<25000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("muzyka-i-lektor.png"))));
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(editor->project()==withMusic,5000);
    QTest::keyClick(w,Qt::Key_Y,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(editor->project()==both,5000);
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(editor->project()==withMusic,5000);
    list->setProperty("contentY",0); QTest::qWait(100);
    QVERIFY(row(0)); QVERIFY(drag(row(0),voiceLane,156));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.size()==withMusic.clips.size()+1,10000);
    const auto independent=editor->project();
    const auto audio=std::find_if(independent.clips.begin(),independent.clips.end(),[](const auto& c){return c.track==TrackKind::Voice;});
    QVERIFY(audio!=independent.clips.end()); QCOMPARE(QString::fromStdString(audio->sourceId),sourceId(0)); QVERIFY(!audio->linkId);
    const auto audioId=audio->id;
    auto tile=[&](){ return findItem(w->contentItem(),[&](QQuickItem* i){return i->objectName()==QStringLiteral("timelineClip") && i->isVisible() && i->property("clipId").toString()==QString::fromStdString(audioId);}); };
    QTRY_VERIFY_WITH_TIMEOUT(tile(),5000);
    auto gesture=[&](QQuickItem* item,int dx){ const QPoint from=center(item), to=from+QPoint(dx,0); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from); moveMouse(w,from,to); QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to); };
    auto* body=findItem(tile(),[](QQuickItem* i){return i->objectName()==QStringLiteral("clipBody");}); QVERIFY(body);
    gesture(body,52);
    QTRY_VERIFY_WITH_TIMEOUT(clip(editor->project(),audioId) && qAbs(clip(editor->project(),audioId)->startUs-4000000)<25000,5000);
    QTRY_VERIFY_WITH_TIMEOUT(tile(),5000);
    auto* handle=findItem(tile(),[](QQuickItem* i){return i->objectName()==QStringLiteral("clipStartHandle");}); QVERIFY(handle);
    gesture(handle,52);
    QTRY_VERIFY_WITH_TIMEOUT(clip(editor->project(),audioId) && qAbs(clip(editor->project(),audioId)->startUs-5000000)<25000,5000);
    QTRY_VERIFY_WITH_TIMEOUT(tile(),5000);
    body=findItem(tile(),[](QQuickItem* i){return i->objectName()==QStringLiteral("clipBody");}); QVERIFY(body);
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(body));
    auto* split=named(w,QStringLiteral("splitButton")); QVERIFY(split); QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(split));
    QTRY_COMPARE_WITH_TIMEOUT(editor->project().clips.size(),independent.clips.size()+1,5000);
    QTest::qWait(1000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("dzwiek-z-wideo.png"))));
    w->close();
}
void AudioEditsTest::videoAudioAndCollisions() {
    Setup f;
    auto audio = addAudioClip(f.p, f.a, TrackKind::Voice, 1000000);
    QVERIFY2(audio.project.has_value(), audio.error.c_str());
    const auto* c = clip(*audio.project, audio.clipId); QVERIFY(c);
    QVERIFY(c->track == TrackKind::Voice); QVERIFY(!c->linkId);
    QCOMPARE(c->sourceId, f.a);
    const auto expected = defaultStreamIndex(f.p.sources.front(), TrackKind::Voice);
    QVERIFY(expected); QCOMPARE(c->streamIndex, *expected);
    const auto before = *audio.project;
    auto collision = addAudioClip(before, f.voice, TrackKind::Voice, 2000000);
    QVERIFY(!collision.project); QVERIFY(!collision.error.empty()); QVERIFY(*audio.project == before);
    auto wrongTrack = addAudioClip(before, f.music, TrackKind::Video, 0);
    QVERIFY(!wrongTrack.project); QVERIFY(!wrongTrack.error.empty());
    auto negative = addAudioClip(before, f.music, TrackKind::Music, -1);
    QVERIFY(!negative.project); QVERIFY(!negative.error.empty());
}
QTEST_MAIN(AudioEditsTest)
#include "tst_audio_edits.moc"

