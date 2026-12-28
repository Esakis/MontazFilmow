#include "cache/ProxyJob.h"
#include "media/FrameIndex.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QImage>

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>
#include <atomic>
#include <set>
#include <thread>

using namespace montaz::cache;
using namespace montaz::media;

namespace {
std::filesystem::path native(const QString &s) { return std::filesystem::path(s.toStdWString()); }
QString workspace() {
    const auto p = QStringLiteral(PROXY_OUTPUT_PATH) + '/' + QUuid::createUuid().toString(QUuid::WithoutBraces);
    return QDir().mkpath(p) ? p : QString();
}
QString copyFixture(const QString &dir, const QString &name) {
    const QString target = dir + '/' + name;
    return QFile::copy(QStringLiteral(FIXTURES_PATH) + '/' + name, target) ? target : QString();
}
std::optional<FrameIndexResult> await(FrameIndex &index, std::uint64_t id) {
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < 30000) {
        auto r = index.takeResult();
        if (r && r->requestId == id) return r;
        QTest::qWait(2);
    }
    return {};
}
int number(const AVFrame &f) {
    if (f.format != AV_PIX_FMT_YUV420P || f.width != 640 || f.height != 360 || !f.data[0]) return -1;
    int value = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = 316; y < 325; ++y)
            for (int x = 32 + 48 * bit; x < 41 + 48 * bit; ++x)
                sum += f.data[0][y * f.linesize[0] + x];
        const int mean = sum / 81;
        if (mean > 180) value |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return value;
}
}

class ProxyBuildTest : public QObject {
    Q_OBJECT
private slots:
    void vfrAndReopen();
    void cancellation();
    void sourceChange();
    void rotatedAndCodec();
    void geometry();
    void cacheSafety();
    void mapDuplicates();
    void cancellationAtPublication();
    void largeMovie();
};

