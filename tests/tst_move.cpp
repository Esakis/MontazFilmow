#include "core/Append.h"
#include "core/Evaluate.h"
#include "core/History.h"
#include "core/Move.h"
#include "core/Split.h"
#include "core/Trim.h"
#include "core/Validate.h"
#include "audio/AudioMixer.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QElapsedTimer>
#include <QTest>
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace montaz::core;
namespace {
Source source()
{
    Source s; s.durationUs = 5000000; s.width = 640; s.height = 360; s.fpsNum = 30;
    Stream v; v.index = 0; v.kind = StreamKind::Video; v.width = 640; v.height = 360;
    v.fpsNum = 30; v.durationUs = s.durationUs; v.timeBaseNum = 1; v.timeBaseDen = 30;
    Stream a; a.index = 1; a.kind = StreamKind::Audio; a.durationUs = s.durationUs;
    s.streams = {v, a}; return s;
}
const Clip& clip(const Project& p, const Id& id)
{
    const auto it = std::find_if(p.clips.begin(), p.clips.end(), [&](const Clip& c) { return c.id == id; });
    if (it == p.clips.end()) throw std::runtime_error("Brak klipu");
    return *it;
}
const Clip& audioFor(const Project& p, const Clip& v)
{
    const auto it = std::find_if(p.clips.begin(), p.clips.end(), [&](const Clip& c) {
        return c.track == TrackKind::Original && c.linkId && c.linkId == v.linkId;
    });
    if (it == p.clips.end()) throw std::runtime_error("Brak powiązanego dźwięku");
    return *it;
}
FrameRange range(int first, int last)
{
    const auto point = [](int n) { return SourceFramePoint{static_cast<std::uint64_t>(n), n, n, static_cast<TimeUs>(n)*1000000/30}; };
    return {0, 1, 30, point(first), point(last), {last+1, static_cast<TimeUs>(last+1)*1000000/30}};
}
struct Fixture {
    Project p; Id a, b, c;
    Fixture() {
        const auto sa = source(), sb = source(), sc = source(); p.sources = {sa, sb, sc};
        auto x = appendSource(p, sa.id); if (!x) throw std::runtime_error(x.error); a = x.videoClipId; p = *x.project;
        x = appendSource(p, sb.id); if (!x) throw std::runtime_error(x.error); b = x.videoClipId; p = *x.project;
        x = appendSource(p, sc.id); if (!x) throw std::runtime_error(x.error); c = x.videoClipId; p = *x.project;
    }
};
void verifyPair(const Project& p, const Id& id, TimeUs start)
{
    const auto& v = clip(p, id); const auto& a = audioFor(p, v);
    QCOMPARE(v.startUs, start); QCOMPARE(a.startUs, start);
    QVERIFY(v.startFraction == a.startFraction); QCOMPARE(v.sourceId, a.sourceId);
    QVERIFY(v.linkId && a.linkId && v.linkId == a.linkId);
}
bool sameDocument(const Project& a, const Project& b)
{
    return a.id == b.id && a.schemaVersion == b.schemaVersion && a.profile == b.profile
        && a.sources == b.sources && a.clips == b.clips && a.cues == b.cues && a.tracks == b.tracks;
}
}

class MoveTest : public QObject {
    Q_OBJECT
private slots:
    void reorderAndUndo();
    void insertAndReuseSource();
    void freeMoveAndCollision();
    void trimmedSplitAnchor();
    void shiftedNeighborCollision();
    void fractionalReorder();
    void realTrimmedSplit();
};

void MoveTest::reorderAndUndo()
{
    Fixture f; const auto original = f.p;
    const auto result = reorderClip(f.p, f.c, f.a);
    QVERIFY2(result.ok(), result.error.c_str()); QVERIFY(sameDocument(f.p, original));
    const auto& p = *result.project;
    verifyPair(p, f.c, 0); verifyPair(p, f.a, 5000000); verifyPair(p, f.b, 10000000);
    QCOMPARE(projectEndUs(p), TimeUs(15000000)); QCOMPARE(p.clips.size(), original.clips.size());
    ProjectEvaluator evaluator(p);
    for (const auto& entry : {std::pair<TimeUs, Id>{1000000, f.c}, {6000000, f.a}, {11000000, f.b}}) {
        const auto frame = evaluator.evaluate(entry.first);
        QVERIFY(frame); QVERIFY(frame->video); QCOMPARE(frame->video->clip.clipId, entry.second);
        QCOMPARE(frame->audio.size(), std::size_t(1)); QCOMPARE(frame->audio[0].clip.sourceId, frame->video->clip.sourceId);
    }
    for (const auto& old : original.clips) {
        const auto& moved = clip(p, old.id); QCOMPARE(moved.sourceId, old.sourceId);
        QVERIFY(moved.linkId == old.linkId); QCOMPARE(moved.inUs, old.inUs); QCOMPARE(moved.outUs, old.outUs);
    }
    History history(original); QVERIFY(history.apply(p).changed);
    const auto restored = history.undo(); QVERIFY(restored); QVERIFY(sameDocument(*restored, original));
    QVERIFY(!history.canUndo());
    const auto forwards = reorderClip(original, f.a, f.c);
    QVERIFY2(forwards.ok(),forwards.error.c_str());
    verifyPair(*forwards.project,f.b,0); verifyPair(*forwards.project,f.a,5000000); verifyPair(*forwards.project,f.c,10000000);
    QCOMPARE(projectEndUs(*forwards.project),TimeUs(15000000));
    const auto backwards = reorderClip(*forwards.project, f.a, f.b);
    QVERIFY2(backwards.ok(),backwards.error.c_str()); QVERIFY(sameDocument(*backwards.project,original));
}

