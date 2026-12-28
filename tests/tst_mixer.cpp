#include "audio/AudioMixer.h"
#include "core/Append.h"
#include "core/Split.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"

#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <stop_token>
#include <vector>

using namespace montaz;
namespace {
constexpr int rate = 48000;
std::filesystem::path path(const QString &s) { return std::filesystem::path(s.toStdWString()); }
QString fixture(const char *s) { return QStringLiteral(FIXTURES_PATH) + QLatin1Char('/') + QString::fromLatin1(s); }

bool run(const QStringList &args)
{
    QProcess p;
    p.start(QStringLiteral(FFMPEG_PATH), args);
    if (!p.waitForStarted(10000) || !p.waitForFinished(60000)) {
        p.kill(); p.waitForFinished(5000);
        QTest::qFail("ffmpeg start/timeout", __FILE__, __LINE__); return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        QTest::qFail(qPrintable(QString::fromUtf8(p.readAllStandardError())), __FILE__, __LINE__); return false;
    }
    return true;
}

core::Source source(const QString &file)
{
    auto result = media::probe(path(file));
    if (!result) QTest::qFail(result.error.c_str(), __FILE__, __LINE__);
    return result.source;
}

std::vector<float> decode(const QString &file, const QString &dest)
{
    if (!run({"-v", "error", "-nostdin", "-n", "-i", file, "-map", "0:a:0", "-ac", "2", "-ar", "48000", "-c:a", "pcm_f32le", "-f", "f32le", dest})) return {};
    QFile f(dest);
    if (!f.open(QIODevice::ReadOnly)) { QTest::qFail("reference open", __FILE__, __LINE__); return {}; }
    const QByteArray bytes = f.readAll();
    if (bytes.isEmpty() || bytes.size() % 8) { QTest::qFail("reference size", __FILE__, __LINE__); return {}; }
    std::vector<float> v(static_cast<std::size_t>(bytes.size()) / sizeof(float));
    std::memcpy(v.data(), bytes.constData(), static_cast<std::size_t>(bytes.size()));
    return v;
}

double diff(const std::vector<float> &a, const std::vector<float> &b)
{
    if (a.size() != b.size()) return std::numeric_limits<double>::infinity();
    double d = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!std::isfinite(a[i]) || !std::isfinite(b[i])) return std::numeric_limits<double>::infinity();
        d = std::max(d, std::abs(double(a[i]) - double(b[i])));
    }
    return d;
}

std::array<double, 2> channelDiff(const std::vector<float> &a, const std::vector<float> &b)
{
    std::array<double, 2> result{0,0};
    if (a.size()!=b.size()) return {1e9,1e9};
    for (std::size_t i=0;i<a.size();++i) {
        if (!std::isfinite(a[i]) || !std::isfinite(b[i])) return {1e9,1e9};
        result[i%2]=std::max(result[i%2],std::abs(double(a[i])-double(b[i])));
    }
    return result;
}

std::optional<media::FrameIndexResult> awaitIndex(media::FrameIndex &index, std::uint64_t id)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed()<30000) {
        const auto result=index.takeResult();
        if (result && result->requestId==id) return result;
        QTest::qWait(5);
    }
    return {};
}

std::optional<core::FrameRange> indexedRange(media::FrameIndex &index, int first, int last)
{
    const auto a=awaitIndex(index,index.at(std::uint64_t(first)));
    const auto b=awaitIndex(index,index.at(std::uint64_t(last)));
    const auto end=awaitIndex(index,index.boundaryAfter(std::uint64_t(last)));
    if (!a || !b || !end || a->status!=media::VideoReadStatus::Frame || b->status!=media::VideoReadStatus::Frame
        || end->status!=media::VideoReadStatus::Frame || !a->entry || !b->entry || !end->boundary
        || !a->entry->presentationUs || !b->entry->presentationUs) return {};
    const auto point=[](const media::FrameIndexEntry &e) { return core::SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs}; };
    return core::FrameRange{a->entry->streamIndex,a->entry->timeBase.num,a->entry->timeBase.den,
                            point(*a->entry),point(*b->entry),{end->boundary->pts,end->boundary->timeUs}};
}

