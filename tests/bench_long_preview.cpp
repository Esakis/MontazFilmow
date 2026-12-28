#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "app/ClipModel.h"
#include "cache/CacheStore.h"
#include "core/Time.h"
#include "media/FrameIndex.h"
#include "preview/PreviewItem.h"
#include "preview/TimelineMedia.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSet>
#include <QTest>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <numeric>
#include <random>
#include <stdexcept>
#include <tuple>
#include <vector>

using namespace montaz;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class P> bool waitFor(P p, int ms) {
    QElapsedTimer t; t.start(); while (!p() && t.elapsed() < ms) QTest::qWait(2); return p();
}
void writeNew(const QString& path, const QByteArray& data) {
    QFile f(path); require(f.open(QIODevice::WriteOnly | QIODevice::NewOnly), "Cannot create output");
    require(f.write(data) == data.size(), "Cannot write output");
}
int imageNumber(const QImage& image, int width, int height) {
    if (image.width()!=width || image.height()!=height) return -1;
    int n=0;
    for (int bit=0; bit<11; ++bit) {
        int sum=0;
        for (int y=116; y<125; ++y) for (int x=32+48*bit; x<41+48*bit; ++x)
            sum+=image.pixelColor(x,y).red();
        const int mean=sum/81;
        if (mean>180) n|=1<<bit; else if (mean>75) return -1;
    }
    return n;
}
struct Sample { int quality; bool proxy; int number; };
using Key = std::tuple<quint64,quint64,qint64,qint64>;
}

