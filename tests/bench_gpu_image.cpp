#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "preview/PreviewItem.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSet>
#include <QTest>
#include <stdexcept>
#include <vector>
#include <optional>
#include <chrono>
using namespace montaz;
namespace {
void require(bool ok,const char* text) { if(!ok) throw std::runtime_error(text); }
template<class P> bool waitFor(P p,int ms) { QElapsedTimer t; t.start(); while(!p() && t.elapsed()<ms) QTest::qWait(5); return p(); }
}
int main(int argc,char** argv)
{
    QGuiApplication app(argc,argv);
    try {
        require(argc==4,"Usage: bench_gpu_image RUN SIZE base|effects");
        QString run=QString::fromLocal8Bit(argv[1]), size=QString::fromLocal8Bit(argv[2]), mode=QString::fromLocal8Bit(argv[3]);
        require((size=="1080p60" || size=="4k30") && (mode=="base" || mode=="effects"),"Invalid arguments");
        const int fps=size=="1080p60"?60:30, expected=15*fps;
        QString first=QDir(run).filePath(size+"-0.mp4"),second=QDir(run).filePath(size+"-1.mp4");
        require(QFileInfo::exists(first) && QFileInfo::exists(second),"Missing T32 inputs");
        QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        require(engine.rootObjects().size()==1,"Cannot load window");
        auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); require(window,"Missing window");
        window->resize(1100,700); require(QTest::qWaitForWindowExposed(window,10000),"Window not exposed");
        require(window->rendererInterface()->graphicsApi()==QSGRendererInterface::Direct3D11,"Qt is not D3D11");
        auto* controller=window->findChild<app::EditorController*>(); auto* view=window->findChild<preview::PreviewItem*>(QStringLiteral("previewItem"));
        require(controller && view,"Missing controller/preview");
        qInfo("STAGE import");
        controller->importUrls({QUrl::fromLocalFile(first),QUrl::fromLocalFile(second)});
        require(waitFor([&]{return !controller->importing();},120000),"Import timed out");
        auto* model=controller->sourceModel(); require(model->rowCount()==2,"Wrong source count");
        QString ids[2];
        for(int i=0;i<2;++i) {
            require(model->data(model->index(i,0),app::SourceModel::StatusRole).toInt()==int(app::SourceModel::Ready),"Source not ready");
            ids[i]=model->data(model->index(i,0),app::SourceModel::SourceIdRole).toString();
            require(controller->appendSource(ids[i]),"Append failed");
        }
        require(controller->timelineDurationUs()==15000000,"Wrong timeline duration");
        require(controller->project().profile.fpsNum==fps,"Wrong profile rate");
        if(mode=="effects") {
            QStringList clips; for(const auto& clip:controller->project().clips) if(clip.track==core::TrackKind::Video) clips << QString::fromStdString(clip.id);
            require(clips.size()==2,"Wrong video clip count");
            for(const auto& clip:clips) require(controller->setClipColorEffects(clip,.6,1.2,.1),"Effects rejected");
            require(controller->addCue("Pomiar GPU T61", "0", "15"),"Caption rejected");
        }
        qInfo("STAGE sources imported, timeline assembled");
        controller->setPreviewQuality(app::EditorController::Full);
        require(controller->requestPreview(0),"Seek rejected");
        qInfo("STAGE initial seek and probe");
        const bool ready=waitFor([&]{return !controller->previewLoading() && controller->frameGeneration()==controller->requestGeneration() && view->gpuDiagnostics().device.decoder!=gpu::Support::Unchecked;},120000);
        if(!ready) qInfo() << "STAGE timeout loading" << controller->previewLoading() << "generation" << controller->frameGeneration() << controller->requestGeneration() << "status" << controller->previewError() << "GPU" << view->gpuDiagnostics().reason << "decoder" << int(view->gpuDiagnostics().device.decoder);
        require(ready,"Seek or GPU probe timed out");
        const auto info=view->gpuDiagnostics().device;
        require(info.renderer.adapter && info.decoderAdapter && info.renderer.adapter->vendorId==0x10de && info.renderer.adapter->luid==info.decoderAdapter->luid,"Qt/decoder is not same NVIDIA GPU");
        qInfo("STAGE warmup playback");
        require(controller->play(),"Warm-up rejected");
        require(waitFor([&]{return view->surfaceCounters().presentedSurfaces>=10;},60000),"Warm-up GPU failed");
        QTest::qWait(1000); controller->pause();
        qInfo("STAGE reset after warmup");
        require(controller->requestPreview(0),"Reset seek rejected");
        require(waitFor([&]{return !controller->previewLoading() && controller->frameGeneration()==controller->requestGeneration();},120000),"Reset seek timed out");
        const auto before=view->surfaceCounters(); const auto compBefore=view->compositeCounters(); const auto metricsBefore=controller->previewMetrics();
        QSet<qint64> unique; bool measuring=false; int events=0, wrong=0; QElapsedTimer clock;
        std::optional<diagnostics::MetricsClock::time_point> audioStart;
        std::vector<std::pair<qint64, diagnostics::MetricsClock::time_point>> presentations;
        QObject::connect(controller,&app::EditorController::previewPresented,window,[&](const diagnostics::PreviewPresentation& p){
            if(!measuring || p.playbackSession==0) return;
            const auto idx=p.frame.projectIndex;
            if(p.frame.sourcePreview || idx<0 || idx>=expected || p.frame.revision!=controller->documentRevision()) { ++wrong; return; }
            const int segment=idx/(expected/2);
            if(p.frame.sourceId!=ids[segment].toUtf8() || p.frame.sourceIndex!=idx%(expected/2)) ++wrong;
            unique.insert(idx); presentations.emplace_back(idx,p.swappedAt); ++events;
        });
        qInfo("STAGE measured playback");
        measuring=true; clock.start(); require(controller->play(),"Playback rejected");
        quint64 maxPlayed=0, maxSubmitted=0; int sampleRate=0;
        require(waitFor([&]{
            const auto audio=controller->audioDiagnostics();
            maxPlayed=std::max(maxPlayed,quint64(audio.playedDeviceFrames));
            maxSubmitted=std::max(maxSubmitted,quint64(audio.submittedDeviceFrames));
            if(audio.deviceFormat.sampleRate()>0) sampleRate=audio.deviceFormat.sampleRate();
            if(!audioStart && audio.playedDeviceFrames>0)
                audioStart=diagnostics::MetricsClock::now()-std::chrono::microseconds(audio.positionUs);
            return !controller->playing();
        },45000),"Playback timed out");
        const auto audio=controller->audioDiagnostics();
        const qint64 elapsed=clock.elapsed(); QTest::qWait(250); measuring=false;
        require(audioStart.has_value(),"Audio clock start not observed");
        require(maxPlayed>0 && maxSubmitted>0 && sampleRate>0,"Audio did not run");
        QSet<qint64> audioWindow; double firstMs=0,lastMs=0; bool firstPresentation=true;
        for (const auto& [index,time] : presentations) {
            const double ms=std::chrono::duration<double,std::milli>(time-*audioStart).count();
            if(firstPresentation) { firstMs=ms; firstPresentation=false; } lastMs=ms;
            if(ms>=0 && ms<15000.) audioWindow.insert(index);
        }
        require(!firstPresentation && !audioWindow.isEmpty(),"No audio-window presentations");
        const auto after=view->surfaceCounters(); const auto compAfter=view->compositeCounters(); const auto metricsAfter=controller->previewMetrics();
        require(wrong==0,"Invalid presentation identity"); require(events>0 && after.presentedSurfaces>before.presentedSurfaces,"No GPU presentations");
        require(after.fullReadbacks==before.fullReadbacks,"Full readback during measurement");
        QJsonObject result{{"size",size},{"mode",mode},{"wall_ms",double(elapsed)},{"expected",expected},
            {"unique_presented",unique.size()},{"missing_unique",expected-unique.size()},{"events",events},
            {"unique_in_audio_15s",audioWindow.size()},{"missing_in_audio_15s",expected-audioWindow.size()},
            {"first_presented_minus_audio_ms",firstMs},{"last_presented_minus_audio_ms",lastMs},
            {"audio_sample_rate",sampleRate},{"audio_submitted_frames",double(maxSubmitted)},
            {"audio_played_frames",double(maxPlayed)},
            {"expected_intervals",double(metricsAfter.expectedPlaybackFrames-metricsBefore.expectedPlaybackFrames)},
            {"skipped_intervals",double(metricsAfter.skippedPlaybackFrames-metricsBefore.skippedPlaybackFrames)},
            {"gpu_surfaces",double(after.presentedSurfaces-before.presentedSurfaces)}, {"full_readbacks",double(after.fullReadbacks-before.fullReadbacks)},
            {"composite_frames",double(compAfter.submittedFrames-compBefore.submittedFrames)},
            {"caption_uploads",double(compAfter.captionUploads-compBefore.captionUploads)},
            {"caption_upload_bytes",double(compAfter.captionUploadBytes-compBefore.captionUploadBytes)},
            {"rgb_uploads",double(compAfter.rgbUploads-compBefore.rgbUploads)},
            {"gpu_luid",QString::number(info.renderer.adapter->luid,16)}, {"quality",int(controller->presentedPreviewQuality())}};
        qInfo().noquote()<<QJsonDocument(result).toJson(QJsonDocument::Compact); window->close(); return 0;
    } catch(const std::exception& e) { qCritical("bench_gpu_image: %s",e.what()); return 1; }
}