double spectrum(const std::vector<float> &v, std::size_t first, std::size_t count, double hz, int channel)
{
    double re = 0, im = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const double phase = 2 * std::numbers::pi * hz * double(i) / rate;
        re += v[2 * (first + i) + channel] * std::cos(phase);
        im -= v[2 * (first + i) + channel] * std::sin(phase);
    }
    return 2 * std::hypot(re, im) / double(count);
}

core::Clip clip(const core::Source &s, core::TrackKind track, qint64 start, qint64 in, qint64 out)
{
    core::Clip c; c.sourceId = s.id; c.track = track;
    c.streamIndex = core::defaultStreamIndex(s, track).value_or(-1);
    c.startUs = start; c.inUs = in; c.outUs = out; return c;
}

std::vector<float> render(audio::AudioMixer &m, std::size_t count, std::size_t block)
{
    std::vector<float> result;
    for (std::size_t pos = 0; pos < count; pos += block) {
        auto b = m.read(static_cast<std::int64_t>(pos), std::min(block, count - pos));
        if (!b) { QTest::qFail(b.error.c_str(), __FILE__, __LINE__); return {}; }
        if (b.samples.size() != 2 * std::min(block, count - pos)) { QTest::qFail("stereo frame count", __FILE__, __LINE__); return {}; }
        result.insert(result.end(), b.samples.begin(), b.samples.end());
    }
    return result;
}
}

class MixerTest : public QObject {
    Q_OBJECT
    QString dir;
    QString loudDir;
private slots:
    void initTestCase()
    {
        QCOMPARE(audio::AudioMixer::sampleRate, rate);
        QCOMPARE(audio::AudioMixer::channelCount, 2);
        dir = QStringLiteral(MIXER_OUTPUT_PATH) + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        loudDir = QStringLiteral(MIXER_OUTPUT_PATH) + "-loud/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QDir().mkpath(dir));
        QVERIFY(QDir().mkpath(loudDir));
        qInfo("Materiały pomiarowe: %s", qPrintable(dir));
        QVERIFY(run({"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i",
                     "aevalsrc=0.6*sin(2*PI*(311*t+73*t*t))|0.55*cos(2*PI*(479*t+41*t*t)):s=48000:d=3",
                     "-c:a", "pcm_f32le", loudDir + "/signal.wav"}));
        QVERIFY(run({"-v","error","-nostdin","-n","-i",fixture("A.mp4"),"-itsoffset","1.25","-i",fixture("A.mp4"),
                     "-map","0:v:0","-map","1:a:0","-c","copy","-t","5",dir+"/late.mp4"}));
    }

