#include "audio/AudioMixer.h"
#include "core/Append.h"
#include "core/AudioEdits.h"
#include "core/ChangeRate.h"
#include "core/Split.h"
#include "core/History.h"
#include "storage/ProjectJson.h"
#include "audio/AudioReader.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "app/EditorController.h"
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QElapsedTimer>
#include <QUuid>
#include <functional>
#include "media/Probe.h"
#include <QDir>
#include <QDataStream>
#include <QFile>
#include <QTest>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <utility>
#include <vector>

using namespace montaz;
namespace {
double amplitude(const std::vector<float>& v, int channel, double hz) {
    double re=0, im=0; const auto n=v.size()/2;
    for (std::size_t i=0;i<n;++i) {
        const double phase=2*std::numbers::pi*hz*double(i)/48000.0;
        re+=v[2*i+channel]*std::cos(phase); im+=v[2*i+channel]*std::sin(phase);
    }
    return n ? 2*std::hypot(re,im)/double(n) : 0;
}
double dominant(const std::vector<float>& data,int channel) {
    double peak=0; int freq=0; for(int hz=430;hz<=450;++hz) {const double a=amplitude(data,channel,hz);if(a>peak){peak=a;freq=hz;}} return freq;
}
}
class TempoTest : public QObject {
    Q_OBJECT
private slots:
    void tones_data() {
        QTest::addColumn<int>("num"); QTest::addColumn<int>("den"); QTest::addColumn<bool>("pair");
        for (bool pair : {false,true}) for (auto r : {std::pair{1,4}, {1,2}, {1,1}, {5,4}, {4,1}}) {
            const QByteArray name=QByteArray(pair ? "pair-" : "audio-")+QByteArray::number(r.first)+"-"+QByteArray::number(r.second);
            QTest::newRow(name.constData()) << r.first << r.second << pair;
        }
    }
    void tones() {
        QFETCH(int,num); QFETCH(int,den); QFETCH(bool,pair);
        const QString file=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4");
        auto source=media::probe(std::filesystem::path(file.toStdWString())); QVERIFY2(bool(source),source.error.c_str());
        core::Project p; p.sources={source.source}; core::Id id;
        if (pair) {
            auto a=core::appendSource(p,source.source.id); QVERIFY2(a.ok(),a.error.c_str()); p=*a.project; id=a.videoClipId;
        } else {
            auto a=core::addAudioClip(p,source.source.id,core::TrackKind::Music,0); QVERIFY2(a.project.has_value(),a.error.c_str()); p=*a.project; id=a.clipId;
        }
        auto changed=core::changeRate(p,id,num,den); QVERIFY2(changed.ok(),changed.error.c_str());
        const std::int64_t frames=240000LL*den/num;
        audio::AudioMixer mixer(*changed.project); QCOMPARE(mixer.endSample(),frames);
        QCOMPARE(core::projectEndUs(*changed.project),core::TimeUs(5000000LL*den/num));
        if (pair) {for(const auto& clip:changed.project->clips) {QCOMPARE(clip.rateNum,std::int64_t(num)); QCOMPARE(clip.rateDen,std::int64_t(den)); QCOMPARE(core::clipEndUs(clip),core::TimeUs(5000000LL*den/num));}}
        if (num==1 && den==2) QCOMPARE(frames,std::int64_t(480000));
        for (int block : {257,4096}) {
            audio::AudioMixer sequential(*changed.project);
            std::int64_t pos=0; std::vector<float> middle, tail;
            while (pos<frames) {
                auto count=std::size_t(std::min<std::int64_t>(block,frames-pos));
                auto data=sequential.read(pos,count); QVERIFY2(bool(data),data.error.c_str()); QCOMPARE(data.samples.size(),count*2);
                for (std::size_t i=0;i<count;++i) {
                    const auto frame=pos+std::int64_t(i);
                    if (frame>=frames/2 && frame<frames/2+12000) { middle.push_back(data.samples[2*i]); middle.push_back(data.samples[2*i+1]); }
                    if (frame>=frames-12000) { tail.push_back(data.samples[2*i]); tail.push_back(data.samples[2*i+1]); }
                }
                pos+=std::int64_t(count);
            }
            if(block==4096) {double max=0; int best=0; for(int hz=80;hz<=1900;hz+=10) {const auto a=amplitude(middle,0,hz);if(a>max){max=a;best=hz;}} qInfo()<<"Wide-band dominant Hz"<<best<<"amplitude"<<max; QVERIFY(std::abs(best-440)<=5);}
            for (const auto* window : {&middle,&tail}) for (int ch=0;ch<2;++ch) {
                const double a=amplitude(*window,ch,440), low=amplitude(*window,ch,420), high=amplitude(*window,ch,460);
                qInfo()<<"tempo"<<num<<den<<"pair"<<pair<<"block"<<block<<"channel"<<ch<<"440/420/460"<<a<<low<<high;
                const double hz=dominant(*window,ch); qInfo()<<"Dominant Hz"<<hz; QVERIFY(std::abs(hz-440)<=5);
                QVERIFY(a>0.015); QVERIFY(a>2*low); QVERIFY(a>2*high);
            }
        }
        auto last=mixer.read(frames-960,960); QVERIFY2(bool(last),last.error.c_str());
        for(int ch=0;ch<2;++ch) {double energy=0;for(int i=0;i<960;++i)energy+=last.samples[2*i+ch]*last.samples[2*i+ch]; qInfo()<<"last 20 ms RMS channel"<<ch<<std::sqrt(energy/960); QVERIFY(std::sqrt(energy/960)>0.003);}
        for (auto pos : {frames/4,frames/2,frames-16000}) {
            auto data=mixer.read(pos,12000); QVERIFY2(bool(data),data.error.c_str()); QCOMPARE(data.samples.size(),std::size_t(24000));
            for(int ch=0;ch<2;++ch) { const double a=amplitude(data.samples,ch,440); qInfo()<<"seek"<<pos<<"channel"<<ch<<"440"<<a<<"dominant"<<dominant(data.samples,ch); QVERIFY(std::abs(dominant(data.samples,ch)-440)<=5); QVERIFY(a>0.015); QVERIFY(a>2*amplitude(data.samples,ch,420)); QVERIFY(a>2*amplitude(data.samples,ch,460)); }
        }
    }
    void transientTiming_data();
    void transientTiming();
    void exportAndHistory();
    void windowWorkflow();
};
void TempoTest::transientTiming_data() {
    QTest::addColumn<int>("num"); QTest::addColumn<int>("den");
    QTest::newRow("half") << 1 << 2;
    QTest::newRow("double") << 2 << 1;
}
void TempoTest::transientTiming() {
    QFETCH(int,num); QFETCH(int,den);
    const QString dir=QDir(QString::fromUtf8(TEMPO_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString file=QDir(dir).filePath("transients.wav");
    QFile wav(file); QVERIFY(wav.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QDataStream stream(&wav); stream.setByteOrder(QDataStream::LittleEndian);
    constexpr int sampleRate=48000, total=4*sampleRate;
    const std::array<int,3> starts{19200,81600,168000};
    stream.writeRawData("RIFF",4); stream << quint32(36+total*4); stream.writeRawData("WAVEfmt ",8);
    stream << quint32(16) << quint16(1) << quint16(2) << quint32(sampleRate) << quint32(sampleRate*4) << quint16(4) << quint16(16);
    stream.writeRawData("data",4); stream << quint32(total*4);
    quint32 noise=0x9e3779b9u;
    for(int i=0;i<total;++i) {
        double value=0;
        for(std::size_t k=0;k<starts.size();++k) {
            const int n=i-starts[k]; if(n<0 || n>=4800) continue;
            noise=noise*1664525u+1013904223u;
            const double random=double((noise>>16)&65535)/32767.5-1.0;
            const double t=double(n)/sampleRate;
            value=.45*std::sin(2*std::numbers::pi*((700.0+370*k)*t+900.0*t*t))+.15*random;
        }
        const auto v=qint16(std::clamp(value,-1.0,1.0)*30000); stream << v << v;
    }
    QCOMPARE(stream.status(),QDataStream::Ok); wav.close();
    auto src=media::probe(std::filesystem::path(file.toStdWString())); QVERIFY2(bool(src),src.error.c_str());
    core::Project p; p.sources={src.source};
    auto added=core::addAudioClip(p,src.source.id,core::TrackKind::Music,0); QVERIFY2(added.project,added.error.c_str());
    auto changed=core::changeRate(*added.project,added.clipId,num,den); QVERIFY2(changed.ok(),changed.error.c_str());
    audio::AudioMixer sequential(*changed.project); const auto count=std::size_t(total*den/num);
    auto whole=sequential.read(0,count); QVERIFY2(bool(whole),whole.error.c_str()); QCOMPARE(whole.samples.size(),count*2);
    for(int sourceStart:starts) {
        const qint64 expected=qint64(sourceStart)*den/num;
        const qint64 left=std::max<qint64>(0,expected-7200), right=std::min<qint64>(qint64(count)-48,expected+7200);
        qint64 detected=-1;
        for(qint64 i=left;i<=right;++i) {
            double sum=0; for(int j=0;j<48;++j) {double v=whole.samples[std::size_t(2*(i+j))]; sum+=v*v;}
            if(sum/48>.0025) {detected=i;break;}
        }
        QVERIFY2(detected>=0,"Brak impulsu PCM");
        qInfo()<<"transient rate"<<num<<den<<"expected"<<expected<<"detected"<<detected<<"delta samples"<<detected-expected;
        // 30000/1001 fps: 1601,6 próbek. Bez zaokrąglania tolerancji do góry.
        QVERIFY2(std::abs(detected-expected)*30000LL<=48000LL*1001,"Początek impulsu poza jedną klatkę");
        audio::AudioMixer seek(*changed.project);
        auto excerpt=seek.read(left,std::size_t(right-left)); QVERIFY2(bool(excerpt),excerpt.error.c_str());
        QCOMPARE(excerpt.samples.size(),std::size_t(right-left)*2);
        double maxError=0; for(std::size_t i=0;i<excerpt.samples.size();++i)
            maxError=std::max(maxError,std::abs(double(excerpt.samples[i])-double(whole.samples[std::size_t(left)*2+i])));
        qInfo()<<"seek max PCM difference"<<maxError;
        QVERIFY2(maxError<0.00001,"PCM po seek różni się od odczytu sekwencyjnego");
    }
}

void TempoTest::exportAndHistory() {
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    const auto a=media::probe(std::filesystem::path(fixtures.filePath("A.mp4").toStdWString()));
    const auto m=media::probe(std::filesystem::path(fixtures.filePath("music.wav").toStdWString())); QVERIFY2(bool(a),a.error.c_str()); QVERIFY2(bool(m),m.error.c_str());
    core::Project p; p.sources={a.source,m.source}; const auto appended=core::appendSource(p,a.source.id); QVERIFY2(appended.ok(),appended.error.c_str());
    auto music=core::addAudioClip(*appended.project,m.source.id,core::TrackKind::Music,1000000); QVERIFY2(music.project,music.error.c_str());
    auto trim=core::trimAudioClip(*music.project,music.clipId,core::TrimEdge::End,10000000); QVERIFY2(trim.project,trim.error.c_str());
    const auto beforeMusic=std::find_if(trim.project->clips.begin(),trim.project->clips.end(),[&](const auto& c){return c.id==music.clipId;}); QVERIFY(beforeMusic!=trim.project->clips.end());
    const auto changed=core::changeRate(*trim.project,appended.videoClipId,1,2); QVERIFY2(changed.ok(),changed.error.c_str());
    QCOMPARE(core::projectEndUs(*changed.project),core::TimeUs(10000000));
    const auto afterRateMusic=std::find_if(changed.project->clips.begin(),changed.project->clips.end(),[&](const auto& c){return c.id==music.clipId;}); QVERIFY(afterRateMusic!=changed.project->clips.end()); QVERIFY(*afterRateMusic==*beforeMusic);
    const auto original=*changed.project; const auto split=core::splitClip(original,appended.videoClipId,5000000); QVERIFY2(split.project,split.error.c_str());
    const auto oldMusic=std::find_if(original.clips.begin(),original.clips.end(),[&](const auto& c){return c.id==music.clipId;}); QVERIFY(oldMusic!=original.clips.end());
    auto afterMusic=std::find_if(split.project->clips.begin(),split.project->clips.end(),[&](const auto& c){return c.id==music.clipId;}); QVERIFY(afterMusic!=split.project->clips.end()); QVERIFY(*afterMusic==*oldMusic);
    core::History history(original); QVERIFY(history.apply(*split.project).changed); auto undo=history.undo(); QVERIFY(undo && *undo==original); auto redo=history.redo(); QVERIFY(redo && *redo==*split.project);
    const QString dir=QDir(QString::fromUtf8(TEMPO_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const QString file=QDir(dir).filePath("tempo.montaz"), target=QDir(dir).filePath("tempo.mp4");
    auto saved=storage::ProjectJson::save(*redo,file); QVERIFY2(saved,qPrintable(saved.error)); auto loaded=storage::ProjectJson::load(file); QVERIFY2(loaded && loaded.project,qPrintable(loaded.error)); QVERIFY(*loaded.project==*redo);
    audio::AudioMixer mixer(*loaded.project); QCOMPARE(mixer.endSample(),std::int64_t(480000));
    try {exporting::RenderJob job(*loaded.project); const auto result=job.run(std::filesystem::path(target.toStdWString()),[&](const auto& file,const auto& r){return exporting::verifyOutput(file,loaded.project->profile,r);}); QCOMPARE(result.videoFrames,std::int64_t(300)); QCOMPARE(result.audioSamples,std::int64_t(480000));}
    catch(const std::exception& e){QFAIL(e.what());}
    audio::AudioReader reader; auto opened=reader.open(std::filesystem::path(target.toStdWString())); QVERIFY2(bool(opened),opened.error.c_str());
    for(auto at:{std::int64_t(96000),std::int64_t(234000),std::int64_t(240000),std::int64_t(456000)}) {
        const auto mixed=mixer.read(at,12000); const auto decoded=reader.read(at,12000); QVERIFY2(bool(mixed),mixed.error.c_str()); QVERIFY2(bool(decoded),decoded.error.c_str());
        QCOMPARE(mixed.samples.size(),std::size_t(24000)); QCOMPARE(decoded.samples.size(),std::size_t(24000));
        for(int ch=0;ch<2;++ch) {const auto freq=dominant(decoded.samples,ch), voice=amplitude(decoded.samples,ch,440), tone=amplitude(decoded.samples,ch,220); double err=0;
            for(int i=0;i<12000;++i) {const double d=decoded.samples[2*i+ch]-mixed.samples[2*i+ch]; err+=d*d;} err=std::sqrt(err/12000);
            qInfo()<<"Export frame"<<at<<"channel"<<ch<<"dominant"<<freq<<"440"<<voice<<"220"<<tone<<"RMSE"<<err;
            QVERIFY(std::abs(freq-440)<=5); QVERIFY(voice>0.015); QVERIFY(tone>0.015); QVERIFY(err<0.03);
        }
    }
    qInfo().noquote()<<"T45 export and project:"<<dir;
}

void TempoTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(TEMPO_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); auto* c=w->findChild<app::EditorController*>(); QVERIFY(c);
    const QString fixture=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"); c->importUrls({QUrl::fromLocalFile(fixture)});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    auto* model=c->sourceModel(); const auto sourceId=model->data(model->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(c->appendSource(sourceId));
    core::Id video,audio; for(const auto& clip:c->project().clips) {if(clip.track==core::TrackKind::Video)video=clip.id; if(clip.track==core::TrackKind::Original)audio=clip.id;} QVERIFY(!video.empty() && !audio.empty());
    QVERIFY(c->selectClip(QString::fromStdString(video)));
    std::function<QQuickItem*(QQuickItem*,const QString&)> find; find=[&](QQuickItem* root,const QString& name)->QQuickItem*{if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=find(child,name))return x;return nullptr;};
    auto named=[&](const char* name){return find(w->contentItem(),QString::fromLatin1(name));};
    QTRY_VERIFY_WITH_TIMEOUT(named("videoRateField"),5000); auto* field=named("videoRateField"); field->forceActiveFocus();
    QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_0); QTest::keyClick(w,Qt::Key_Comma); QTest::keyClick(w,Qt::Key_5); QTest::keyClick(w,Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(c->selectedVideoClip().value("rateDen").toLongLong()==2,5000); QCOMPARE(core::projectEndUs(c->project()),core::TimeUs(10000000));
    for(const auto& clip:c->project().clips) if(clip.id==audio) QCOMPARE(clip.rateDen,std::int64_t(2));
    QVERIFY(c->requestPreview(2000000)); QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading(),30000); QVERIFY(c->play());
    QElapsedTimer timer; timer.start(); QByteArray collected; QAudioFormat format; qint64 next=-1,last=-1; quint64 generation=0;
    while(timer.elapsed()<10000 && c->playing()) {const auto d=c->audioDiagnostics();const auto f=d.deviceFormat; const int bytes=f.bytesPerFrame();
        if(d.deviceGeneration && f.isValid() && f.channelCount()==2 && bytes>0 && !d.lastAcceptedPcm.isEmpty() && d.lastAcceptedFirstDeviceFrame!=last) {
            if(generation!=d.generation || format!=f || (next>=0 && next!=d.lastAcceptedFirstDeviceFrame)) {collected.clear();generation=d.generation;format=f;next=d.lastAcceptedFirstDeviceFrame;}
            last=d.lastAcceptedFirstDeviceFrame; if(last==next){collected+=d.lastAcceptedPcm;next+=d.lastAcceptedPcm.size()/bytes;}
            if(collected.size()/bytes>=f.sampleRate()/4)break;
        } QTest::qWait(2);
    }
    c->pause(); QVERIFY(format.isValid()); const int bytes=format.bytesPerFrame(); const auto count=collected.size()/bytes; QVERIFY(count>=format.sampleRate()/4);
    for(int ch=0;ch<2;++ch) {double max=0;int peak=0; for(int hz=430;hz<=450;++hz){double re=0,im=0;for(qsizetype i=0;i<count;++i){const auto sample=format.normalizedSampleValue(collected.constData()+i*bytes+ch*format.bytesPerSample());const double phase=2*std::numbers::pi*hz*double(i)/format.sampleRate();re+=sample*std::cos(phase);im+=sample*std::sin(phase);}const double amp=2*std::hypot(re,im)/count;if(amp>max){max=amp;peak=hz;}}
        qInfo()<<"QAudioSink channel"<<ch<<"Hz"<<peak<<"amplitude"<<max<<"frames"<<count<<"rate"<<format.sampleRate(); QVERIFY(std::abs(peak-440)<=5); QVERIFY(max>0.015);}
    QTest::qWait(150); QVERIFY(w->grabWindow().save(QDir(dir).filePath("pair-half-speed.png")));
    QVERIFY(c->addAudioSource(sourceId,app::ClipModel::Music,0)); core::Id standalone;
    for(const auto& clip:c->project().clips) if(clip.track==core::TrackKind::Music)standalone=clip.id; QVERIFY(!standalone.empty());
    QVERIFY(c->selectClip(QString::fromStdString(standalone))); auto* toggle=named("audioInspectorButton"); QVERIFY(toggle);
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,toggle->mapToScene(QPointF(toggle->width()/2,toggle->height()/2)).toPoint());
    QTRY_VERIFY_WITH_TIMEOUT(named("audioRateField"),5000); auto* audioField=named("audioRateField"); audioField->forceActiveFocus();
    QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_2); QTest::keyClick(w,Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(c->selectedAudioClip().value("rateNum").toLongLong(),qint64(2),5000);
    QCOMPARE(c->selectedAudioClip().value("rateDen").toLongLong(),qint64(1));
    for(const auto& clip:c->project().clips) if(clip.id==audio || clip.id==video) QCOMPARE(clip.rateDen,std::int64_t(2));
    QTest::qWait(150); QVERIFY(w->grabWindow().save(QDir(dir).filePath("standalone-double-speed.png")));
    qInfo().noquote()<<"T45 window:"<<dir; w->close();
}

QTEST_MAIN(TempoTest)
#include "tst_tempo.moc"