void ProxyBuildTest::vfrAndReopen() {
    const auto dir = workspace(); QVERIFY(!dir.isEmpty());
    const auto src = copyFixture(dir, "t17-numbered-vfr.mp4"); QVERIFY(!src.isEmpty());
    const auto cacheDir = dir + "/cache"; QVERIFY(QDir().mkpath(cacheDir));
    auto cache = std::make_shared<CacheStore>(CacheStore::Options{cacheDir});
    std::atomic<int> progress{0};
    std::atomic<bool> worker{false};
    const auto caller = std::this_thread::get_id();
    auto future = ProxyJob::start(cache, native(src), {}, [&](qint64 done, qint64 total) {
        if (std::this_thread::get_id() != caller) worker = true;
        if (done > 0 && total > 0 && done <= total) ++progress;
    });
    QVERIFY(future.valid());
    ProxyResult result;
    try { result = future.get(); } catch (const std::exception &e) { QFAIL(e.what()); }
    QVERIFY(progress > 0); QVERIFY(worker);
    QVERIFY(QFileInfo::exists(QString::fromStdWString(result.path.wstring())));
    FrameIndex index(native(src));
    VideoReader decoded;
    const auto opened = decoded.open(result.path); QVERIFY2(bool(opened), opened.error.c_str());
    std::vector<int> numbers;
    for (;;) {
        const auto frame = decoded.next();
        if (frame.status == VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.status == VideoReadStatus::Frame && frame.frame && frame.frame->image, frame.error.c_str());
        numbers.push_back(number(*frame.frame->image));
    }
    QCOMPARE(numbers.size(), std::size_t(150));
    qInfo()<<"VFR decoded presentations"<<numbers.size()<<"evidence"<<dir;
    QCOMPARE(result.map.frames.size(), std::size_t(150));
    std::set<qint64> deltas;
    for (std::size_t i = 0; i < 150; ++i) {
        auto entry = await(index, index.at(i));
        QVERIFY(entry && entry->status == VideoReadStatus::Frame && entry->entry);
        QVERIFY(entry->entry->presentationUs && entry->entry->bestEffortTimestamp);
        const auto &m = result.map.frames[i];
        QCOMPARE(m.sourceIndex, qint64(i));
        QCOMPARE(m.sourcePts, entry->entry->pts.value_or(ProxyFrame::missing));
        QCOMPARE(m.presentationPts, *entry->entry->bestEffortTimestamp);
        QCOMPARE(result.map.sourceStreamIndex, entry->entry->streamIndex);
        QCOMPARE(m.sourceTimeUs, *entry->entry->presentationUs);
        QCOMPARE(result.map.sourceTimeBaseNum, entry->entry->timeBase.num);
        QCOMPARE(result.map.sourceTimeBaseDen, entry->entry->timeBase.den);
        QVERIFY(m.proxyIndex >= 0 && std::size_t(m.proxyIndex) < numbers.size());
        QCOMPARE(numbers[std::size_t(m.proxyIndex)], int(i + 1));
        const auto *at = result.map.atTime(m.sourceTimeUs); QVERIFY(at); QCOMPARE(at->sourceIndex, qint64(i));
        QVERIFY(result.map.proxyTimeUs(qint64(i)).has_value());
        if (i) {
            deltas.insert(m.sourceTimeUs - result.map.frames[i-1].sourceTimeUs);
            auto before = result.map.atTime(m.sourceTimeUs - 1); QVERIFY(before);
            QCOMPARE(before->sourceIndex, qint64(i - 1));
        }
    }
    QVERIFY(deltas.size() > 1);
    QProcess probe; probe.start(QStringLiteral(FFPROBE_PATH),{"-v","error","-select_streams","v:0","-show_entries","stream=codec_name,width,height:frame=key_frame","-show_frames","-of","json",QString::fromStdWString(result.path.wstring())}); QVERIFY(probe.waitForStarted(10000)); QVERIFY(probe.waitForFinished(60000)); QCOMPARE(probe.exitCode(),0);
    QJsonParseError err; const auto doc=QJsonDocument::fromJson(probe.readAllStandardOutput(),&err); QVERIFY2(err.error==QJsonParseError::NoError,qPrintable(err.errorString())); const auto streams=doc.object().value("streams").toArray(); QCOMPARE(streams.size(),1); QCOMPARE(streams[0].toObject().value("codec_name").toString(),QStringLiteral("h264")); QCOMPARE(streams[0].toObject().value("width").toInt(),640); QCOMPARE(streams[0].toObject().value("height").toInt(),360);
    const auto frames=doc.object().value("frames").toArray(); QCOMPARE(frames.size(),150); int last=-1; for(int i=0;i<frames.size();++i) if(frames[i].toObject().value("key_frame").toInt()==1){if(last<0) QCOMPARE(i,0);else QVERIFY(i-last<=12);last=i;} QVERIFY(last>=0); QVERIFY(frames.size()-last<=12); qInfo()<<"ffprobe VFR H264 frames/GOP"<<frames.size()<<"last key"<<last;
    result.lease.reset();
    cache.reset();
    CacheStore reopened(CacheStore::Options{cacheDir});
    auto again = ProxyJob::find(reopened, native(src)); QVERIFY(again);
    QCOMPARE(again->map.frames.size(), std::size_t(150));
    for (std::size_t i = 0; i < 150; ++i) {
        QCOMPARE(again->map.frames[i].sourcePts, result.map.frames[i].sourcePts);
        QCOMPARE(again->map.frames[i].presentationPts, result.map.frames[i].presentationPts);
        QCOMPARE(again->map.frames[i].sourceTimeUs, result.map.frames[i].sourceTimeUs);
        QCOMPARE(again->map.frames[i].sourceIndex, result.map.frames[i].sourceIndex);
        QCOMPARE(again->map.frames[i].proxyIndex, result.map.frames[i].proxyIndex);
    }
}