    void aacBoundary()
    {
        const auto a = source(fixture("A.mp4")), b = source(fixture("B.mp4"));
        core::Project p; p.sources = {a, b};
        auto first = core::appendSource(p, a.id); QVERIFY2(first.ok(), first.error.c_str());
        auto second = core::appendSource(*first.project, b.id); QVERIFY2(second.ok(), second.error.c_str());
        audio::AudioMixer m(*second.project), n(*second.project);
        QCOMPARE(m.endSample(), std::int64_t(480000));
        const auto x = render(m, 480000, 1024), y = render(n, 480000, 4096);
        QCOMPARE(x.size(), std::size_t(960000)); QCOMPARE(y.size(), x.size());
        const auto blockDiff=channelDiff(x,y);
        qInfo("Bloki 1024/4096: %zu/%zu ramek stereo, max L %.9g R %.9g",x.size()/2,y.size()/2,blockDiff[0],blockDiff[1]);
        QVERIFY(blockDiff[0]<0.003 && blockDiff[1]<0.003);
        auto ar = decode(fixture("A.mp4"), dir + "/a.f32");
        auto br = decode(fixture("B.mp4"), dir + "/b.f32");
        QVERIFY(ar.size() >= 480000); QVERIFY(br.size() >= 480000);
        std::vector<float> ref(ar.begin(), ar.begin() + 480000); ref.insert(ref.end(), br.begin(), br.begin() + 480000);
        const auto cliDiff=channelDiff(x,ref);
        qInfo("AAC kontra ffmpeg: %zu ramek, max L %.9g R %.9g",x.size()/2,cliDiff[0],cliDiff[1]); QVERIFY(cliDiff[0]<0.003 && cliDiff[1]<0.003);
        for (int i = 239997; i <= 240002; ++i)
            qInfo("granica %d L %.8f/%.8f R %.8f/%.8f", i, x[2*i], ref[2*i], x[2*i+1], ref[2*i+1]);
        for (int channel = 0; channel < 2; ++channel) {
            double a440 = spectrum(x, 48000, 48000, 440, channel), a880 = spectrum(x, 48000, 48000, 880, channel);
            double b440 = spectrum(x, 288000, 48000, 440, channel), b880 = spectrum(x, 288000, 48000, 880, channel);
            qInfo("kanał %d A 440 %.8f 880 %.8f B 440 %.8f 880 %.8f", channel, a440, a880, b440, b880);
            QVERIFY(a440 > 0.02); QVERIFY(a440 > 20*a880); QVERIFY(b880 > 0.02); QVERIFY(b880 > 20*b440);
        }
    }

    void tracksGapsOffsetsAndLimit()
    {
        const auto s = source(loudDir + "/signal.wav");
        const auto ref = decode(loudDir + "/signal.wav", loudDir + "/signal.f32"); QVERIFY(ref.size() >= 288000);
        core::Project p; p.sources = {s};
        p.clips = {clip(s, core::TrackKind::Original, 0, 250000, 500000),
                   clip(s, core::TrackKind::Original, 300001, 500000, 550010),
                   clip(s, core::TrackKind::Original, 350011, 700000, 750021),
                   clip(s, core::TrackKind::Music, 0, 250000, 500000),
                   clip(s, core::TrackKind::Voice, 0, 250000, 500000)};
        audio::AudioMixer m(p); auto out = m.read(0, 20000); QVERIFY2(bool(out), out.error.c_str());
        QCOMPARE(out.samples.size(), std::size_t(40000));
        double peak = 0;
        for (int i = 0; i < 12000; ++i) for (int c = 0; c < 2; ++c) {
            const double sum = 3.0 * ref[2*(12000+i)+c]; peak = std::max(peak, std::abs(sum));
            QVERIFY(std::abs(out.samples[2*i+c] - std::clamp(sum, -1.0, 1.0)) < 0.0001);
        }
        qInfo("Suma przed ograniczeniem %.8f, zgłoszony szczyt %.8f", peak, out.peakBeforeLimit);
        QVERIFY(peak > 1); QVERIFY(std::abs(out.peakBeforeLimit - peak) < 0.0001);
        for (int i = 12000; i < 14401; ++i) { QCOMPARE(out.samples[2*i], 0.0f); QCOMPARE(out.samples[2*i+1], 0.0f); }
        for (auto &t : p.tracks) if (t.kind == core::TrackKind::Music || t.kind == core::TrackKind::Voice) t.muted = true;
        audio::AudioMixer muted(p); auto single = muted.read(0, 20000); QVERIFY2(bool(single), single.error.c_str());
        for (int i = 0; i < 12000; ++i) for (int c = 0; c < 2; ++c)
            QVERIFY(std::abs(single.samples[2*i+c] - ref[2*(12000+i)+c]) < 0.0001);
        for (int i = 14401; i < 16801; ++i) for (int c = 0; c < 2; ++c)
            QVERIFY(std::abs(single.samples[2*i+c] - ref[2*(24000+i-14401)+c]) < 0.0001);
        for (int i = 16801; i < 19202; ++i) for (int c = 0; c < 2; ++c)
            QVERIFY(std::abs(single.samples[2*i+c] - ref[2*(33600+i-16801)+c]) < 0.0001);
        for (int i = 19202; i < 20000; ++i) QCOMPARE(single.samples[2*i], 0.0f);
        auto seek = muted.read(14517, 1000); QVERIFY(bool(seek));
        for (int i=0; i<2000; ++i) QCOMPARE(seek.samples[i], single.samples[2*14517+i]);
    }