void MoveTest::insertAndReuseSource()
{
    Fixture f; const auto original = f.p; const auto reused = clip(f.p, f.a).sourceId;
    const auto result = insertSource(f.p, reused, f.b);
    QVERIFY2(result.ok(), result.error.c_str()); QVERIFY(sameDocument(f.p, original));
    const auto& p = *result.project; verifyPair(p, f.a, 0); verifyPair(p, f.b, 10000000); verifyPair(p, f.c, 15000000);
    const auto& added = clip(p, result.videoClipId); QCOMPARE(added.sourceId, reused); QVERIFY(added.id != f.a);
    verifyPair(p, added.id, 5000000); QCOMPARE(projectEndUs(p), TimeUs(20000000));
    History h(original); QVERIFY(h.apply(p).changed); const auto undone = h.undo();
    QVERIFY(undone); QVERIFY(sameDocument(*undone, original));
}

void MoveTest::freeMoveAndCollision()
{
    Fixture f; auto independent = source(); f.p.sources.push_back(independent);
    Clip sound; sound.sourceId = independent.id; sound.streamIndex = 1; sound.track = TrackKind::Original;
    sound.startUs = 20000000; sound.outUs = 5000000; f.p.clips.push_back(sound);
    Clip music = sound; music.id = newId(); music.track = TrackKind::Music; music.startUs = 26000000; f.p.clips.push_back(music);
    Clip voice = sound; voice.id = newId(); voice.track = TrackKind::Voice; voice.startUs = 27000000; f.p.clips.push_back(voice);
    Cue cue; cue.startUs = 29000000; cue.endUs = 33000000; cue.text = "Napisy"; f.p.cues.push_back(cue);
    const auto original = f.p; QVERIFY2(validateProject(f.p).ok(), "Projekt wejściowy jest niepoprawny");
    const auto rejected = moveClip(f.p, f.a, {20000000, {}});
    QVERIFY(!rejected.ok()); QVERIFY(!rejected.error.empty()); QVERIFY(sameDocument(f.p, original));
    const auto negative = moveClip(f.p, f.a, {-1, {}});
    QVERIFY(!negative.ok()); QVERIFY(!negative.error.empty()); QVERIFY(sameDocument(f.p, original));
    const auto moved = moveClip(f.p, f.a, {15000000, {}});
    QVERIFY2(moved.ok(), moved.error.c_str()); QVERIFY(sameDocument(f.p, original));
    verifyPair(*moved.project, f.a, 15000000); verifyPair(*moved.project, f.b, 5000000); verifyPair(*moved.project, f.c, 10000000);
    QVERIFY(clip(*moved.project, sound.id) == sound); QVERIFY(clip(*moved.project, music.id) == music);
    QVERIFY(clip(*moved.project, voice.id) == voice); QVERIFY(moved.project->cues == original.cues);
    QCOMPARE(projectEndUs(*moved.project), TimeUs(33000000));
    History h(original); QVERIFY(h.apply(*moved.project).changed); const auto undone = h.undo();
    QVERIFY(undone); QVERIFY(sameDocument(*undone, original));
}

