#include "preview/Peaks.h"
#include "preview/Thumbnails.h"
#include "preview/TimelineMedia.h"
#include "preview/AudioOutput.h"
#include "core/Append.h"
#include "core/AudioEdits.h"
#include "core/ChangeRate.h"
#include "core/Trim.h"
#include "core/Validate.h"
#include "media/Probe.h"
#include "media/FrameIndex.h"
#include "audio/AudioReader.h"
#include "audio/AudioMixer.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "app/EditorController.h"
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QElapsedTimer>
#include <QProcess>
#include <functional>
#include <numbers>

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QTest>
#include <QUuid>

#include <array>
#include <cstdio>
#include <cmath>
#include <filesystem>

using namespace montaz;

namespace {
QString makeImpulse(const QString& dir) {
    const QString path=QDir(dir).filePath("ui-impulse.wav"); QFile file(path);
    if(!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return {};
    QDataStream out(&file); out.setByteOrder(QDataStream::LittleEndian); constexpr quint32 frames=144000;
    out.writeRawData("RIFF",4);out<<quint32(36+frames*4);out.writeRawData("WAVEfmt ",8);out<<quint32(16)<<quint16(1)<<quint16(2)<<quint32(48000)<<quint32(192000)<<quint16(4)<<quint16(16);out.writeRawData("data",4);out<<quint32(frames*4);
    for(quint32 i=0;i<frames;++i) {const qint16 left=i==96000 ? 24576 : 0, right=i==96000 ? -24576 : 0;out<<left<<right;}
    if(out.status()!=QDataStream::Ok)return {}; file.close();return path;
}
}

class PeaksTest : public QObject {
    Q_OBJECT
private slots:
    void trimmedRateMapping();
    void stereoExtremaAndImpulse();
    void thumbnailMapping();
    void thumbnailWindowMapping();
    void windowWorkflow();
    void stageAcceptance();
};

void PeaksTest::trimmedRateMapping()
{
    core::AudioClipRange range{};
    range.clip.track = core::TrackKind::Music;
    range.clip.startUs = 3000000;
    range.clip.inUs = 1000000;
    range.clip.outUs = 4000000;
    range.clip.rateNum = 1;
    range.clip.rateDen = 2;
    range.end = core::clipEndTime(range.clip);
    // Impuls w źródle przy 2 s pojawia się na osi w 5 s.
    QCOMPARE(preview::peakSampleBoundary(range, {3000000, {}}), std::int64_t(48000));
    QCOMPARE(preview::peakSampleBoundary(range, {5000000, {}}), std::int64_t(96000));
    QCOMPARE(preview::peakSampleBoundary(range, {7000000, {}}), std::int64_t(144000));
    range.clip.rateNum = 2;
    range.clip.rateDen = 1;
    range.end = core::clipEndTime(range.clip);
    QCOMPARE(preview::peakSampleBoundary(range, {3500000, {}}), std::int64_t(96000));
}

void PeaksTest::stereoExtremaAndImpulse()
{
    const QString dir = QDir(QString::fromUtf8(PEAKS_OUTPUT_PATH)).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("impulse.wav"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 frames = 144000;
    out.writeRawData("RIFF", 4); out << quint32(36 + frames * 4);
    out.writeRawData("WAVEfmt ", 8); out << quint32(16) << quint16(1) << quint16(2)
        << quint32(48000) << quint32(192000) << quint16(4) << quint16(16);
    out.writeRawData("data", 4); out << quint32(frames * 4);
    for (quint32 i = 0; i < frames; ++i) {
        // Dwie różne skrajności wyłącznie w prawym kanale, na granicy przedziałów.
        const qint16 left = i == 96000 ? qint16(16384) : qint16(0);
        const qint16 right = i == 95999 ? qint16(-24576) : i == 96000 ? qint16(8192) : qint16(0);
        out << left << right;
    }
    QCOMPARE(out.status(), QDataStream::Ok);
    file.close();

    core::AudioClipRange range{};
    range.sourcePath = std::filesystem::path(path.toStdWString());
    range.availability = core::SourceAvailability::Available;
    range.clip.track = core::TrackKind::Music;
    range.clip.streamIndex = 0;
    range.clip.startUs = 3000000;
    range.clip.inUs = 1000000;
    range.clip.outUs = 3000000;
    range.clip.rateNum = 1;
    range.clip.rateDen = 2;
    range.end = core::clipEndTime(range.clip);
    const std::array<std::int64_t, 4> boundaries{48000, 95999, 96000, 96001};
    const auto result = preview::readPeaks(range, boundaries);
    QVERIFY2(result.error.empty(), result.error.c_str());
    QCOMPARE(result.bins.size(), std::size_t(3));
    QVERIFY(std::abs(result.bins[0].minimum) < 0.0001f);
    QVERIFY(std::abs(result.bins[0].maximum) < 0.0001f);
    QVERIFY(std::abs(result.bins[1].minimum + 0.75f) < 0.0001f);
    QVERIFY(std::abs(result.bins[1].maximum) < 0.0001f);
    QVERIFY(std::abs(result.bins[2].minimum - 0.25f) < 0.0001f);
    QVERIFY(std::abs(result.bins[2].maximum - 0.5f) < 0.0001f);
    QCOMPARE(preview::peakSampleBoundary(range, {5000000, {}}), boundaries[2]);
    qInfo().noquote() << "Sygnał T46:" << path;
}

void PeaksTest::thumbnailMapping() {
    const QString file=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("t17-numbered-30.mp4"); const std::filesystem::path path(file.toStdWString());
    const auto source=media::probe(path); QVERIFY2(bool(source),source.error.c_str()); core::Project p; p.sources={source.source};
    const auto appended=core::appendSource(p,source.source.id); QVERIFY2(appended.ok(),appended.error.c_str());
    media::FrameIndex index(path); auto wait=[&](std::uint64_t id){QElapsedTimer timer;timer.start();while(timer.elapsed()<30000){auto r=index.takeResult();if(r && r->requestId==id)return *r;QTest::qWait(5);}throw std::runtime_error("Frame index timeout");};
    const auto first=wait(index.at(30)),last=wait(index.at(119)),end=wait(index.boundaryAfter(119)); QVERIFY(first.entry && last.entry && end.boundary && first.entry->presentationUs && last.entry->presentationUs);
    const auto point=[](const media::FrameIndexEntry& e){return core::SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};};
    const core::FrameRange range{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,point(*first.entry),point(*last.entry),{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed=core::trimClip(*appended.project,appended.videoClipId,{range,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto slower=core::changeRate(*trimmed.project,appended.videoClipId,1,2); QVERIFY2(slower.ok(),slower.error.c_str());
    core::ProjectEvaluator evaluator(*slower.project);
    for(const auto& [time,expected]:{std::pair<core::TimeUs,int>{1000000,31},{3000000,61},{5000000,91}}) {
        const auto plan=evaluator.evaluate(time); QVERIFY(plan && plan->video); const auto result=preview::readThumbnail(plan->video->clip); QVERIFY2(result.error.isEmpty(),qPrintable(result.error)); QVERIFY(!result.image.isNull());
        QCOMPARE(result.image.size(),QSize(preview::thumbnailWidth,preview::thumbnailHeight));
        int number=0; for(int bit=0;bit<8;++bit) {const int x=qRound((36+bit*48)*result.image.width()/640.0),y=qRound(320*result.image.height()/360.0);int sum=0;for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx)sum+=qGray(result.image.pixel(x+dx,y+dy)); if(sum/9>180)number|=1<<bit;else QVERIFY(sum/9<70);}
        qInfo()<<"thumbnail timeline"<<time<<"source"<<plan->video->clip.sourceUs<<"number"<<number; QCOMPARE(number,expected);
    }
}

void PeaksTest::thumbnailWindowMapping() {
    const QString dir=QDir(QString::fromUtf8(PEAKS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const QString file=QDir(dir).filePath("one-white-frame.mp4"); QProcess ff;
    ff.start(QString::fromUtf8(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i","color=c=black:s=640x360:r=30:d=5","-vf",R"(drawbox=x=0:y=0:w=iw:h=ih:color=white:t=fill:enable='eq(n,37)')","-c:v","libx264","-preset","ultrafast","-pix_fmt","yuv420p","-g","60","-bf","3",file});
    QVERIFY(ff.waitForStarted(10000)); QVERIFY(ff.waitForFinished(60000)); QVERIFY2(ff.exitStatus()==QProcess::NormalExit && ff.exitCode()==0,ff.readAllStandardError().constData());
    const std::filesystem::path path(file.toStdWString()); const auto source=media::probe(path); QVERIFY2(bool(source),source.error.c_str()); core::Project p; p.sources={source.source};
    const auto appended=core::appendSource(p,source.source.id); QVERIFY2(appended.ok(),appended.error.c_str());
    media::FrameIndex index(path); auto wait=[&](std::uint64_t id){QElapsedTimer timer;timer.start();while(timer.elapsed()<30000){auto r=index.takeResult();if(r && r->requestId==id)return *r;QTest::qWait(5);}throw std::runtime_error("Frame index timeout");};
    const auto first=wait(index.at(30)), last=wait(index.at(119)), end=wait(index.boundaryAfter(119)); QVERIFY(first.entry && last.entry && end.boundary && first.entry->presentationUs && last.entry->presentationUs);
    const auto point=[](const media::FrameIndexEntry& e){return core::SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};};
    const core::FrameRange range{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,point(*first.entry),point(*last.entry),{end.boundary->pts,end.boundary->timeUs}};
    const auto trimmed=core::trimClip(*appended.project,appended.videoClipId,{range,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto slower=core::changeRate(*trimmed.project,appended.videoClipId,1,2); QVERIFY2(slower.ok(),slower.error.c_str());
    QCOMPARE(core::clipEndUs(slower.project->clips.front()),core::TimeUs(7000000));
    QQmlApplicationEngine engine;engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(engine.rootObjects().size(),1);
    auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();
    auto* c=w->findChild<app::EditorController*>();QVERIFY(c);QVERIFY(c->replaceDocument(*slower.project));QTRY_VERIFY_WITH_TIMEOUT(!c->checkingSources(),30000);
    std::function<QQuickItem*(QQuickItem*)> findTile;findTile=[&](QQuickItem* root)->QQuickItem*{if(!root)return nullptr;if(root->objectName()==QStringLiteral("timelineClip") && root->isVisible() && root->property("clipId").toString()==QString::fromStdString(appended.videoClipId))return root;for(auto* child:root->childItems())if(auto* item=findTile(child))return item;return nullptr;};
    QTRY_VERIFY_WITH_TIMEOUT(findTile(w->contentItem()),5000);auto* tile=findTile(w->contentItem());auto* media=c->timelineMedia();QVERIFY(media);
    QTRY_VERIFY_WITH_TIMEOUT(media->requestCount()>0,30000);QTRY_VERIFY_WITH_TIMEOUT(media->cacheBytes()>0,30000);QTRY_VERIFY_WITH_TIMEOUT(media->pendingRequestCount()==0,30000);QTest::qWait(200);
    const auto sample=[&](double x){const auto img=w->grabWindow();const auto scene=tile->mapToScene(QPointF(x,25));const QPoint point(qRound(scene.x()*img.width()/w->width()),qRound(scene.y()*img.height()/w->height()));return img.rect().contains(point) ? qGray(img.pixel(point)) : -1;};
    const int white=sample(26),black=sample(78);qInfo()<<"Axis thumbnails source frame 38 at timeline 1.5 s"<<white<<"next black at 2.5 s"<<black;
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("single-frame-axis.png")));QVERIFY(white>120);QVERIFY(black<70);
    qInfo().noquote()<<"T46 single-frame window:"<<dir;w->close();
}

void PeaksTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(PEAKS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const QString impulse=makeImpulse(dir); QVERIFY(!impulse.isEmpty()); qInfo().noquote()<<"T46 UI begin:"<<dir; std::fflush(nullptr);
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); auto* c=w->findChild<app::EditorController*>(); QVERIFY(c);
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH)); c->importUrls({QUrl::fromLocalFile(fixtures.filePath("A.mp4")),QUrl::fromLocalFile(fixtures.filePath("B.mp4")),QUrl::fromLocalFile(impulse)});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),3); QTRY_VERIFY_WITH_TIMEOUT(!c->checkingSources(),30000);
    auto id=[&](int row){auto* m=c->sourceModel();return m->data(m->index(row,0),app::SourceModel::SourceIdRole).toString();};
    qInfo()<<"UI imported"; std::fflush(nullptr);
    QVERIFY(c->appendSource(id(0))); QVERIFY(c->appendSource(id(1))); QVERIFY(c->addAudioSource(id(2),app::ClipModel::Music,1000000)); qInfo()<<"UI clips appended"; std::fflush(nullptr);
    auto edited=c->project(); core::Id impulseId,firstVideo,secondVideo;
    for(auto& clip:edited.clips) {if(clip.track==core::TrackKind::Music){impulseId=clip.id;clip.inUs=1000000;clip.outUs=3000000;} if(clip.track==core::TrackKind::Video && clip.startUs==0)firstVideo=clip.id;if(clip.track==core::TrackKind::Video && clip.startUs==5000000)secondVideo=clip.id;}
    QVERIFY(!impulseId.empty() && !firstVideo.empty() && !secondVideo.empty());
    auto slow=core::changeRate(edited,impulseId,1,2); QVERIFY2(slow.ok(),slow.error.c_str()); QString error; QVERIFY2(c->apply(*slow.project,&error),qPrintable(error));
    std::function<QQuickItem*(QQuickItem*,const std::function<bool(QQuickItem*)>&)> find;
    find=[&](QQuickItem* root,const std::function<bool(QQuickItem*)>& pred)->QQuickItem*{if(!root)return nullptr;if(pred(root))return root;for(auto* child:root->childItems())if(auto* x=find(child,pred))return x;return nullptr;};
    auto named=[&](const char* name){return find(w->contentItem(),[&](QQuickItem* item){return item->objectName()==QString::fromLatin1(name) && item->isVisible();});};
    auto tile=[&](const core::Id& id){return find(w->contentItem(),[&](QQuickItem* item){return item->objectName()==QStringLiteral("timelineClip") && item->isVisible() && item->property("clipId").toString()==QString::fromStdString(id);});};
    qInfo()<<"UI trimmed and rate applied"; std::fflush(nullptr);
    auto* media=c->timelineMedia(); QVERIFY(media); auto* viewport=named("timelineViewport"); auto* timeline=named("timeline"); QVERIFY(viewport && timeline);
    QTRY_VERIFY_WITH_TIMEOUT(media->requestCount()>0,30000); QTRY_VERIFY_WITH_TIMEOUT(media->cacheBytes()>0,30000); QTRY_VERIFY_WITH_TIMEOUT(media->pendingRequestCount()==0,30000);
    QTRY_VERIFY_WITH_TIMEOUT(tile(firstVideo) && tile(impulseId),5000); QTest::qWait(200);
    QElapsedTimer shotTime; shotTime.start(); const auto preWave=w->grabWindow(); qInfo()<<"Initial grabWindow ms"<<shotTime.elapsed()<<"size"<<preWave.size(); std::fflush(nullptr);
    QVERIFY(preWave.save(QDir(dir).filePath("before-wave-check.png")));
    auto colored=[&](QQuickItem* item,bool blue){const auto img=w->grabWindow();const auto origin=item->mapToScene(QPointF(0,0));const double sx=double(img.width())/w->width(),sy=double(img.height())/w->height();int count=0;
        const QRect rect(qRound((origin.x()+3)*sx),qRound((origin.y()+18)*sy),qRound(std::max(0.0,item->width()-6)*sx),qRound(std::max(0.0,item->height()-20)*sy));
        for(int y=std::max(0,rect.top());y<=std::min(img.height()-1,rect.bottom());++y)for(int x=std::max(0,rect.left());x<=std::min(img.width()-1,rect.right());++x){const auto c=img.pixelColor(x,y);if(blue ? c.blue()>120 && c.blue()>c.red()*1.5 : c.red()>120 && c.red()>c.blue()*1.5 && c.red()>c.green()*1.5)++count;}return count;};
    QTRY_VERIFY_WITH_TIMEOUT(colored(tile(firstVideo),false)>20,30000); qInfo()<<"UI red thumbnail confirmed"; std::fflush(nullptr);
    auto waveHeight=[&](double timelineSeconds){const auto img=w->grabWindow();auto* lane=named("musicLane");if(!lane)return 0; const double scale=timeline->property("pixelsPerSecond").toDouble(); const auto origin=lane->mapToScene(QPointF(timelineSeconds*scale,0)); const double sx=double(img.width())/w->width(),sy=double(img.height())/w->height(); int count=0;
        for(int y=qRound((origin.y()+18)*sy);y<qRound((origin.y()+lane->height()-2)*sy);++y)for(int x=qRound(origin.x()*sx)-3;x<=qRound(origin.x()*sx)+3;++x)if(img.rect().contains(x,y)){const auto c=img.pixelColor(x,y);if(c.red()>100 && c.green()>110 && c.blue()>155 && c.blue()>c.green()+15)++count;}return count;};
    QTRY_VERIFY_WITH_TIMEOUT(waveHeight(3.0)>10,30000); const auto spike=waveHeight(3.0),quiet=waveHeight(2.0); QVERIFY(spike>quiet+5); qInfo()<<"Waveform pixel count at 3 s"<<spike<<"quiet at 2 s"<<quiet;
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("impulse-and-thumbnails.png")));
    qInfo()<<"UI source impulse at 2 s, trimmed 1 s, rate 1/2, timeline 3 s"<<"requests"<<media->requestCount()<<"cache"<<media->cacheBytes();
    QVERIFY(media->cacheBytes()<=media->cacheLimitBytes()); QVERIFY(media->pendingRequestCount()<=media->requestLimit());
    auto* zoom=named("timelineZoomInButton"); QVERIFY(zoom && zoom->isEnabled()); const double scaleBefore=timeline->property("pixelsPerSecond").toDouble();
    for(int i=0;i<4;++i) QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,zoom->mapToScene(QPointF(zoom->width()/2,zoom->height()/2)).toPoint());
    const double scaleAfter=timeline->property("pixelsPerSecond").toDouble(); QVERIFY(scaleAfter>scaleBefore); qInfo()<<"Fast zoom px/s"<<scaleBefore<<"->"<<scaleAfter;
    // Remove the first shot immediately after zoom; the blue B takes its place.
    QVERIFY(c->selectClip(QString::fromStdString(firstVideo))); QVERIFY(c->removeSelectedClip(true));
    QTRY_VERIFY_WITH_TIMEOUT(tile(secondVideo),5000); QTest::qWait(200); QTRY_VERIFY_WITH_TIMEOUT(media->pendingRequestCount()==0,30000);
    QTRY_VERIFY_WITH_TIMEOUT(colored(tile(secondVideo),true)>20,30000);
    const int blueCount=colored(tile(secondVideo),true),redCount=colored(tile(secondVideo),false);
    qInfo()<<"After zoom and remove blue pixels"<<blueCount<<"red pixels"<<redCount;
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("after-remove.png"))); QVERIFY(redCount==0);
    // Make a long document with 1000 distinct shots while keeping one synthetic source.
    auto many=c->project(); core::Clip sample;bool found=false;for(const auto& clip:many.clips)if(clip.id==secondVideo){sample=clip;found=true;break;} QVERIFY(found);sample.linkId.reset();many.clips.clear();
    for(int i=0;i<1000;++i){auto clip=sample;clip.id=core::newId();clip.startUs=std::int64_t(i)*5000000;many.clips.push_back(clip);}
    QVERIFY2(c->apply(many,&error),qPrintable(error)); viewport->setProperty("contentX",0); const auto requestsBefore=media->requestCount();
    QTRY_VERIFY_WITH_TIMEOUT(tile(many.clips.front().id),5000);
    for(int i=0;i<12;++i) {const double max=std::max(0.0,viewport->property("contentWidth").toDouble()-viewport->width());viewport->setProperty("contentX",(i%2 ? 0.9 : 0.1)*max);QCoreApplication::processEvents(); QVERIFY(media->pendingRequestCount()<=media->requestLimit()); QVERIFY(media->cacheBytes()<=media->cacheLimitBytes());}
    QTest::qWait(250); QTRY_VERIFY_WITH_TIMEOUT(media->pendingRequestCount()==0,30000); QVERIFY(media->cacheBytes()<=media->cacheLimitBytes()); QVERIFY(media->pendingRequestCount()<=media->requestLimit());
    const auto requests=media->requestCount()-requestsBefore; qInfo()<<"1000 clips"<<"requests"<<requests<<"cache"<<media->cacheBytes()<<"limit"<<media->cacheLimitBytes()<<"pending limit"<<media->requestLimit();
    QVERIFY(requests>0); QVERIFY(requests<1000); QVERIFY(w->grabWindow().save(QDir(dir).filePath("thousand-clips.png")));
    QVERIFY(c->replaceDocument(core::Project{})); QTRY_VERIFY_WITH_TIMEOUT(!tile(secondVideo),5000); QTest::qWait(250); QTRY_VERIFY_WITH_TIMEOUT(media->pendingRequestCount()==0,30000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("new-document.png"))); qInfo().noquote()<<"T46 window:"<<dir; w->close();
}

