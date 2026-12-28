#include "ExportTestSupport.h"
#include "core/Cue.h"
#include "export/VerifyOutput.h"
#include <QGuiApplication>
#include <cstdio>
#include <thread>
#include <chrono>
#include <dxgi1_2.h>
#include <wrl/client.h>
using namespace montaz;
using namespace montaz::exporting;
using Microsoft::WRL::ComPtr;
namespace {
std::optional<std::uint64_t> rtxLuid() {
    ComPtr<IDXGIFactory1> factory; if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    for(UINT i=0;;++i) { ComPtr<IDXGIAdapter1> a; if(factory->EnumAdapters1(i,&a)==DXGI_ERROR_NOT_FOUND) break; if(!a) return {};
        DXGI_ADAPTER_DESC1 d{}; if(FAILED(a->GetDesc1(&d))) return {};
        if(d.VendorId==0x10de && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && QString::fromWCharArray(d.Description).contains("RTX",Qt::CaseInsensitive))
            return (std::uint64_t(std::uint32_t(d.AdapterLuid.HighPart))<<32)|d.AdapterLuid.LowPart;
    } return {};
}
}
class GpuExportTest : public QObject {
    Q_OBJECT
private slots:
    void shortRoutes();
    void cancelGpu();
    void autoDecisions();
    void autoFullT32_data();
    void autoFullT32();
};
void GpuExportTest::shortRoutes() {
    if(qEnvironmentVariableIntValue("MONTAZ_TEST_RTX")!=1) QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    const auto luid=rtxLuid(); QVERIFY2(luid.has_value(),"Nie znaleziono RTX DXGI");
    try {
        core::Project p; p=append(p,source(fixture("A.mp4")));
        for(auto& c:p.clips) if(c.track==core::TrackKind::Video) { c.effects.grayscaleIntensity=.6; c.effects.contrast=1.1; c.effects.brightness=.05; }
        core::CaptionStyle style; style.sizeRelative=.12; style.outlineRelative=.006;
        auto added=core::addCue(p,1000000,"T62 GPU",2000000,style); need(bool(added.project),QString::fromStdString(added.error)); p=*added.project;
        const QString dir=QDir(QStringLiteral(GPU_EXPORT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
        QStringList outputs;
        for(int mode=0;mode<3;++mode) {
            RenderSettings settings; settings.mode=RenderMode::FullRender;
            settings.encoder.preference=mode==0?EncoderPreference::Cpu:EncoderPreference::Nvidia;
            settings.tryD3D11Nvenc=mode==2;
            const QString out=QDir(dir).filePath(QStringLiteral("route-%1.mp4").arg(mode));
            RenderJob job(p,settings); std::stop_source stop;
            std::jthread watchdog([&](std::stop_token token){
                if(mode!=2) return;
                for(int i=0;i<600 && !token.stop_requested();++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if(!token.stop_requested()) { std::fprintf(stderr,"WATCHDOG: anulowanie trasy GPU po 60 s\n"); std::fflush(stderr); stop.request_stop(); }
            });
            std::fprintf(stderr,"STAGE route=%d start\n",mode); std::fflush(stderr);
            auto r=job.run(path(out),[&](const fs::path& file,const RenderResult& expected){return verifyOutput(file,p.profile,expected);},
                {},{},stop.get_token(),[&](int progress){ std::fprintf(stderr,"STAGE route=%d progress=%d\n",mode,progress); std::fflush(stderr); },{},
                [&](const EncoderReport& info){std::fprintf(stderr,"STAGE route=%d encoder=%s actual=%d\n",mode,info.name.c_str(),int(info.route)); std::fflush(stderr);});
            watchdog.request_stop();
            QCOMPARE(r.videoFrames,qint64(150)); QCOMPARE(r.audioSamples,qint64(240000));
            QCOMPARE(r.videoEncoder.encodedFrames,std::uint64_t(150));
            QVERIFY2(r.fallbackReason.empty(),r.fallbackReason.c_str()); QVERIFY2(r.videoEncoder.fallbackReason.empty(),r.videoEncoder.fallbackReason.c_str());
            const auto route=mode==0?VideoEncodeRoute::Cpu:mode==1?VideoEncodeRoute::NvencRam:VideoEncodeRoute::D3D11Nvenc;
            QVERIFY(r.videoEncoder.route==route);
            QCOMPARE(QString::fromStdString(r.videoEncoder.name), mode==0?QStringLiteral("libx264"):QStringLiteral("h264_nvenc"));
            if(mode==2) {
                QCOMPARE(r.videoEncoder.gpu.adapterLuid,*luid);
                QCOMPARE(r.videoEncoder.gpu.hardwareFrames,std::uint64_t(150));
                QCOMPARE(r.videoEncoder.gpu.compositeFrames,std::uint64_t(150));
                QCOMPARE(r.videoEncoder.gpu.fullReadbacks,std::uint64_t(0));
            }
            qInfo() << "route" << mode << "encoder" << QString::fromStdString(r.videoEncoder.name)
                << "LUID" << Qt::hex << r.videoEncoder.gpu.adapterLuid << Qt::dec
                << "decoded" << r.videoEncoder.gpu.decodedSurfaces << "decoderCopies" << r.videoEncoder.gpu.decoderSurfaceCopies << "composite" << r.videoEncoder.gpu.compositeFrames
                << "writes" << r.videoEncoder.gpu.encoderSurfaceWrites << "copies" << r.videoEncoder.gpu.encoderSurfaceCopies
                << "hw" << r.videoEncoder.gpu.hardwareFrames << "readback" << r.videoEncoder.gpu.fullReadbacks
                << "rgbUpload" << r.videoEncoder.gpu.rgbUploads << "captionUpload" << r.videoEncoder.gpu.captionUploads;
            independent(out,QDir(dir).filePath(QStringLiteral("verify-%1").arg(mode)),150,240000);
            outputs << out;
        }
        for(qint64 us : {500000LL,1500000LL,3500000LL}) {
            std::vector<render::CpuFrame> images;
            for(const auto& file:outputs) { media::VideoReader reader; auto opened=reader.open(path(file)); need(bool(opened),QString::fromStdString(opened.error)); auto result=reader.seek(us); need(bool(result.frame),QString::fromStdString(result.error)); images.push_back(render::renderCpuFrame(*result.frame,320,180)); }
            int referenceWhite=0; qint64 diff[2]{}; int count=0;
            for(int y=4;y<176;y+=4) for(int x=4;x<316;x+=4) {
                const int pos=y*images[0].stride+x*4; auto* ref=images[0].pixels.data()+pos;
                if(ref[0]>210 && ref[1]>210 && ref[2]>210) ++referenceWhite;
                for(int k=1;k<3;++k) for(int ch=0;ch<3;++ch) diff[k-1]+=std::abs(int(ref[ch])-int(images[k].pixels[pos+ch]));
                ++count;
            }
            for(auto d:diff) QVERIFY2(double(d)/(count*3)<12.0,"Srednia roznica RGB wzgledem CPU przekroczyla 12/255");
            if(us==1500000) QVERIFY2(referenceWhite>2,"Brak bialych probek aktywnego napisu w CPU");
            qInfo() << "czas" << us << "probki" << count << "bialy napis CPU" << referenceWhite << "MAE NVENC RAM/GPU" << double(diff[0])/(count*3) << double(diff[1])/(count*3);
        }
        RenderSettings invalid; invalid.mode=RenderMode::FullRender; invalid.encoder.preference=EncoderPreference::Cpu; invalid.tryD3D11Nvenc=true;
        const auto bad=path(QDir(dir).filePath("invalid.mp4")); bool threw=false;
        try { (void)RenderJob(p,invalid).run(bad,[&](const fs::path& file,const RenderResult& r){return verifyOutput(file,p.profile,r);}); }
        catch(const std::exception& e) { threw=true; qInfo() << "Odrzucono niezgodne zadanie:" << e.what(); }
        QVERIFY(threw); QVERIFY(!fs::exists(bad));
        for(bool gpu : {false,true}) {
            RenderSettings disabled; disabled.mode=RenderMode::FullRender;
            disabled.encoder.preference=EncoderPreference::Nvidia; disabled.encoder.allowNvenc=false;
            disabled.tryD3D11Nvenc=gpu;
            const auto dest=path(QDir(dir).filePath(gpu ? "disabled-gpu.mp4" : "disabled-ram.mp4"));
            bool rejected=false;
            try { (void)RenderJob(p,disabled).run(dest,[&](const fs::path& file,const RenderResult& r){return verifyOutput(file,p.profile,r);}); }
            catch(const std::exception& e) { rejected=true; qInfo() << "Odmowa NVENC" << (gpu ? "GPU" : "RAM") << e.what(); }
            QVERIFY(rejected); QVERIFY(!fs::exists(dest));
        }
        qInfo() << "Dowody:" << dir;
    } catch(const std::exception& e) { QFAIL(e.what()); }
}
void GpuExportTest::cancelGpu() {
    if(qEnvironmentVariableIntValue("MONTAZ_TEST_RTX")!=1) QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    try {
        core::Project p; p=append(p,source(fixture("A.mp4")));
        for(auto& c:p.clips) if(c.track==core::TrackKind::Video) c.effects.grayscaleIntensity=.6;
        auto added=core::addCue(p,0,"Anulowanie",4000000); need(bool(added.project),QString::fromStdString(added.error)); p=*added.project;
        const QString dir=QDir(QStringLiteral(GPU_EXPORT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
        const auto dest=path(QDir(dir).filePath("cancelled.mp4")); RenderSettings settings;
        settings.mode=RenderMode::FullRender; settings.encoder.preference=EncoderPreference::Nvidia; settings.tryD3D11Nvenc=true;
        std::stop_source stop; bool reached=false, failed=false; QString reason;
        try { (void)RenderJob(p,settings).run(dest,[&](const fs::path& f,const RenderResult& r){return verifyOutput(f,p.profile,r);}, {}, {}, stop.get_token(),
            [&](int progress){if(progress>=5){reached=true; stop.request_stop();}}); }
        catch(const std::exception& e){failed=true;reason=QString::fromUtf8(e.what());}
        QVERIFY(reached); QVERIFY2(failed,qPrintable(reason)); QVERIFY(!fs::exists(dest));
        const auto partials=QDir(dir).entryList({QStringLiteral("*.partial.mp4")},QDir::Files|QDir::Hidden);
        QVERIFY2(partials.isEmpty(),qPrintable(partials.join(',')));
        qInfo() << "Anulowanie GPU po >=5%:" << reason << "brak wyniku i partial";
    } catch(const std::exception& e) {QFAIL(e.what());}
}

namespace {
core::Project measuredProject(const QString& first,const QString& second, int width=1920, int height=1080, int fps=60) {
    core::Project p; p=append(p,source(first)); p=append(p,source(second));
    p.profile.width=width; p.profile.height=height; p.profile.fpsNum=fps; p.profile.fpsDen=1;
    for(auto& c:p.clips) if(c.track==core::TrackKind::Video) {c.effects.grayscaleIntensity=.6; c.effects.contrast=1.1; c.effects.brightness=.05;}
    core::CaptionStyle style; style.sizeRelative=.06; style.outlineRelative=.004;
    auto cue=core::addCue(p,1000000,"T62 GPU eksport",13000000,style);
    need(bool(cue.project),QString::fromStdString(cue.error)); return *cue.project;
}
}
void GpuExportTest::autoDecisions() {
    if(qEnvironmentVariableIntValue("MONTAZ_TEST_RTX")!=1) QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    try {
        const QString dir=QDir(QStringLiteral(GPU_EXPORT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
        const QString standard=QDir(dir).filePath("standard.mp4");
        process(QStringLiteral(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i","color=c=red:s=1920x1080:r=60:d=1",
            "-f","lavfi","-i","sine=frequency=440:sample_rate=48000:duration=1","-c:v","libx264","-preset","ultrafast","-g","60","-bf","3","-pix_fmt","yuv420p",
            "-color_range","tv","-color_primaries","bt709","-color_trc","bt709","-colorspace","bt709","-c:a","aac","-ac","2",standard},QDir(dir).filePath("standard-ffmpeg.txt"));
        auto base=measuredProject(standard,standard); base.cues[0].endUs=1900000;
        for(int variant=0;variant<9;++variant) {
            auto p=base; RenderSettings settings; settings.mode=RenderMode::Automatic; settings.encoder.preference=EncoderPreference::Auto;
            if(variant==1) {p.profile.width=1280;p.profile.height=720;}
            if(variant==2) for(auto& c:p.clips) if(c.track==core::TrackKind::Video) c.effects={};
            if(variant==3) {auto it=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==core::TrackKind::Video;}); it->effects.bypass=true;}
            if(variant==4) settings.captions=CaptionMode::Omit;
            if(variant==5) for(auto& c:p.clips) if(c.startUs>0) c.startUs+=100000;
            if(variant==6) for(auto& c:p.clips) { if(c.startUs==0) c.rateNum=2; else c.startUs=500000; }
            if(variant==7) settings.encoder.allowNvenc=false;
            if(variant==8) {settings.mode=RenderMode::FullRender;}
            const auto dest=path(QDir(dir).filePath(QStringLiteral("decision-%1.mp4").arg(variant)));
            std::stop_source stop; std::optional<EncoderReport> report; bool failed=false;
            try { (void)RenderJob(p,settings).run(dest,[](const fs::path&,const RenderResult&){return false;}, {},{},stop.get_token(),{}, {},
                [&](const EncoderReport& info){report=info; stop.request_stop();}); }
            catch(const std::exception& e) {failed=true; if(!report) qInfo() << "Granica blad przed koderem" << variant << e.what();}
            QVERIFY2(report.has_value(),qPrintable(QString("Brak raportu kodera dla wariantu %1").arg(variant)));
            QVERIFY(failed); QVERIFY(stop.stop_requested()); QVERIFY(!fs::exists(dest));
            const auto expected=variant==0?VideoEncodeRoute::D3D11Nvenc:variant==7?VideoEncodeRoute::Cpu:VideoEncodeRoute::NvencRam;
            QVERIFY2(report->route==expected,qPrintable(QString("Auto wariant %1 trasa %2 oczekiwano %3").arg(variant).arg(int(report->route)).arg(int(expected))));
            if(variant==7) QVERIFY(!report->fallbackReason.empty());
            qInfo() << "Auto granica" << variant << "trasa" << int(report->route) << "fallback" << QString::fromStdString(report->fallbackReason);
        }
        // Metadata permit the measured route, but the actual source is full-range, so
        // the first attempt must be rolled back and Auto must retry via NVENC/RAM.
        const QString synthetic=QDir(dir).filePath("full-range.mp4");
        process(QStringLiteral(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i","color=c=red:s=1920x1080:r=60:d=1",
            "-f","lavfi","-i","sine=frequency=440:sample_rate=48000:duration=1","-c:v","libx264","-preset","ultrafast","-pix_fmt","yuv420p",
            "-color_range","pc","-color_primaries","bt709","-color_trc","bt709","-colorspace","bt709","-c:a","aac","-ac","2",synthetic},QDir(dir).filePath("full-range-ffmpeg.txt"));
        auto unsupported=measuredProject(synthetic,synthetic);
        unsupported.cues[0].endUs=1900000;
        RenderSettings settings; settings.mode=RenderMode::Automatic; settings.encoder.preference=EncoderPreference::Auto;
        std::stop_source stop; std::vector<EncoderReport> reports; const auto dest=path(QDir(dir).filePath("fallback.mp4"));
        try { (void)RenderJob(unsupported,settings).run(dest,[](const fs::path&,const RenderResult&){return false;}, {},{},stop.get_token(),{}, {},
            [&](const EncoderReport& info){reports.push_back(info); if(reports.size()>=2) stop.request_stop();}); }
        catch(const std::exception&) {}
        QCOMPARE(reports.size(),std::size_t(2)); QVERIFY(reports[0].route==VideoEncodeRoute::D3D11Nvenc);
        QVERIFY(reports[1].route==VideoEncodeRoute::NvencRam); QVERIFY(!reports[1].fallbackReason.empty()); QVERIFY(!fs::exists(dest));
        qInfo() << "Auto full-range GPU->NVENC RAM:" << QString::fromStdString(reports[1].fallbackReason);
    } catch(const std::exception& e){QFAIL(e.what());}
}
void GpuExportTest::autoFullT32_data() {
    QTest::addColumn<QString>("size");
    QTest::newRow("1080p60") << QStringLiteral("1080p60");
    QTest::newRow("4k30") << QStringLiteral("4k30");
}
void GpuExportTest::autoFullT32() {
    if(qEnvironmentVariableIntValue("MONTAZ_TEST_RTX")!=1) QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    QFETCH(QString,size);
    try {
        const bool hd=size=="1080p60"; const int fps=hd?60:30, frames=15*fps;
        const QString root=hd?QStringLiteral(GPU_EXPORT_BENCH_1080):QStringLiteral(GPU_EXPORT_BENCH_4K);
        const auto p=measuredProject(QDir(root).filePath(size+"-0.mp4"),QDir(root).filePath(size+"-1.mp4"),hd?1920:3840,hd?1080:2160,fps);
        const auto luid=rtxLuid(); QVERIFY(luid.has_value());
        const QString dir=QDir(QStringLiteral(GPU_EXPORT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
        const QString output=QDir(dir).filePath("auto.mp4"); RenderSettings settings; settings.mode=RenderMode::Automatic; settings.encoder.preference=EncoderPreference::Auto;
        const auto r=RenderJob(p,settings).run(path(output),[&](const fs::path& file,const RenderResult& expected){return verifyOutput(file,p.profile,expected);});
        QVERIFY(r.plan.video.mode==ExportMode::Encode && r.plan.audio.mode==ExportMode::Encode);
        QVERIFY(r.videoEncoder.route==VideoEncodeRoute::D3D11Nvenc); QCOMPARE(r.videoEncoder.gpu.adapterLuid,*luid);
        QCOMPARE(r.videoFrames,qint64(frames)); QCOMPARE(r.audioSamples,qint64(720000));
        QCOMPARE(r.videoEncoder.gpu.hardwareFrames,std::uint64_t(frames)); QCOMPARE(r.videoEncoder.gpu.fullReadbacks,std::uint64_t(0));
        QVERIFY2(r.fallbackReason.empty(),r.fallbackReason.c_str()); QVERIFY2(r.videoEncoder.fallbackReason.empty(),r.videoEncoder.fallbackReason.c_str());
        independent(output,QDir(dir).filePath("auto-verify"),frames,720000);
        audio::AudioReader ar; auto opened=ar.open(path(output)); need(bool(opened) && ar.hasAudio(),QStringLiteral("Brak audio"));
        const auto pcm=ar.read(0,720000); need(bool(pcm) && pcm.samples.size()==1440000,QStringLiteral("Niepelne PCM"));
        for(int ch=0;ch<2;++ch) for(int start : {358400,360000}) {
            const bool before=start<360000; const auto a=amplitude(pcm.samples,start,1600,ch,before?440:880);
            const auto b=amplitude(pcm.samples,start,1600,ch,before?880:440);
            QVERIFY(a>.02 && a>1.8*b);
        }
        const QString reference=QDir(root).filePath(hd?"T62-1080-20261227-a/cpu-1.mp4":"T62-4k-20261227-a/cpu-1.mp4");
        media::VideoReader a,b; auto aOpen=a.open(path(reference)); auto bOpen=b.open(path(output)); QVERIFY(bool(aOpen) && bool(bOpen));
        for(int i : {fps-1,fps,fps+1,frames/2-1,frames/2,14*fps-1,14*fps}) {
            auto x=a.seekByIndex(i), y=b.seekByIndex(i); QVERIFY(x.frame && y.frame); QCOMPARE(x.frame->presentationUs,y.frame->presentationUs);
            auto cx=render::renderCpuFrame(*x.frame,640,360), cy=render::renderCpuFrame(*y.frame,640,360); qint64 sum=0;int n=0;
            for(int py=4;py<356;py+=8) for(int px=4;px<636;px+=8) for(int ch=0;ch<3;++ch) {const auto o=py*cx.stride+px*4+ch;sum+=std::abs(int(cx.pixels[o])-int(cy.pixels[o]));++n;}
            QVERIFY(double(sum)/n<12.); qInfo() << "Auto T32 frame" << i << "sredni blad RGB" << double(sum)/n;
        }
        QVERIFY(r.metrics.has_value()); qInfo() << "Auto T32 GPU LUID" << Qt::hex << *luid << Qt::dec
            << "ms" << std::chrono::duration_cast<std::chrono::milliseconds>(r.metrics->totalElapsed).count()
            << "odczyty" << r.videoEncoder.gpu.fullReadbacks << "kopie dekodera" << r.videoEncoder.gpu.decoderSurfaceCopies
            << "zapisy NV12" << r.videoEncoder.gpu.encoderSurfaceWrites << "napisy" << r.videoEncoder.gpu.captionUploads << "dowod" << dir;
    } catch(const std::exception& e){QFAIL(e.what());}
}
QTEST_MAIN(GpuExportTest)
#include "tst_gpu_export.moc"