void MoveTest::trimmedSplitAnchor()
{
    Project p; const auto s = source(); p.sources = {s};
    const auto appended = appendSource(p, s.id); QVERIFY2(appended.ok(), appended.error.c_str());
    const auto trimmed = trimClip(*appended.project, appended.videoClipId, {range(30, 119), true, true});
    QVERIFY2(trimmed.project, trimmed.error.c_str());
    const auto split = splitClip(*trimmed.project, appended.videoClipId, 2500000);
    QVERIFY2(split.project, split.error.c_str()); auto original = *split.project;
    const auto leftLink = clip(original, appended.videoClipId).linkId;
    std::erase_if(original.clips, [&](const Clip& c) { return c.linkId && c.linkId == leftLink; });
    QVERIFY2(validateProject(original).ok(), "Niepoprawny projekt po podziale");
    const auto& beforeVideo = clip(original, split.rightVideoClipId); const auto& beforeAudio = audioFor(original, beforeVideo);
    QVERIFY(beforeVideo.trimTiming); QVERIFY(beforeAudio.trimTiming);
    const PreciseTimeUs oldStart{beforeVideo.startUs, beforeVideo.startFraction};
    const PreciseTimeUs target{0, Submicrosecond(1, 3)};
    const auto delta = subtractPreciseTime(target, oldStart);
    const auto moved = moveClip(original, beforeVideo.id, target);
    QVERIFY2(moved.ok(), moved.error.c_str());
    const auto& video = clip(*moved.project, beforeVideo.id); const auto& audio = audioFor(*moved.project, video);
    QVERIFY(video.trimTiming); QVERIFY(audio.trimTiming);
    for (const auto* pair : {&beforeVideo, &beforeAudio}) {
        const auto& after = clip(*moved.project, pair->id);
        const auto& old = *pair->trimTiming; const auto& now = *after.trimTiming;
        QVERIFY(now.sourceIn == old.sourceIn); QVERIFY(now.sourceOut == old.sourceOut);
        QVERIFY(now.frameIn == old.frameIn); QVERIFY(now.audioSourceOrigin == old.audioSourceOrigin);
        QVERIFY(now.audioSourceEnd == old.audioSourceEnd);
        QVERIFY(now.audioTimelineOrigin == addSignedPreciseTime(old.audioTimelineOrigin, delta));
    }
    QVERIFY(video.startFraction == target.fraction); QVERIFY(audio.startFraction == target.fraction);
    QCOMPARE(video.startUs, TimeUs(0)); QCOMPARE(audio.startUs, TimeUs(0));
    QVERIFY(video.trimTiming->audioTimelineOrigin.wholeUs < 0);
    History h(original); QVERIFY(h.apply(*moved.project).changed); const auto undone = h.undo();
    QVERIFY(undone); QVERIFY(sameDocument(*undone, original));
}

void MoveTest::shiftedNeighborCollision()
{
    Fixture f; const auto s=source(); f.p.sources.push_back(s);
    Clip independent; independent.sourceId=s.id; independent.streamIndex=1; independent.track=TrackKind::Original;
    independent.startUs=15000000; independent.outUs=5000000; f.p.clips.push_back(independent);
    Clip music=independent; music.id=newId(); music.track=TrackKind::Music; music.startUs=2000000; f.p.clips.push_back(music);
    Clip voice=independent; voice.id=newId(); voice.track=TrackKind::Voice; voice.startUs=4000000; f.p.clips.push_back(voice);
    Cue cue; cue.startUs=1500000; cue.endUs=3100000; cue.text="Napisy"; f.p.cues.push_back(cue);
    QVERIFY(validateProject(f.p).ok()); const auto original=f.p;
    const auto rejected=insertSource(f.p,clip(f.p,f.a).sourceId,f.b);
    QVERIFY(!rejected.ok()); QVERIFY(!rejected.error.empty()); QVERIFY(sameDocument(f.p,original));
    const auto reordered=reorderClip(f.p,f.c,f.a); QVERIFY2(reordered.ok(),reordered.error.c_str());
    QVERIFY(clip(*reordered.project,independent.id)==independent);
    QVERIFY(clip(*reordered.project,music.id)==music); QVERIFY(clip(*reordered.project,voice.id)==voice);
    QVERIFY(reordered.project->cues==original.cues);
    QCOMPARE(projectEndUs(*reordered.project),TimeUs(20000000));
}

void MoveTest::fractionalReorder()
{
    Project p; const auto s=source(); p.sources={s};
    const auto a=appendFrameRange(p,s.id,range(0,0)); QVERIFY2(a.ok(),a.error.c_str());
    const auto b=appendFrameRange(*a.project,s.id,range(0,0)); QVERIFY2(b.ok(),b.error.c_str());
    const auto c=appendFrameRange(*b.project,s.id,range(0,0)); QVERIFY2(c.ok(),c.error.c_str());
    QCOMPARE(projectEndUs(*c.project),TimeUs(100000));
    const auto result=reorderClip(*c.project,c.videoClipId,a.videoClipId); QVERIFY2(result.ok(),result.error.c_str());
    verifyPair(*result.project,c.videoClipId,0);
    verifyPair(*result.project,a.videoClipId,33333);
    verifyPair(*result.project,b.videoClipId,66666);
    QVERIFY(clip(*result.project,a.videoClipId).startFraction==Submicrosecond(1,3));
    QVERIFY(clip(*result.project,b.videoClipId).startFraction==Submicrosecond(2,3));
    QCOMPARE(projectEndUs(*result.project),TimeUs(100000));
    History history(*c.project); QVERIFY(history.apply(*result.project).changed);
    const auto restored=history.undo(); QVERIFY(restored); QVERIFY(sameDocument(*restored,*c.project));
    const auto redone=history.redo(); QVERIFY(redone); QVERIFY(sameDocument(*redone,*result.project));
}