void PeaksTest::stageAcceptance() {
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    auto probe=[&](const char* name){return media::probe(std::filesystem::path(fixtures.filePath(QString::fromLatin1(name)).toStdWString()));};
    const auto a=probe("A.mp4"), music=probe("music.wav"), voice=probe("voice.mp3");
    QVERIFY2(bool(a),a.error.c_str()); QVERIFY2(bool(music),music.error.c_str()); QVERIFY2(bool(voice),voice.error.c_str());
    core::Project p; p.sources={a.source,music.source,voice.source}; auto shot=core::appendSource(p,a.source.id); QVERIFY2(shot.ok(),shot.error.c_str());
    auto m=core::addAudioClip(*shot.project,music.source.id,core::TrackKind::Music,0); QVERIFY2(m.project,m.error.c_str());
    auto mt=core::trimAudioClip(*m.project,m.clipId,core::TrimEdge::End,5000000); QVERIFY2(mt.project,mt.error.c_str());
    auto v=core::addAudioClip(*mt.project,voice.source.id,core::TrackKind::Voice,1000000); QVERIFY2(v.project,v.error.c_str());
    auto vt=core::trimAudioClip(*v.project,v.clipId,core::TrimEdge::End,3000000); QVERIFY2(vt.project,vt.error.c_str());
    auto slow=core::changeRate(*vt.project,v.clipId,1,2); QVERIFY2(slow.ok(),slow.error.c_str());
    QCOMPARE(core::projectEndUs(*slow.project),core::TimeUs(5000000));
    audio::AudioMixer mixer(*slow.project); QCOMPARE(mixer.endSample(),std::int64_t(240000));
    const QString dir=QDir(QString::fromUtf8(PEAKS_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const QString output=QDir(dir).filePath("stage06.mp4");
    try {exporting::RenderJob job(*slow.project); const auto result=job.run(std::filesystem::path(output.toStdWString()),[&](const auto& file,const auto& r){return exporting::verifyOutput(file,slow.project->profile,r);}); QCOMPARE(result.videoFrames,std::int64_t(150)); QCOMPARE(result.audioSamples,std::int64_t(240000));}
    catch(const std::exception& e){QFAIL(e.what());}
    audio::AudioReader reader; auto opened=reader.open(std::filesystem::path(output.toStdWString())); QVERIFY2(bool(opened),opened.error.c_str());
    auto amplitude=[](const std::vector<float>& data,int channel,int hz,int sampleRate){double re=0,im=0; const auto n=data.size()/2;for(std::size_t i=0;i<n;++i){const double phase=2*std::numbers::pi*hz*double(i)/sampleRate;re+=data[2*i+channel]*std::cos(phase);im+=data[2*i+channel]*std::sin(phase);}return 2*std::hypot(re,im)/double(n);};
    for(auto at:{std::int64_t(24000),std::int64_t(120000),std::int64_t(216000)}) {
        const auto mixed=mixer.read(at,12000); const auto decoded=reader.read(at,12000); QVERIFY2(bool(mixed),mixed.error.c_str()); QVERIFY2(bool(decoded),decoded.error.c_str());
        QCOMPARE(decoded.samples.size(),std::size_t(24000));
        for(int ch=0;ch<2;++ch) {const auto a220=amplitude(decoded.samples,ch,220,48000), a440=amplitude(decoded.samples,ch,440,48000), a660=amplitude(decoded.samples,ch,660,48000); double error=0;
            for(int i=0;i<12000;++i){const double d=decoded.samples[2*i+ch]-mixed.samples[2*i+ch];error+=d*d;} error=std::sqrt(error/12000);
            qInfo()<<"stage exported"<<at<<"channel"<<ch<<"220/440/660"<<a220<<a440<<a660<<"RMSE"<<error;
            QVERIFY(a220>0.02); QVERIFY(a440>0.02); if(at==24000) QVERIFY(a660<0.005); else QVERIFY(a660>0.02); QVERIFY(error<0.03);
        }
    }
    preview::AudioOutput device; device.startRange(std::make_shared<const core::Project>(*slow.project),1,{2000000,{}},{2500000,{}});
    QElapsedTimer timer; timer.start(); QByteArray bytes; QAudioFormat fmt; qint64 next=-1,last=-1; quint64 generation=0;
    while(timer.elapsed()<10000) {const auto d=device.diagnostics();const auto f=d.deviceFormat;const int n=f.bytesPerFrame();
        if(d.deviceGeneration && f.isValid() && f.channelCount()==2 && n>0 && !d.lastAcceptedPcm.isEmpty() && d.lastAcceptedFirstDeviceFrame!=last) {
            if(generation!=d.generation || fmt!=f || (next>=0 && next!=d.lastAcceptedFirstDeviceFrame)){bytes.clear();generation=d.generation;fmt=f;next=d.lastAcceptedFirstDeviceFrame;}
            last=d.lastAcceptedFirstDeviceFrame;if(last==next){bytes+=d.lastAcceptedPcm;next+=d.lastAcceptedPcm.size()/n;} if(bytes.size()/n>=f.sampleRate()/4)break;
        }QTest::qWait(2);
    }
    device.stop(); QVERIFY(fmt.isValid()); const int frameBytes=fmt.bytesPerFrame(); const auto n=bytes.size()/frameBytes; QVERIFY(n>=fmt.sampleRate()/4);
    std::vector<float> pcm;pcm.reserve(std::size_t(n)*2);for(qsizetype i=0;i<n;++i)for(int ch=0;ch<2;++ch)pcm.push_back(fmt.normalizedSampleValue(bytes.constData()+i*frameBytes+ch*fmt.bytesPerSample()));
    for(int ch=0;ch<2;++ch) {const auto a220=amplitude(pcm,ch,220,fmt.sampleRate()),a440=amplitude(pcm,ch,440,fmt.sampleRate()),a660=amplitude(pcm,ch,660,fmt.sampleRate()); qInfo()<<"stage QAudioSink channel"<<ch<<"220/440/660"<<a220<<a440<<a660<<"frames"<<n<<"rate"<<fmt.sampleRate(); QVERIFY(a220>0.02); QVERIFY(a440>0.02); QVERIFY(a660>0.02);}
    qInfo().noquote()<<"stage 06 export:"<<output;
}

QTEST_MAIN(PeaksTest)
#include "tst_peaks.moc"