    void splitUnalignedPair()
    {
        auto a = source(fixture("A.mp4")), b = source(fixture("B.mp4"));
        // Pierwszy klip kończy się między próbkami; drugi jest zwykłą parą bez FrameRange.
        for (auto &s : a.streams) if (s.kind == core::StreamKind::Video) {
            s.durationUs = 1000010;
            // Sztuczny czas nie ma dokładnej reprezentacji w 1/15360;
            // stare durationTicks opisywały oryginalne pięć sekund.
            s.durationTicks.reset();
        }
        a.durationUs = 1000010;
        core::Project p; p.sources = {a,b};
        const auto one = core::appendSource(p,a.id); QVERIFY2(one.ok(),one.error.c_str());
        const auto two = core::appendSource(*one.project,b.id); QVERIFY2(two.ok(),two.error.c_str());
        bool found = false;
        for (const auto &c : two.project->clips) if (c.id == two.videoClipId) {
            QCOMPARE(c.startUs, core::TimeUs(1000010)); QVERIFY(!c.frameRange); found = true;
        }
        QVERIFY(found);
        const auto split = core::splitClip(*two.project,two.videoClipId,1100020);
        QVERIFY2(split.ok(),split.error.c_str()); QVERIFY(split.project);
        audio::AudioMixer before(*two.project), after(*split.project);
        const auto x = before.read(47000, 8000), y = after.read(47000, 8000);
        QVERIFY2(bool(x),x.error.c_str()); QVERIFY2(bool(y),y.error.c_str());
        QCOMPARE(x.samples.size(),std::size_t(16000));
        qInfo("split 1100020 µs: start=48001, cięcie=52801, różnica %.9g", diff(x.samples,y.samples));
        for (int k = 52800; k <= 52802; ++k)
            qInfo("split %d L %.8f/%.8f R %.8f/%.8f",k,x.samples[2*(k-47000)],y.samples[2*(k-47000)],x.samples[2*(k-47000)+1],y.samples[2*(k-47000)+1]);
        QVERIFY(diff(x.samples,y.samples) < 0.0001);
        const auto wholeBefore=before.read(48001,240000), wholeAfter=after.read(48001,240000);
        QVERIFY2(bool(wholeBefore),wholeBefore.error.c_str()); QVERIFY2(bool(wholeAfter),wholeAfter.error.c_str());
        QCOMPARE(wholeAfter.samples.size(),std::size_t(480000));
        const auto bReference=decode(fixture("B.mp4"),dir+"/split-B.f32"); QVERIFY(bReference.size()>=std::size_t(480000));
        const std::vector<float> expectedB(bReference.begin(),bReference.begin()+480000);
        const auto splitChannels=channelDiff(wholeBefore.samples,wholeAfter.samples);
        const auto cliChannels=channelDiff(wholeAfter.samples,expectedB);
        qInfo("Zwykła para po S, 240000 ramek: przed/po L %.9g R %.9g, CLI L %.9g R %.9g",
              splitChannels[0],splitChannels[1],cliChannels[0],cliChannels[1]);
        QVERIFY(splitChannels[0]<0.0001 && splitChannels[1]<0.0001);
        QVERIFY(cliChannels[0]<0.003 && cliChannels[1]<0.003);
        const auto tail=after.read(288000,3); QVERIFY(bool(tail));
        for (int channel=0;channel<2;++channel) {
            QVERIFY(std::abs(tail.samples[std::size_t(channel)]-expectedB[2*239999+channel])<0.003);
            QCOMPARE(tail.samples[2+channel],0.0f); QCOMPARE(tail.samples[4+channel],0.0f);
        }
    }