void MoveTest::realTrimmedSplit()
{
    const auto filename=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t17-numbered-30.mp4"));
    const std::filesystem::path file(filename.toStdWString());
    const auto probed=montaz::media::probe(file); QVERIFY2(bool(probed),probed.error.c_str());
    Project p; p.sources={probed.source};
    const auto appended=appendSource(p,probed.source.id); QVERIFY2(appended.ok(),appended.error.c_str());
    montaz::media::FrameIndex index(file);
    const auto wait=[&](std::uint64_t id) {
        QElapsedTimer timer; timer.start();
        while(timer.elapsed()<30000) { auto r=index.takeResult(); if(r && r->requestId==id) return *r; QTest::qWait(2); }
        throw std::runtime_error("Indeks mediów nie odpowiedział");
    };
    const auto first=wait(index.at(30)), last=wait(index.at(119)), end=wait(index.boundaryAfter(119));
    QVERIFY(first.entry && last.entry && end.boundary && first.entry->presentationUs && last.entry->presentationUs);
    const auto point=[](const montaz::media::FrameIndexEntry& e) {
        return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};
    };
    const FrameRange actual{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,
                            point(*first.entry),point(*last.entry),{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed=trimClip(*appended.project,appended.videoClipId,{actual,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto split=splitClip(*trimmed.project,appended.videoClipId,2500000); QVERIFY2(split.project,split.error.c_str());
    auto original=*split.project; const auto leftLink=clip(original,appended.videoClipId).linkId;
    std::erase_if(original.clips,[&](const Clip& c){return c.linkId && c.linkId==leftLink;});
    QVERIFY(validateProject(original).ok());
    const auto moved=moveClip(original,split.rightVideoClipId,{0,{}}); QVERIFY2(moved.ok(),moved.error.c_str());
    verifyPair(*moved.project,split.rightVideoClipId,0);
    montaz::audio::AudioMixer before(original), after(*moved.project);
    std::vector<float> prior(72000*2), shifted(72000*2);
    const auto br=before.readInto(120000,prior), ar=after.readInto(0,shifted);
    QVERIFY2(bool(br),br.error.c_str()); QVERIFY2(bool(ar),ar.error.c_str());
    QCOMPARE(shifted,prior);
    ProjectEvaluator eval(*moved.project); montaz::media::VideoReader reader; QVERIFY(bool(reader.open(file)));
    for(int i=0;i<45;++i) {
        const auto plan=eval.evaluateFrame(i); QVERIFY(plan && plan->video);
        const auto frame=montaz::media::readPlannedVideoFrame(reader,plan->video->clip); QVERIFY2(frame.frame,frame.error.c_str());
        QCOMPARE(frame.frame->presentationIndex,static_cast<std::uint64_t>(75+i));
        const auto image=montaz::render::renderCpuFrame(*frame.frame,640,360);
        int number=0;
        for(int bit=0;bit<8;++bit) {
            int sum=0; for(int y=-1;y<=1;++y) for(int x=-1;x<=1;++x) {
                const auto o=static_cast<std::size_t>((320+y)*image.stride+(36+48*bit+x)*4);
                sum+=(image.pixels[o]+image.pixels[o+1]+image.pixels[o+2])/3;
            }
            QVERIFY(sum/9<70 || sum/9>180); if(sum/9>180) number|=1<<bit;
        }
        QCOMPARE(number,76+i);
    }
    QVERIFY(!eval.evaluateFrame(45));
    History h(original); QVERIFY(h.apply(*moved.project).changed); const auto restored=h.undo();
    QVERIFY(restored); QVERIFY(sameDocument(*restored,original));
    montaz::audio::AudioMixer undo(*restored); std::vector<float> undoPcm(72000*2);
    const auto ur=undo.readInto(120000,undoPcm); QVERIFY2(bool(ur),ur.error.c_str()); QCOMPARE(undoPcm,prior);
    qInfo("Media: 45 obrazow 76..120, 72000 ramek stereo; PCM po przeniesieniu i undo zgodny");
}

QTEST_GUILESS_MAIN(MoveTest)
#include "tst_move.moc"
