#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Append.h"
#include "core/AudioEdits.h"
#include "export/ExportPlanner.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "app/EditorController.h"
#include "preview/AudioOutput.h"
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <functional>
#include "core/History.h"
#include "core/Validate.h"
#include "media/Probe.h"
#include "storage/ProjectJson.h"
#include <QDir>
#include <QProcess>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace montaz;
class EnvelopeTest : public QObject {
    Q_OBJECT
    QString dir;
    core::Project base;
    static constexpr int rate = 48000;
    std::vector<float> render(const core::Project& p, int start, int count, int block) {
        audio::AudioMixer mixer(p);
        std::vector<float> out;
        for (int i=0; i<count; i+=block) {
            auto part=mixer.read(start+i, std::min(block,count-i));
            if (!part) { QTest::qFail(part.error.c_str(),__FILE__,__LINE__); return {}; }
            out.insert(out.end(),part.samples.begin(),part.samples.end());
        }
        return out;
    }
    void compareScaled(const std::vector<float>& actual, const std::vector<float>& ref, double scale, double tol=0.0001) {
        QCOMPARE(actual.size(),ref.size());
        for (size_t i=0;i<actual.size();++i)
            QVERIFY2(std::abs(actual[i]-ref[i]*scale)<tol,qPrintable(QString("próbka %1 kanał %2: %3 oczekiwano %4").arg(qulonglong(i/2)).arg(int(i%2)).arg(actual[i]).arg(ref[i]*scale)));
    }
private slots:
    void initTestCase() {
        dir=QDir(QString::fromUtf8(ENVELOPE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir)); qInfo().noquote()<<"T43 dane syntetyczne:"<<dir;
        const QString file=dir+"/tone.wav";
        QProcess ff;
        ff.start(QString::fromUtf8(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i",
            "aevalsrc=0.2*sin(2*PI*440*t)|0.1*sin(2*PI*660*t):s=48000:d=2", "-c:a","pcm_f32le",file});
        QVERIFY(ff.waitForStarted(10000)); QVERIFY(ff.waitForFinished(60000));
        QVERIFY2(ff.exitStatus()==QProcess::NormalExit && ff.exitCode()==0,ff.readAllStandardError().constData());
        QProcess burst;
        burst.start(QString::fromUtf8(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i",
            "aevalsrc=if(lt(t\\,0.06)\\,0.4*sin(2*PI*440*t)\\,0)|if(lt(t\\,0.06)\\,0.15*sin(2*PI*660*t)\\,0):s=48000:d=2", "-c:a","pcm_f32le",dir+"/burst.wav"});
        QVERIFY(burst.waitForStarted(10000)); QVERIFY(burst.waitForFinished(60000));
        QVERIFY2(burst.exitStatus()==QProcess::NormalExit && burst.exitCode()==0,burst.readAllStandardError().constData());
        auto source=media::probe(std::filesystem::path(file.toStdWString()));
        QVERIFY2(bool(source),source.error.c_str()); base.sources={source.source};
        core::Clip clip; clip.sourceId=source.source.id; clip.track=core::TrackKind::Music;
        clip.streamIndex=core::defaultStreamIndex(source.source,clip.track).value_or(-1);
        clip.outUs=2000000; base.clips={clip}; QVERIFY(core::validateProject(base).ok());
    }
    void gain_data() {
        QTest::addColumn<double>("db");
        QTest::newRow("minus-60") << -60.0; QTest::newRow("minus-6") << -6.0;
        QTest::newRow("zero") << 0.0; QTest::newRow("plus-12") << 12.0;
    }
    void gain() {
        QFETCH(double,db); auto p=base; p.clips[0].audio.gainDb=db;
        QVERIFY(core::validateProject(p).ok());
        const auto ref=render(base,12000,4800,4800), actual=render(p,12000,4800,4800);
        QVERIFY(!ref.empty()); compareScaled(actual,ref,std::pow(10.0,db/20.0));
        double energyRef=0, energyActual=0; for(std::size_t i=0;i<ref.size();++i) {energyRef+=ref[i]*ref[i]; energyActual+=actual[i]*actual[i];}
        qInfo()<<"gain dB"<<db<<"measured RMS ratio"<<std::sqrt(energyActual/energyRef);
    }
    void invalidBounds() {
        for (double db : {-60.001,12.001,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}) {
            auto p=base; p.clips[0].audio.gainDb=db; QVERIFY(!core::validateProject(p).ok());
        }
        for (auto durations : {std::pair<core::TimeUs,core::TimeUs>{-1,0},{0,-1},{1000000,1000001}}) {
            auto p=base; p.clips[0].audio.fadeInUs=durations.first; p.clips[0].audio.fadeOutUs=durations.second;
            QVERIFY(!core::validateProject(p).ok());
        }
        auto p=base; p.clips[0].audio.fadeInUs=1000000; p.clips[0].audio.fadeOutUs=1000000;
        QVERIFY(core::validateProject(p).ok());
    }
    void rampsAndBlocks() {
        auto p=base; p.clips[0].audio.fadeInUs=1000000; p.clips[0].audio.fadeOutUs=1000000;
        const auto reference=render(base,0,rate*2,4096); QVERIFY(!reference.empty());
        const auto whole=render(p,0,rate*2,rate*2), small=render(p,0,rate*2,137);
        QVERIFY(!whole.empty()); compareScaled(small,whole,1.0,0.00001);
        for (int center : {rate/2,rate+rate/2}) {
            const int start=center-120;
            const auto seek=render(p,start,240,41); QCOMPARE(seek.size(),std::size_t(480));
            double sumRef=0,sumRamp=0; for(int i=0;i<240;++i) for(int ch=0;ch<2;++ch) {const auto a=reference[2*(start+i)+ch],b=seek[2*i+ch]; sumRef+=a*a; sumRamp+=b*b;}
            qInfo()<<"ramp midpoint sample"<<center<<"measured RMS ratio"<<std::sqrt(sumRamp/sumRef);
            for (int i=0;i<240;++i) for(int ch=0;ch<2;++ch) {
                const int k=start+i; const double factor=k<rate ? double(k)/rate : double(2*rate-k)/rate;
                QVERIFY(std::abs(seek[2*i+ch]-reference[2*k+ch]*factor)<0.0002);
                QVERIFY(std::abs(seek[2*i+ch]-whole[2*k+ch])<0.00001);
            }
        }
    }
    void muteTracks() {
        for (auto track : {core::TrackKind::Original,core::TrackKind::Music,core::TrackKind::Voice}) {
            auto p=base; p.clips[0].track=track;
            auto ref=render(p,12000,1000,1000); QVERIFY(!ref.empty());
            for (auto& t:p.tracks) if(t.kind==track) t.muted=true;
            auto muted=render(p,12000,1000,1000); QCOMPARE(muted.size(),ref.size());
            for (float sample:muted) QCOMPARE(sample,0.0f);
        }
    }
    void clipping() {
        auto p=base; p.clips[0].audio.gainDb=12.0;
        auto second=p.clips[0]; second.id=core::newId(); second.track=core::TrackKind::Voice; p.clips.push_back(second);
        audio::AudioMixer mixer(p); std::vector<float> pcm(4800*2); std::vector<audio::StereoPeak> peaks(4800);
        const auto result=mixer.readIntoMetered(12000,pcm,peaks); QVERIFY2(bool(result),result.error.c_str());
        float left=0,right=0; bool limited=false;
        for (size_t i=0;i<peaks.size();++i) {
            left=std::max(left,peaks[i].left); right=std::max(right,peaks[i].right);
            QVERIFY(std::abs(pcm[2*i])<=1.0f); QVERIFY(std::abs(pcm[2*i+1])<=1.0f);
            limited|=std::abs(pcm[2*i])>=0.99999f;
        }
        QVERIFY(left>1.0f); QVERIFY(right<1.0f); QVERIFY(limited);
        QVERIFY(result.stereoPeakBeforeLimit.clipped());
        QVERIFY(std::abs(result.stereoPeakBeforeLimit.left-left)<0.0001f);
        QVERIFY(std::abs(result.stereoPeakBeforeLimit.right-right)<0.0001f);
    }
    void exportComparison() {
        const auto video=media::probe(std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4").toStdWString()));
        QVERIFY2(bool(video),video.error.c_str()); core::Project p; p.sources={video.source,base.sources[0]};
        const auto appended=core::appendSource(p,video.source.id); QVERIFY2(appended.project,appended.error.c_str());
        QVERIFY(exporting::ExportPlanner::plan(*appended.project).audio.canCopy());
        for (int kind=0;kind<4;++kind) { auto edited=*appended.project;
            for (auto& clip:edited.clips) if(clip.track==core::TrackKind::Original) {
                if(kind==0) clip.audio.gainDb=-6; if(kind==1) clip.audio.fadeInUs=500000; if(kind==2) clip.audio.fadeOutUs=500000;
            }
            if(kind==3) for(auto& track:edited.tracks) if(track.kind==core::TrackKind::Original) track.muted=true;
            const auto decision=exporting::ExportPlanner::plan(edited); QVERIFY(!decision.audio.canCopy());
            qInfo()<<"Audio processing excludes copy, case"<<kind<<QString::fromStdString(decision.audio.reason);
        }
        auto added=core::addAudioClip(*appended.project,base.sources[0].id,core::TrackKind::Music,1000000); QVERIFY2(added.project,added.error.c_str());
        p=*added.project; for(auto& c:p.clips) if(c.id==added.clipId) c.audio={-6.0,750000,750000};
        for(auto& t:p.tracks) if(t.kind==core::TrackKind::Original) t.muted=true;
        QVERIFY(core::validateProject(p).ok()); const auto plan=exporting::ExportPlanner::plan(p); QVERIFY(!plan.audio.canCopy());
        const QString path=dir+"/envelope.mp4";
        try { exporting::RenderSettings settings; settings.mode=exporting::RenderMode::Automatic;
            exporting::RenderJob job(p,settings); const auto result=job.run(std::filesystem::path(path.toStdWString()),[&](const auto& file,const auto& r){return exporting::verifyOutput(file,p.profile,r);});
            QCOMPARE(result.videoFrames,std::int64_t(150)); QCOMPARE(result.audioSamples,std::int64_t(240000)); QVERIFY(!result.plan.audio.canCopy());
        } catch(const std::exception& e){QFAIL(e.what());}
        const auto ref=render(p,0,240000,4096); QCOMPARE(ref.size(),std::size_t(480000));
        audio::AudioReader reader; const auto opened=reader.open(std::filesystem::path(path.toStdWString())); QVERIFY2(bool(opened),opened.error.c_str());
        const auto decoded=reader.read(0,240000); QVERIFY2(bool(decoded),decoded.error.c_str()); QCOMPARE(decoded.samples.size(),ref.size());
        for(int channel=0;channel<2;++channel) {
            double squared=0, signal=0, dot=0, actual=0;
            for(std::size_t k=0;k<240000;++k) {const auto a=ref[2*k+channel], b=decoded.samples[2*k+channel]; squared+=(a-b)*(a-b); signal+=a*a; actual+=b*b; dot+=a*b;}
            const double rms=std::sqrt(squared/240000.0), corr=dot/std::sqrt(signal*actual);
            qInfo()<<"AAC versus preview mixer channel"<<channel<<"RMSE"<<rms<<"correlation"<<corr;
            QVERIFY(rms<0.015); QVERIFY(corr>0.97);
        }
        preview::AudioOutput output; output.startRange(std::make_shared<const core::Project>(p),1,{1375000,{}},{1475000,{}});
        preview::AudioOutputDiagnostics diag;
        QTRY_VERIFY_WITH_TIMEOUT((diag=output.diagnostics(),diag.deviceGeneration!=0 && !diag.lastAcceptedPcm.isEmpty()),10000);
        const auto format=diag.deviceFormat; QVERIFY(format.sampleRate()>0); QCOMPARE(format.channelCount(),2);
        const int frameBytes=format.bytesPerFrame(); QVERIFY(frameBytes>0);
        const auto first=diag.firstMixSample; const auto count=diag.lastAcceptedPcm.size()/frameBytes;
        QVERIFY(first>=0 && count>0); double previewError=0, exportError=0;
        for(qsizetype i=0;i<count;++i) for(int channel=0;channel<2;++channel) {
            const double index=first+double(diag.lastAcceptedFirstDeviceFrame+i)*48000/format.sampleRate();
            const auto k=std::size_t(index); QVERIFY(k+1<240000); const double fraction=index-k;
            const float sample=format.normalizedSampleValue(diag.lastAcceptedPcm.constData()+i*frameBytes+channel*format.bytesPerSample());
            const double baseline=ref[2*k+channel]*(1-fraction)+ref[2*(k+1)+channel]*fraction;
            const double exported=decoded.samples[2*k+channel]*(1-fraction)+decoded.samples[2*(k+1)+channel]*fraction;
            previewError+=(sample-baseline)*(sample-baseline); exportError+=(sample-exported)*(sample-exported);
        }
        output.stop(); previewError=std::sqrt(previewError/(2*count)); exportError=std::sqrt(exportError/(2*count));
        qInfo()<<"Actual preview PCM versus mixer and AAC"<<"rate"<<format.sampleRate()<<"frames"<<count<<"first"<<first<<"RMSE"<<previewError<<exportError;
        QVERIFY(previewError<(format.sampleRate()==48000 ? 0.003 : 0.02)); QVERIFY(exportError<(format.sampleRate()==48000 ? 0.02 : 0.03));
        qInfo().noquote()<<"T43 export:"<<path;
    }
    void windowWorkflow();
    void persistenceAndHistory() {
        auto p=base; p.clips[0].audio={-6.0,250000,500000};
        for(auto& t:p.tracks) if(t.kind==core::TrackKind::Music) t.muted=true;
        core::History history(base); QVERIFY(history.apply(p).changed);
        auto undone=history.undo(); QVERIFY(undone); QVERIFY(*undone==base);
        auto redone=history.redo(); QVERIFY(redone); QVERIFY(*redone==p);
        const auto name=dir+"/envelope.montaz"; auto saved=storage::ProjectJson::save(p,name);
        QVERIFY2(bool(saved),qPrintable(saved.error)); auto loaded=storage::ProjectJson::load(name);
        QVERIFY2(bool(loaded),qPrintable(loaded.error)); QVERIFY(loaded.project);
        QVERIFY(loaded.project->clips[0].audio==p.clips[0].audio);
        for(size_t i=0;i<p.tracks.size();++i) QCOMPARE(loaded.project->tracks[i].muted,p.tracks[i].muted);
    }
};
void EnvelopeTest::windowWorkflow() {
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c=w->findChild<app::EditorController*>(); QVERIFY(c);
    const QString video=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4");
    c->importUrls({QUrl::fromLocalFile(video),QUrl::fromLocalFile(dir+"/burst.wav")});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    auto id=[&](int row){auto* model=c->sourceModel();return model->data(model->index(row,0),app::SourceModel::SourceIdRole).toString();};
    QVERIFY(c->appendSource(id(0))); QVERIFY(c->addAudioSource(id(1),app::ClipModel::Music,0));
    const auto music=std::find_if(c->project().clips.begin(),c->project().clips.end(),[](const auto& clip){return clip.track==core::TrackKind::Music;});
    QVERIFY(music!=c->project().clips.end()); const QString clipId=QString::fromStdString(music->id); QVERIFY(c->selectClip(clipId));
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;
    find=[&](QQuickItem* root,const QString& name)->QQuickItem*{if(!root)return nullptr; if(root->objectName()==name && root->isVisible())return root; for(auto* child:root->childItems()) if(auto* x=find(child,name))return x; return nullptr;};
    auto named=[&](const char* name){return find(w->contentItem(),QString::fromLatin1(name));};
    auto center=[](QQuickItem* item){return item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint();};
    auto click=[&](QQuickItem* item){QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,center(item));};
    auto* toggle=named("audioInspectorButton"); QVERIFY(toggle); click(toggle);
    QTRY_VERIFY_WITH_TIMEOUT(named("audioGainField") && named("audioPeakLeft") && named("audioPeakRight") && named("audioClippingIndicator"),5000);
    auto field=[&](const char* name,const char* value){auto* item=named(name); if(!item)return false; item->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); for(const char* p=value;*p;++p) {const int key=(*p>='0' && *p<='9') ? Qt::Key_0+(*p-'0') : (*p=='-' ? Qt::Key_Minus : Qt::Key_Period); QTest::keyClick(w,Qt::Key(key));} return true;};
    QVERIFY(field("audioGainField","-6")); QVERIFY(field("audioFadeInField","0.25")); QVERIFY(field("audioFadeOutField","0.5")); QTest::keyClick(w,Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(c->selectedAudioClip().value("gainDb").toDouble(),-6.0,5000);
    QCOMPARE(c->selectedAudioClip().value("fadeInUs").toLongLong(),qint64(250000)); QCOMPARE(c->selectedAudioClip().value("fadeOutUs").toLongLong(),qint64(500000));
    const auto edited=c->project(); QVERIFY(field("audioFadeInField","1.8")); QTest::keyClick(w,Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(!c->audioEditError().isEmpty(),5000); QVERIFY(c->project()==edited);
    qInfo().noquote()<<"Invalid fade:"<<c->audioEditError(); QVERIFY(c->undo()); QVERIFY(c->redo()); QCOMPARE(c->selectedAudioClip().value("gainDb").toDouble(),-6.0);
    auto* mute=named("muteOriginalTrack"); QVERIFY(mute); mute->forceActiveFocus(); QTest::keyClick(w,Qt::Key_Space); QTRY_VERIFY_WITH_TIMEOUT(c->trackMuted(app::ClipModel::Original),5000);
    QVERIFY(field("audioGainField","12")); QVERIFY(field("audioFadeInField","0")); QVERIFY(field("audioFadeOutField","0")); QTest::keyClick(w,Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(c->selectedAudioClip().value("gainDb").toDouble(),12.0,5000);
    float maxLeft=0, maxRight=0; bool sawClip=false;
    connect(c,&app::EditorController::audioMeterChanged,this,[&](){maxLeft=std::max(maxLeft,c->audioPeakLeft()); maxRight=std::max(maxRight,c->audioPeakRight()); sawClip|=c->audioClipping();});
    QVERIFY(c->requestPreview(0)); QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading(),30000); QVERIFY(c->play());
    QTRY_VERIFY_WITH_TIMEOUT(c->audioClipping(),10000);
    auto* left=named("audioPeakLeft"); auto* right=named("audioPeakRight"); auto* clipIndicator=named("audioClippingIndicator"); QVERIFY(left && right && clipIndicator);
    qInfo()<<"Meter max L/R and clip"<<maxLeft<<maxRight<<sawClip;
    QVERIFY(maxLeft>1.0); QVERIFY(maxRight>0.1); QVERIFY(maxRight<1.0); QVERIFY(sawClip);
    QTRY_VERIFY_WITH_TIMEOUT(clipIndicator->property("clipping").toBool(),5000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("meter-clipped.png"))); c->pause();
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("inspector.png"))); qInfo().noquote()<<"T43 window:"<<dir; w->close();
}

QTEST_MAIN(EnvelopeTest)
#include "tst_envelope.moc"