    void selectedRangeSplit()
    {
        const auto a = source(fixture("A.mp4"));
        const int video = core::defaultStreamIndex(a,core::TrackKind::Video).value_or(-1);
        QVERIFY(video >= 0);
        media::FrameIndex index(path(fixture("A.mp4")));
        const auto one=indexedRange(index,0,0), selected=indexedRange(index,30,89);
        QVERIFY2(one && selected,"Nie udalo sie odczytac rzeczywistych PTS i bazy czasu A");
        QVERIFY(selected->in.presentationPts && selected->out.presentationPts);
        QCOMPARE(one->streamIndex,video); QCOMPARE(selected->streamIndex,video);
        qInfo("A FrameIndex: time_base=%d/%d, I pts=%lld O pts=%lld koniec pts=%lld",selected->timeBaseNum,selected->timeBaseDen,
              static_cast<long long>(*selected->in.presentationPts),static_cast<long long>(*selected->out.presentationPts),static_cast<long long>(selected->end.pts));
        core::Project p; p.sources = {a};
        const auto first = core::appendFrameRange(p,a.id,*one); QVERIFY2(first.ok(),first.error.c_str());
        const auto second = core::appendFrameRange(*first.project,a.id,*selected); QVERIFY2(second.ok(),second.error.c_str());
        bool fractional = false;
        for (const auto &c : second.project->clips) if (c.id == second.videoClipId) {
            QCOMPARE(c.startUs,core::TimeUs(33333));
            fractional = c.startFraction.numerator() == 1 && c.startFraction.denominator() == 3;
            QVERIFY(c.frameRange); QCOMPARE(c.inUs,core::TimeUs(1000000));
        }
        QVERIFY(fractional);
        const auto cut = core::splitClip(*second.project,second.videoClipId,1133343);
        QVERIFY2(cut.ok(),cut.error.c_str()); QVERIFY(cut.project);
        bool anchor = false;
        for (const auto &c : cut.project->clips)
            if (c.track == core::TrackKind::Original && c.startUs == 1133343) anchor = c.sourceAnchor.has_value();
        QVERIFY(anchor);
        audio::AudioMixer before(*second.project), after(*cut.project);
        const auto x = before.read(1600, 96000), y = after.read(1600, 96000);
        QVERIFY2(bool(x),x.error.c_str()); QVERIFY2(bool(y),y.error.c_str());
        QCOMPARE(x.samples.size(),std::size_t(192000));
        qInfo("Zakres I/O, początek 33333+1/3 µs, podział 1133343 µs: różnica %.9g",diff(x.samples,y.samples));
        QVERIFY(diff(x.samples,y.samples) < 0.0001);
        const auto reference=decode(fixture("A.mp4"),dir+"/selected-A.f32");
        QVERIFY(reference.size()>=std::size_t(144000*2));
        const std::vector<float> selectedRef(reference.begin()+48000*2,reference.begin()+144000*2);
        const auto channel=channelDiff(y.samples,selectedRef);
        qInfo("Przycięty zakres: %zu ramek, FFmpeg max L %.9g R %.9g",y.samples.size()/2,channel[0],channel[1]);
        QVERIFY(channel[0]<0.003 && channel[1]<0.003);
        const auto boundary=after.read(97598,4); QVERIFY(bool(boundary));
        for (int c=0;c<2;++c) {
            QVERIFY(std::abs(boundary.samples[c]-reference[2*143998+c])<0.003);
            QVERIFY(std::abs(boundary.samples[2+c]-reference[2*143999+c])<0.003);
            QCOMPARE(boundary.samples[4+c],0.0f); QCOMPARE(boundary.samples[6+c],0.0f);
        }
    }