void ProxyBuildTest::cancellation() {
    const auto dir = workspace(); QVERIFY(!dir.isEmpty());
    const auto src = copyFixture(dir, "t17-numbered-vfr.mp4"); QVERIFY(!src.isEmpty());
    const auto cacheDir = dir + "/cache"; QVERIFY(QDir().mkpath(cacheDir));
    CacheStore cache(CacheStore::Options{cacheDir});
    std::stop_source stop;
    bool requested = false;
    try {
        auto ignored = ProxyJob::run(cache, native(src), stop.get_token(), [&](qint64 done, qint64) {
            if (done > 0) { requested = true; stop.request_stop(); }
        });
        Q_UNUSED(ignored);
    } catch (const std::exception &) {}
    QVERIFY2(requested, "Nie odnotowano postępu przed anulowaniem");
    QVERIFY(!ProxyJob::find(cache, native(src)));
    QDirIterator files(cacheDir, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    QVERIFY2(!files.hasNext(), "Po anulowaniu pozostały dane w prywatnym katalogu cache");
}

void ProxyBuildTest::sourceChange() {
    const auto dir = workspace(); QVERIFY(!dir.isEmpty());
    const auto src = copyFixture(dir, "t17-numbered-vfr.mp4"); QVERIFY(!src.isEmpty());
    const auto cacheDir = dir + "/cache"; QVERIFY(QDir().mkpath(cacheDir));
    CacheStore cache(CacheStore::Options{cacheDir});
    try {
        auto first = ProxyJob::run(cache, native(src));
        QVERIFY(ProxyJob::find(cache, native(src)));
        QFile source(src); QVERIFY(source.open(QIODevice::ReadWrite));
        QVERIFY(source.setFileTime(QFileInfo(src).lastModified().addSecs(20), QFileDevice::FileModificationTime));
        source.close();
        QVERIFY(!ProxyJob::find(cache, native(src)));
        auto second = ProxyJob::run(cache, native(src));
        QVERIFY(ProxyJob::find(cache, native(src)));
        QVERIFY(first.path != second.path);
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void ProxyBuildTest::rotatedAndCodec() {
    const auto dir = workspace(); QVERIFY(!dir.isEmpty());
    const auto src = copyFixture(dir, "t52-rotated-hevc.mov"); QVERIFY(!src.isEmpty());
    const auto cacheDir = dir + "/cache"; QVERIFY(QDir().mkpath(cacheDir));
    CacheStore cache(CacheStore::Options{cacheDir});
    ProxyResult result;
    try { result = ProxyJob::run(cache, native(src)); }
    catch (const std::exception &e) { QFAIL(e.what()); }
    VideoReader reader; QVERIFY(bool(reader.open(result.path))); const auto decoded=reader.seekByIndex(15); QVERIFY(decoded.frame);
    const auto pixels=montaz::render::renderCpuFrame(*decoded.frame,480,640);
    QImage image(pixels.pixels.data(),480,640,pixels.stride,QImage::Format_ARGB32);
    int x0=480,x1=-1,y0=640,y1=-1,rx=0,ry=0,red=0;
    for(int y=0;y<640;++y) for(int x=0;x<480;++x) {const auto c=image.pixelColor(x,y); if(c.red()>170 && c.green()>170 && c.blue()>170){x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);} if(c.red()>140 && c.red()>c.green()+60 && c.red()>c.blue()+60){rx+=x;ry+=y;++red;}}
    QVERIFY(x1>x0 && y1>y0); QVERIFY(std::abs((x1-x0)-(y1-y0))<=8); QVERIFY(red>20); QVERIFY(rx/red<240); QVERIFY(ry/red>320);
    QVERIFY(image.save(dir+"/rotated-decoded.png")); qInfo()<<"Rotated decoded circle"<<x0<<x1<<y0<<y1<<"marker"<<red<<rx/red<<ry/red<<"evidence"<<dir;
    QProcess probe;
    probe.start(QStringLiteral(FFPROBE_PATH), {"-v", "error", "-select_streams", "v:0",
        "-show_streams", "-show_frames", "-show_entries",
        "stream=codec_name,width,height,sample_aspect_ratio:frame=key_frame", "-of", "json",
        QString::fromStdWString(result.path.wstring())});
    QVERIFY2(probe.waitForStarted(10000), qPrintable(probe.errorString()));
    QVERIFY2(probe.waitForFinished(60000), qPrintable(probe.errorString()));
    QCOMPARE(probe.exitStatus(), QProcess::NormalExit); QCOMPARE(probe.exitCode(), 0);
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(probe.readAllStandardOutput(), &error);
    QVERIFY2(error.error == QJsonParseError::NoError, qPrintable(error.errorString()));
    const auto streams = doc.object().value("streams").toArray(); QCOMPARE(streams.size(), 1);
    const auto video = streams[0].toObject();
    QCOMPARE(video.value("codec_name").toString(), QStringLiteral("h264"));
    QCOMPARE(video.value("width").toInt(), 480);
    QCOMPARE(video.value("height").toInt(), 640);
    QCOMPARE(video.value("sample_aspect_ratio").toString(), QStringLiteral("1:1"));
    const auto frames = doc.object().value("frames").toArray(); QVERIFY(!frames.isEmpty());
    int lastKey = -1;
    for (int i = 0; i < frames.size(); ++i) {
        if (frames[i].toObject().value("key_frame").toInt() == 1) {
            if (lastKey >= 0) QVERIFY(i - lastKey <= 12);
            else QCOMPARE(i, 0);
            lastKey = i;
        }
    }
    QVERIFY(lastKey >= 0); QVERIFY(frames.size() - lastKey <= 12);
}

void ProxyBuildTest::geometry() {
    const auto dir=workspace(); QVERIFY(!dir.isEmpty());
    struct Case { const char *name; const char *size; const char *sar; int width; int height; };
    for(const Case c : {Case{"landscape","3840x2160","1/1",1280,720},Case{"portrait","2160x3840","1/1",720,1280},Case{"small","640x360","1/1",640,360},Case{"sar","720x480","2/1",0,0}}) {
        const QString source=dir+"/"+c.name+".mp4"; QProcess ff;
        ff.start(QStringLiteral(FFMPEG_PATH),{"-v","error","-nostdin","-n","-f","lavfi","-i",QString("testsrc2=size=%1:rate=5:duration=1").arg(c.size),"-vf",QString("setsar=%1").arg(c.sar),"-c:v","libx264","-preset","ultrafast","-threads","2","-pix_fmt","yuv420p",source});
        QVERIFY(ff.waitForStarted(10000)); QVERIFY(ff.waitForFinished(120000)); QVERIFY2(ff.exitCode()==0,ff.readAllStandardError().constData());
        const auto cacheDir=dir+"/cache-"+c.name; QVERIFY(QDir().mkpath(cacheDir)); CacheStore cache(CacheStore::Options{cacheDir}); ProxyResult result;
        try {result=ProxyJob::run(cache,native(source));}catch(const std::exception& e){QFAIL(e.what());}
        VideoReader reader; QVERIFY(bool(reader.open(result.path))); const auto frame=reader.seekByIndex(2); QVERIFY(frame.frame && frame.frame->image); const int w=frame.frame->image->width,h=frame.frame->image->height;
        QVERIFY(w<=1280 && h<=1280); if(c.width){QCOMPARE(w,c.width); QCOMPARE(h,c.height);} else {QVERIFY(w<=1280 && h<=720); QVERIFY2(std::abs(double(w)/h-3.0)<0.02,"SAR display aspect not preserved");}
        const auto pixels=montaz::render::renderCpuFrame(*frame.frame,w,h); QImage image(pixels.pixels.data(),w,h,pixels.stride,QImage::Format_ARGB32); QVERIFY(image.save(dir+"/"+c.name+"-decoded.png"));
        qInfo()<<"Geometry decoded"<<c.name<<w<<h<<"evidence"<<dir;
    }
}

void ProxyBuildTest::cacheSafety() {
    const auto dir=workspace(); QVERIFY(!dir.isEmpty()); const auto source=copyFixture(dir,"t17-numbered-vfr.mp4"); QVERIFY(!source.isEmpty());
    const auto cacheDir=dir+"/cache"; QVERIFY(QDir().mkpath(cacheDir)); const QString foreign=cacheDir+"/foreign.txt"; QFile f(foreign); QVERIFY(f.open(QIODevice::WriteOnly)); QCOMPARE(f.write("foreign"),qint64(7)); f.close();
    CacheStore cache(CacheStore::Options{cacheDir}); ProxyResult active; try{active=ProxyJob::run(cache,native(source));}catch(const std::exception& e){QFAIL(e.what());}
    const QString proxy=QString::fromStdWString(active.path.wstring()); QVERIFY(QFileInfo::exists(proxy)); cache.setLimitBytes(1); QVERIFY(QFileInfo::exists(proxy)); QVERIFY(QFileInfo::exists(foreign));
    cache.setLimitBytes(CacheStore::defaultLimitBytes); active.lease.reset(); QFile damaged(proxy); QVERIFY(damaged.open(QIODevice::ReadWrite)); QVERIFY(damaged.resize(128)); damaged.close(); QVERIFY(!ProxyJob::find(cache,native(source)));
    QFile original(source); QVERIFY(original.open(QIODevice::ReadOnly)); QVERIFY(original.size()>128); QVERIFY(f.open(QIODevice::ReadOnly)); QCOMPARE(f.readAll(),QByteArray("foreign"));
    const auto fullDir=dir+"/disk-full"; QVERIFY(QDir().mkpath(fullDir)); CacheStore full(CacheStore::Options{fullDir,CacheStore::defaultLimitBytes,[]{return true;}}); bool failed=false; try{auto r=ProxyJob::run(full,native(source)); Q_UNUSED(r);}catch(const std::exception&){failed=true;} QVERIFY(failed); QVERIFY(!ProxyJob::find(full,native(source))); QDirIterator remaining(fullDir,QDir::Files|QDir::Hidden|QDir::System,QDirIterator::Subdirectories); QVERIFY(!remaining.hasNext()); qInfo()<<"Cache protection and disk-full evidence"<<dir;
}

void ProxyBuildTest::mapDuplicates() {
    ProxyMap map; map.frames={{0,0,0,0,0},{1,1,1000,1,1},{1,1,1000,2,2},{2,2,2000,3,3}};
    QVERIFY(!map.atTime(-1)); QVERIFY(map.atTime(999)); QCOMPARE(map.atTime(999)->sourceIndex,qint64(0)); QCOMPARE(map.atTime(1000)->sourceIndex,qint64(2)); QCOMPARE(map.atTime(1999)->sourceIndex,qint64(2)); QCOMPARE(map.atTime(2000)->sourceIndex,qint64(3));
    map.orderedTimes=false; std::swap(map.frames[0],map.frames[3]); QCOMPARE(map.atTime(1000)->sourceIndex,qint64(2)); qInfo()<<"Duplicate PTS selects last presentation for ordered and unordered map";
}
void ProxyBuildTest::cancellationAtPublication() {
    const auto dir=workspace(); QVERIFY(!dir.isEmpty()); const auto src=copyFixture(dir,"t17-numbered-vfr.mp4"); QVERIFY(!src.isEmpty()); const auto path=dir+"/cache"; QVERIFY(QDir().mkpath(path)); CacheStore cache(CacheStore::Options{path}); std::stop_source stop; bool final=false;
    try{auto result=ProxyJob::run(cache,native(src),stop.get_token(),[&](qint64 done,qint64 total){if(total>0 && done==total){final=true;stop.request_stop();}}); Q_UNUSED(result);}catch(const std::exception&){}
    QVERIFY(final); QVERIFY(!ProxyJob::find(cache,native(src))); QDirIterator files(path,QDir::Files|QDir::Hidden|QDir::System,QDirIterator::Subdirectories); QVERIFY2(!files.hasNext(),"Cancellation at final callback left a file"); qInfo()<<"Cancellation at final progress before publish"<<dir;
}

void ProxyBuildTest::largeMovie() {
    if(!qEnvironmentVariableIsSet("MONTAZ_TEST_LARGE_PROXY")) QSKIP("Optional large proxy stress run");
    const auto dir=workspace(); QVERIFY(!dir.isEmpty()); const auto source=dir+"/noise.mp4"; QProcess ff;
    ff.start(QStringLiteral(FFMPEG_PATH),{"-v","error","-nostdin","-n","-f","lavfi","-i","nullsrc=size=1280x720:rate=30:duration=5","-vf","noise=alls=70:allf=t+u","-c:v","libx264","-preset","ultrafast","-threads","2","-crf","18","-pix_fmt","yuv420p",source}); QVERIFY(ff.waitForStarted(10000)); QVERIFY(ff.waitForFinished(180000)); QVERIFY2(ff.exitCode()==0,ff.readAllStandardError().constData());
    const auto cacheDir=dir+"/cache"; QVERIFY(QDir().mkpath(cacheDir)); CacheStore cache(CacheStore::Options{cacheDir}); ProxyResult result; try{result=ProxyJob::run(cache,native(source));}catch(const std::exception& e){QFAIL(e.what());} const auto size=QFileInfo(QString::fromStdWString(result.path.wstring())).size(); qInfo()<<"Large proxy bytes"<<size<<"evidence"<<dir; QVERIFY(size>CacheStore::maxEntryBytes); QVERIFY(ProxyJob::find(cache,native(source))); VideoReader reader; QVERIFY(bool(reader.open(result.path))); const auto decoded=reader.seekByIndex(149); QVERIFY(decoded.frame && decoded.frame->image); QCOMPARE(result.map.frames.size(),std::size_t(150));
}

QTEST_GUILESS_MAIN(ProxyBuildTest)
#include "tst_proxy_build.moc"