// T64: seek and real-window playback measurements.
int main(int argc, char** argv) {
    if(qEnvironmentVariableIntValue("MONTAZ_QUEUE_DIAGNOSTICS")==1) {
        qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& message) {
            const auto utf8=message.toUtf8();
            std::fwrite(utf8.constData(),1,std::size_t(utf8.size()),stderr);
            std::fputc('\n',stderr);
            std::fflush(stderr);
        });
    }
    QGuiApplication app(argc,argv);
    try {
        require(argc==5 || argc==6,"Usage: bench_long_preview RUN SIZE TRIAL original|proxy [seek-only|pixels]");
        const QString run=QDir::cleanPath(QString::fromLocal8Bit(argv[1]));
        const QString size=QString::fromLocal8Bit(argv[2]);
        const QString trial=QDir::cleanPath(QString::fromLocal8Bit(argv[3]));
        const QString mode=QString::fromLocal8Bit(argv[4]);
        const QString diagnostic=argc==6 ? QString::fromLocal8Bit(argv[5]) : QString();
        require(diagnostic.isEmpty() || diagnostic=="seek-only" || diagnostic=="pixels", "Invalid diagnostic mode");
        require(QDir::isAbsolutePath(run) && QDir::isAbsolutePath(trial),"Paths must be absolute");
        require(QFileInfo(run).isDir() && QFileInfo(trial).isDir(),"Missing directory");
        require(QFileInfo(trial).canonicalPath()==QFileInfo(run).canonicalFilePath(),"Trial must be a direct child of run");
        require(QDir(trial).entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden).isEmpty(),"Trial must be empty");
        require(size=="1080p60" || size=="4k30","Invalid size");
        require(mode=="original" || mode=="proxy","Invalid mode");
        const int fps=size=="1080p60"?60:30, width=size=="1080p60"?1920:3840, height=size=="1080p60"?1080:2160;
        const int segment=fps*15/2, count=segment*8;
        const QString source=QDir(run).filePath(size+"-0.mp4");
        require(QFileInfo::exists(source),"Missing T32 source A");
        media::FrameIndex index(std::filesystem::path(source.toStdWString()));
        require(waitFor([&]{ auto s=index.progress().status; return s==media::VideoReadStatus::EndOfStream || s==media::VideoReadStatus::Error; },180000),"Index timeout");
        require(index.progress().status==media::VideoReadStatus::EndOfStream && index.progress().indexedFrames==static_cast<unsigned>(segment),"Incorrect source index");
        QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        require(engine.rootObjects().size()==1,"Cannot load window");
        auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); require(window,"Missing window");
        window->resize(1100,700); require(QTest::qWaitForWindowExposed(window,10000),"Window not exposed");
        auto* c=window->findChild<app::EditorController*>();
        auto* view=window->findChild<preview::PreviewItem*>(QStringLiteral("previewItem"));
        require(c && view,"Missing controller or preview");
        cache::CacheStore::Options options; options.directory=QDir(trial).filePath("cache"); options.limitBytes=500000000;
        c->timelineMedia()->configureDiskCache(options,false);
        c->importUrls({QUrl::fromLocalFile(source)});
        require(waitFor([&]{return !c->importing();},120000),"Import timeout");
        auto* model=c->sourceModel(); require(model->rowCount()==1,"Wrong source count");
        require(model->data(model->index(0,0),app::SourceModel::StatusRole).toInt()==int(app::SourceModel::Ready),"Source not ready");
        const QString id=model->data(model->index(0,0),app::SourceModel::SourceIdRole).toString();
        for(int i=0;i<8;++i) {
            require(c->appendSource(id),"Append failed");
            require(c->addAudioSource(id, app::ClipModel::Music, i*7500000.0),"Second audio track failed");
        }
        require(c->timelineDurationUs()==60000000,"Wrong timeline duration");
        require(c->project().profile.width==width && c->project().profile.height==height && c->project().profile.fpsNum==fps && c->project().profile.fpsDen==1,"Wrong profile");
        QStringList videoClips;
        for(const auto& clip:c->project().clips) if(clip.track==core::TrackKind::Video)
            videoClips << QString::fromStdString(clip.id);
        for(const auto& clip:videoClips)
            require(c->setClipColorEffects(clip,.6,1.2,.1),"Filter failed");
        require(c->addCue("Pomiar T64", "0", "60"),"Caption failed");
        if(mode=="proxy") {
            require(c->openSource(id),"Cannot select source for proxy");
            require(waitFor([&]{return c->proxyState()==int(app::EditorController::ProxyMissing);},30000),"Proxy state timeout");
            c->createProxy();
            require(waitFor([&]{return c->proxyState()==int(app::EditorController::ProxyReady) || c->proxyState()==int(app::EditorController::ProxyFailed);},600000),"Proxy build timeout");
            require(c->proxyState()==int(app::EditorController::ProxyReady),"Proxy build failed"); c->useProxy();
        }
        c->showFilm();
        c->setPreviewQuality(app::EditorController::Full);
        const auto revision=c->documentRevision();
        std::map<Key,std::vector<Sample>> samples;
        bool measuring=false; QSet<qint64> unique; int events=0, wrong=0, unmatched=0, pixelChecked=0, pixelWrong=0;
        std::map<int,int> qualities; int proxyFrames=0;
        std::vector<std::pair<qint64,diagnostics::MetricsClock::time_point>> presentations;
        bool seeking=false, got=false; int target=-1, number=-1, quality=-1, proxy=-1, ambiguous=0; quint64 generation=0; double latency=0;
        QElapsedTimer seekClock;
        double readyMs=0, imageMs=0, swapAfterImageMs=0, compositeSubmissionMs=0;
        diagnostics::MetricsClock::time_point imageDone{};
        std::chrono::nanoseconds compositeStart{};
        QObject::connect(c,&app::EditorController::previewFrameChanged,window,[&]{
            if((!seeking && !measuring) || c->projectFrameIndex()<0) return;
            const Key key{c->frameRevision(),c->frameGeneration(),c->projectFrameIndex(),c->frameTimeUs()};
            if(seeking) readyMs=seekClock.nsecsElapsed()/1e6;
            int pixelNumber=-1;
            if(seeking || diagnostic=="pixels") {
                QElapsedTimer imageClock; imageClock.start();
                pixelNumber=imageNumber(view->image(),width,height);
                if(seeking) { imageMs=imageClock.nsecsElapsed()/1e6; imageDone=diagnostics::MetricsClock::now(); }
            }
            samples[key].push_back({int(c->presentedPreviewQuality()),c->previewUsesProxy(),pixelNumber});
        });
        QObject::connect(c,&app::EditorController::previewPresented,window,[&](const diagnostics::PreviewPresentation& p){
            if(measuring && p.playbackSession!=0) {
                const auto idx=p.frame.projectIndex;
                if(p.frame.sourcePreview || p.frame.revision!=revision || idx<0 || idx>=count || p.frame.sourceId!=id.toUtf8() || p.frame.sourceIndex!=idx%segment) { ++wrong; return; }
                ++events; unique.insert(idx); presentations.emplace_back(idx,p.swappedAt);
                auto it=samples.find(Key{p.frame.revision,p.frame.generation,idx,p.frame.timeUs});
                if(it==samples.end() || it->second.size()!=1) ++unmatched;
                else {
                    const auto& sample=it->second.front();
                    ++qualities[sample.quality]; if(sample.proxy) ++proxyFrames;
                    if(diagnostic=="pixels") { ++pixelChecked; if(sample.number!=idx%segment+1) ++pixelWrong; }
                    samples.erase(it);
                }
                return;
            }
            if(!seeking || p.frame.revision!=revision || p.frame.generation!=generation || p.frame.projectIndex!=target || p.frame.sourcePreview) return;
            if(p.frame.sourceId!=id.toUtf8() || p.frame.sourceIndex!=target%segment || !p.requestToPresentation) return;
            auto it=samples.find(Key{p.frame.revision,p.frame.generation,p.frame.projectIndex,p.frame.timeUs});
            if(it==samples.end() || it->second.size()!=1) { ++ambiguous; return; }
            const auto& s=it->second.front(); number=s.number; quality=s.quality; proxy=s.proxy?1:0;
            latency=std::chrono::duration<double,std::milli>(*p.requestToPresentation).count();
            swapAfterImageMs=std::chrono::duration<double,std::milli>(p.swappedAt-imageDone).count();
            compositeSubmissionMs=std::chrono::duration<double,std::milli>(view->compositeCounters().submissionTime-compositeStart).count();
            got=true;
        });
        auto seek=[&](int idx) {
            target=idx; got=false; number=-1; quality=-1; proxy=-1; samples.clear(); seeking=true;
            const qint64 us=core::frameStartUs(idx,core::Rate(fps,1))+(idx?1:0);
            compositeStart=view->compositeCounters().submissionTime; seekClock.start();
            require(c->requestPreview(us),"Seek rejected"); generation=c->requestGeneration();
            require(waitFor([&]{return got;},120000),"Seek presentation or metadata timeout");
            require(number==idx%segment+1 && latency>=0,"Wrong presented frame number");
            require(proxy==0,"Stopped seek unexpectedly used proxy"); seeking=false;
            require(quality==int(app::EditorController::Full),"Stopped seek was not full quality");
        };
        for(int i=0;i<8;++i) seek((i*107+19)%count);
        std::vector<int> targets(count); std::iota(targets.begin(),targets.end(),0);
        std::mt19937 rng(0x543332u); std::shuffle(targets.begin(),targets.end(),rng);
        QByteArray csv("target_index,source_index,expected_number,actual_number,latency_ms,quality,uses_proxy,ambiguous_events,generation,revision,request_to_frame_ready_ms,image_read_ms,after_image_to_swap_ms,composite_submission_ms\n");
        std::vector<double> times;
        for(int i=0;i<100;++i) {
            const int idx=targets[i]; const int previous=ambiguous; seek(idx); times.push_back(latency);
            csv+=QByteArray::number(idx)+','+QByteArray::number(idx%segment)+','+QByteArray::number(idx%segment+1)+','+QByteArray::number(number)+','+QByteArray::number(latency,'f',3)+','+QByteArray::number(quality)+','+QByteArray::number(proxy)+','+QByteArray::number(ambiguous-previous)+','+QByteArray::number(generation)+','+QByteArray::number(revision)+','+QByteArray::number(readyMs,'f',3)+','+QByteArray::number(imageMs,'f',3)+','+QByteArray::number(swapAfterImageMs,'f',3)+','+QByteArray::number(compositeSubmissionMs,'f',3)+'\n';
        }
        writeNew(QDir(trial).filePath("seeks.csv"),csv);
        std::sort(times.begin(),times.end());
        if(diagnostic=="seek-only") {
            require(window->rendererInterface()->graphicsApi()==QSGRendererInterface::Direct3D11,"Qt is not D3D11");
            const auto info=view->gpuDiagnostics().device;
            require(info.renderer.adapter && info.decoderAdapter,"GPU adapter unavailable");
            const QJsonObject result{{"status","complete"},{"size",size},{"mode",mode},{"seek_count",100},
                {"p95_ms",times[94]},{"maximum_ms",times.back()},{"seek_ambiguous_events",ambiguous},
                {"stopped_seek_uses_original",true},{"full_quality",true},
                {"renderer_luid",QString::number(info.renderer.adapter->luid,16)},
                {"decoder_luid",QString::number(info.decoderAdapter->luid,16)}};
            writeNew(QDir(trial).filePath("seek-summary.json"),QJsonDocument(result).toJson());
            qInfo().noquote()<<QJsonDocument(result).toJson(QJsonDocument::Compact); window->close(); return 0;
        }
        require(window->rendererInterface()->graphicsApi()==QSGRendererInterface::Direct3D11,"Qt is not D3D11");
        require(c->requestPreview(0),"Reset rejected");
        require(waitFor([&]{return !c->previewLoading() && c->frameGeneration()==c->requestGeneration() && view->gpuDiagnostics().device.decoder!=gpu::Support::Unchecked;},120000),"Reset or GPU probe timeout");
        const auto info=view->gpuDiagnostics().device;
        require(info.renderer.adapter && info.decoderAdapter,"GPU adapter unavailable");
        require(c->play(),"Warm-up rejected"); QTest::qWait(1500); c->pause();
        require(c->requestPreview(0),"Reset rejected");
        require(waitFor([&]{return !c->previewLoading() && c->frameGeneration()==c->requestGeneration();},120000),"Reset timeout");
        const auto before=view->surfaceCounters(); const auto compBefore=view->compositeCounters(); const auto metricsBefore=c->previewMetrics();
        samples.clear(); measuring=true; QElapsedTimer clock; clock.start();
        quint64 swapCount = 0;
        QObject::connect(window, &QQuickWindow::frameSwapped, window, [&]{ ++swapCount; });
        QByteArray exposureCsv("elapsed_ms,visible,visibility,exposed,active,swaps,controller_us,preview_us,playing\n");
        qint64 lastExposureSample = -1000;
        int priorExposure = -1;
        const auto recordExposure = [&] {
            const int flags = (window->isVisible() ? 1 : 0) | (window->isExposed() ? 2 : 0)
                            | (window->isActive() ? 4 : 0) | (int(window->visibility()) << 3);
            if (flags != priorExposure || clock.elapsed() - lastExposureSample >= 1000) {
                exposureCsv += QByteArray::number(clock.elapsed()) + ',' + QByteArray::number(window->isVisible()) + ','
                    + QByteArray::number(int(window->visibility())) + ',' + QByteArray::number(window->isExposed()) + ','
                    + QByteArray::number(window->isActive()) + ',' + QByteArray::number(swapCount) + ','
                    + QByteArray::number(c->frameTimeUs()) + ',' + QByteArray::number(view->frameTimeUs()) + ','
                    + QByteArray::number(c->playing()) + '\n';
                priorExposure = flags; lastExposureSample = clock.elapsed();
            }
        };
        require(c->play(),"Playback rejected");
        quint64 maxPlayed=0,maxSubmitted=0; int sampleRate=0;
        std::optional<diagnostics::MetricsClock::time_point> audioStart;
        require(waitFor([&]{
            recordExposure();
            const auto audio=c->audioDiagnostics();
            maxPlayed=std::max(maxPlayed,quint64(audio.playedDeviceFrames));
            maxSubmitted=std::max(maxSubmitted,quint64(audio.submittedDeviceFrames));
            if(audio.deviceFormat.sampleRate()>0) sampleRate=audio.deviceFormat.sampleRate();
            if(!audioStart && audio.playedDeviceFrames>0) audioStart=diagnostics::MetricsClock::now()-std::chrono::microseconds(audio.positionUs);
            return !c->playing();
        },120000),"Playback timeout");
        recordExposure();
        const qint64 elapsed=clock.elapsed(); QTest::qWait(250); measuring=false;
        writeNew(QDir(trial).filePath("exposure.csv"), exposureCsv);
        require(audioStart.has_value() && maxPlayed>0 && maxSubmitted>0 && sampleRate>0,"Audio clock unavailable");
        require(!presentations.empty(),"No playback presentations");
        require(maxPlayed >= quint64(sampleRate)*59 && maxSubmitted >= quint64(sampleRate)*59,"Audio playback shorter than 59 seconds");
        require(mode!="proxy" || proxyFrames>0,"Proxy was not presented during playback");
        QSet<qint64> audioWindow; double firstMs=0,lastMs=0; bool first=true;
        for(const auto& [idx,time]:presentations) {
            double ms=std::chrono::duration<double,std::milli>(time-*audioStart).count();
            if(first) { firstMs=ms; first=false; } lastMs=ms;
            if(ms>=0 && ms<60000) audioWindow.insert(idx);
        }
        const auto after=view->surfaceCounters(); const auto compAfter=view->compositeCounters(); const auto metricsAfter=c->previewMetrics();
        QJsonObject qualityCounts; for(const auto& [q,n]:qualities) qualityCounts.insert(QString::number(q),n);
        QJsonObject result{{"status","complete"},{"size",size},{"mode",mode},{"seek_count",100},{"p95_ms",times[94]},
            {"stopped_seek_uses_original",true},{"seek_ambiguous_events",ambiguous},
            {"seek_measurement_note","Pixel inspection occurs in previewFrameChanged before frameSwapped and contributes overhead to latency."},
            {"wall_ms",double(elapsed)},{"expected",count},{"unique_presented",unique.size()},
            {"missing_unique",count-unique.size()},{"missing_percent",100.0*(count-unique.size())/count},
            {"events",events},{"invalid_identity_events",wrong},{"ambiguous_quality_events",unmatched},
            {"pixel_diagnostic",diagnostic=="pixels"},{"pixel_checked",pixelChecked},{"pixel_wrong",pixelWrong},
            {"quality_counts",qualityCounts},{"proxy_presentations",proxyFrames},
            {"unique_in_audio_60s",audioWindow.size()},{"missing_in_audio_60s",count-audioWindow.size()},
            {"first_presented_minus_audio_ms",firstMs},{"last_presented_minus_audio_ms",lastMs},
            {"audio_sample_rate",sampleRate},{"audio_submitted_frames",double(maxSubmitted)},{"audio_played_frames",double(maxPlayed)},
            {"expected_intervals",double(metricsAfter.expectedPlaybackFrames-metricsBefore.expectedPlaybackFrames)},
            {"skipped_intervals",double(metricsAfter.skippedPlaybackFrames-metricsBefore.skippedPlaybackFrames)},
            {"gpu_surfaces",double(after.presentedSurfaces-before.presentedSurfaces)}, {"full_readbacks",double(after.fullReadbacks-before.fullReadbacks)},
            {"composite_frames",double(compAfter.submittedFrames-compBefore.submittedFrames)},
            {"caption_uploads",double(compAfter.captionUploads-compBefore.captionUploads)},
            {"caption_upload_bytes",double(compAfter.captionUploadBytes-compBefore.captionUploadBytes)},
            {"rgb_uploads",double(compAfter.rgbUploads-compBefore.rgbUploads)},
            {"renderer_luid",QString::number(info.renderer.adapter->luid,16)}, {"decoder_luid",QString::number(info.decoderAdapter->luid,16)}};
        writeNew(QDir(trial).filePath("preview.json"),QJsonDocument(result).toJson());
        if(diagnostic=="pixels") require(pixelChecked==events && pixelWrong==0 && unmatched==0,"Playback pixel identity mismatch");
        qInfo().noquote()<<QJsonDocument(result).toJson(QJsonDocument::Compact); window->close(); return 0;
    } catch(const std::exception& e) { qCritical("bench_long_preview: %s",e.what()); return 1; }
}