    void silenceErrorsAndBounds()
    {
        core::Project empty; audio::AudioMixer m(empty);
        QCOMPARE(m.endSample(),std::int64_t(0));
        auto silence = m.read(100,33); QVERIFY(bool(silence)); QCOMPARE(silence.samples.size(),std::size_t(66));
        for (float v : silence.samples) QCOMPARE(v,0.0f);
        auto bad = m.read(-1,1); QVERIFY(!bad); QVERIFY(!bad.error.empty()); QVERIFY(bad.samples.empty());
        std::vector<float> guard(11, 42.0f);
        auto odd = m.readInto(0, std::span<float>(guard.data()+1,9)); QVERIFY(!odd);
        QCOMPARE(guard.front(),42.0f); QCOMPARE(guard.back(),42.0f);
        auto ok = m.readInto(0,std::span<float>(guard.data()+1,8)); QVERIFY(bool(ok));
        QCOMPARE(guard.front(),42.0f); QCOMPARE(guard.back(),42.0f);
        std::stop_source stop; stop.request_stop();
        auto cancelled = m.read(0,10,stop.get_token()); QCOMPARE(cancelled.status,audio::AudioReadStatus::Cancelled);
        const auto silent = source(fixture("silent.mp4"));
        core::Project video; video.sources = {silent};
        const auto appended = core::appendSource(video,silent.id); QVERIFY2(appended.ok(),appended.error.c_str());
        audio::AudioMixer silentMixer(*appended.project);
        auto noAudio = silentMixer.read(0,1024); QVERIFY(bool(noAudio));
        for (float v : noAudio.samples) QCOMPARE(v,0.0f);
        auto missing = source(fixture("A.mp4")); missing.path = path(dir + "/missing.mp4");
        core::Project broken; broken.sources = {missing};
        broken.clips = {clip(missing,core::TrackKind::Original,0,0,100000)};
        audio::AudioMixer brokenMixer(broken);
        auto error = brokenMixer.read(0,128); QVERIFY(!error); QVERIFY(!error.error.empty()); QVERIFY(error.samples.empty());
        auto stale = source(fixture("A.mp4")); stale.path = path(fixture("silent.mp4"));
        core::Project staleProject; staleProject.sources = {stale};
        staleProject.clips = {clip(stale,core::TrackKind::Original,0,0,100000)};
        audio::AudioMixer staleMixer(staleProject);
        const auto absent = staleMixer.read(0,128);
        QVERIFY2(bool(absent),absent.error.c_str()); QCOMPARE(absent.samples.size(),std::size_t(256));
        for (float sample:absent.samples) QCOMPARE(sample,0.0f);
        qInfo("Brak pliku: %s; brak strumienia mimo metadanych: 128 ramek ciszy L/R",error.error.c_str());
    }

    void shortAudioAndLateStream()
    {
        const QString file=fixture("t17-numbered-vfr.mp4");
        const auto s=source(file);
        core::Project p; p.sources={s};
        const auto appended=core::appendSource(p,s.id); QVERIFY2(appended.ok(),appended.error.c_str());
        audio::AudioMixer mixer(*appended.project);
        QCOMPARE(mixer.endSample(),std::int64_t(299200));
        const auto reference=decode(file,dir+"/short-vfr.f32");
        QVERIFY(reference.size()>=std::size_t(299008*2));
        const auto crossing=mixer.read(299008-256,256+192);
        QVERIFY2(bool(crossing),crossing.error.c_str()); QCOMPARE(crossing.samples.size(),std::size_t(448*2));
        std::vector<float> expected(reference.begin()+2*(299008-256),reference.begin()+2*299008);
        expected.resize(448*2,0.0f);
        const auto error=channelDiff(crossing.samples,expected);
        qInfo("VFR: audio koniec 299008, wideo 299200, cisza 192 ramek, max L %.9g R %.9g",error[0],error[1]);
        QVERIFY(error[0]<0.003 && error[1]<0.003);
        for (int i=256*2;i<448*2;++i) QCOMPARE(crossing.samples[std::size_t(i)],0.0f);

        const QString late=dir+"/late.mp4";
        QProcess probe; probe.start(QStringLiteral(FFPROBE_PATH),{"-v","error","-show_streams","-show_format","-of","json",late});
        QVERIFY(probe.waitForStarted(10000)); QVERIFY(probe.waitForFinished(30000));
        QCOMPARE(probe.exitStatus(),QProcess::NormalExit); QCOMPARE(probe.exitCode(),0);
        const auto metadata=QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
        QCOMPARE(metadata.value("format").toObject().value("start_time").toString(),QStringLiteral("0.000000"));
        qint64 startPts=-1;
        for (const auto &item:metadata.value("streams").toArray()) {
            const auto stream=item.toObject();
            if (stream.value("codec_type").toString()==QStringLiteral("audio")) {
                QCOMPARE(stream.value("time_base").toString(),QStringLiteral("1/48000"));
                startPts=stream.value("start_pts").toVariant().toLongLong();
            }
        }
        QCOMPARE(startPts,qint64(58976));
        const auto lateSource=source(late);
        core::Project lateProject; lateProject.sources={lateSource};
        const auto lateAppend=core::appendSource(lateProject,lateSource.id); QVERIFY2(lateAppend.ok(),lateAppend.error.c_str());
        audio::AudioMixer lateMixer(*lateAppend.project);
        const auto lateRef=decode(late,dir+"/late.f32"); QVERIFY(lateRef.size()>=std::size_t(1000*2));
        const auto around=lateMixer.read(startPts-10,1010); QVERIFY2(bool(around),around.error.c_str());
        QCOMPARE(around.samples.size(),std::size_t(2020));
        for (int i=0;i<20;++i) QCOMPARE(around.samples[std::size_t(i)],0.0f);
        const std::vector<float> actual(around.samples.begin()+20,around.samples.end());
        const std::vector<float> expectedLate(lateRef.begin(),lateRef.begin()+2000);
        const auto lateError=channelDiff(actual,expectedLate);
        qInfo("Spoznione AAC start PTS %lld/48000, max L %.9g R %.9g",static_cast<long long>(startPts),lateError[0],lateError[1]);
        QVERIFY(lateError[0]<0.003 && lateError[1]<0.003);
    }

    void sameFileDifferentTrackPositions()
    {
        const auto s=source(loudDir+"/signal.wav");
        const auto reference=decode(loudDir+"/signal.wav",loudDir+"/positions.f32");
        QVERIFY(reference.size()>=std::size_t(2*rate*2));
        core::Project p; p.sources={s};
        p.clips={clip(s,core::TrackKind::Original,0,0,1000000),
                 clip(s,core::TrackKind::Music,0,250000,1250000),
                 clip(s,core::TrackKind::Voice,0,700000,1700000)};
        audio::AudioMixer mixer(p);
        for (const qint64 first : {qint64(0),qint64(123),qint64(34000),qint64(1000),qint64(0)}) {
            const auto actual=mixer.read(first,1024); QVERIFY2(bool(actual),actual.error.c_str());
            std::vector<float> expected(2048);
            for (int i=0;i<1024;++i) for (int channel=0;channel<2;++channel) {
                const auto k=first+i;
                const double sum=double(reference[2*k+channel])+double(reference[2*(k+12000)+channel])+double(reference[2*(k+33600)+channel]);
                expected[2*i+channel]=float(std::clamp(sum,-1.0,1.0));
            }
            const auto error=channelDiff(actual.samples,expected);
            qInfo("Jeden plik na trzech torach, first=%lld: max L %.9g R %.9g",static_cast<long long>(first),error[0],error[1]);
            QVERIFY(error[0]<0.0001 && error[1]<0.0001);
        }
    }
};
QTEST_GUILESS_MAIN(MixerTest)
#include "tst_mixer.moc"
