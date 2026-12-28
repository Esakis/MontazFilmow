#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"
#include "core/Cue.h"
#include <QGuiApplication>
#include <QElapsedTimer>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <iostream>

using namespace montaz;
using namespace montaz::exporting;
namespace {
QString str(const std::string& s) { return QString::fromStdString(s); }
std::uint64_t rtxLuid() {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    need(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "Brak fabryki DXGI");
    for (UINT n=0;;++n) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(n,&adapter)==DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{}; need(adapter && SUCCEEDED(adapter->GetDesc1(&desc)), "Blad adaptera DXGI");
        if (desc.VendorId==0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && QString::fromWCharArray(desc.Description).contains("RTX", Qt::CaseInsensitive))
            return (std::uint64_t(std::uint32_t(desc.AdapterLuid.HighPart))<<32) | desc.AdapterLuid.LowPart;
    }
    throw std::runtime_error("Brak adaptera RTX");
}
void runExternal(const QString& program, const QStringList& arguments, const QString& base) {
    QProcess process; process.setStandardOutputFile(base+"-stdout.txt", QIODevice::NewOnly); process.setStandardErrorFile(base+"-stderr.txt", QIODevice::NewOnly);
    process.start(program, arguments); need(process.waitForStarted(30000), "Nie mozna uruchomic procesu weryfikacji");
    need(process.waitForFinished(-1), "Blad procesu weryfikacji");
    need(process.exitStatus()==QProcess::NormalExit && process.exitCode()==0, "Nieudana niezalezna weryfikacja");
}
void verifyFrames(const QString& file, int frames) {
    media::VideoReader reader; auto opened=reader.open(path(file)); need(bool(opened),str(opened.error));
    for (int i=0;i<frames;++i) {
        const auto result=reader.next();
        need(result.status==media::VideoReadStatus::Frame && result.frame && result.frame->presentationPts,QStringLiteral("Brak obrazu %1: %2").arg(i).arg(str(result.error)));
        const auto& f=*result.frame;
        const double t=double(*f.presentationPts)*f.timeBase.num/f.timeBase.den;
        need(std::abs(t-double(i)/60)<=double(f.timeBase.num)/f.timeBase.den+1e-8,QStringLiteral("Bledny PTS %1").arg(i));
        const auto image=render::renderCpuFrame(f,1920,1080);
        int number=0;
        for (int bit=0;bit<11;++bit) {
            int sum=0; for(int y=-1;y<=1;++y) for(int x=-1;x<=1;++x) {
                const auto o=std::size_t((120+y)*image.stride+(36+bit*48+x)*4);
                sum+=(image.pixels[o]+image.pixels[o+1]+image.pixels[o+2])/3;
            }
            need(sum/9<70 || sum/9>180,QStringLiteral("Nieczytelny znacznik obrazu %1").arg(i));
            if(sum/9>180) number|=1<<bit;
        }
        const int expected=i%900+1;
        need(number==expected,QStringLiteral("Obraz %1: znacznik %2 zamiast %3").arg(i).arg(number).arg(expected));
        if(i%450==0 || i%450==449) std::cerr << "marker frame=" << i << " number=" << number << " pts=" << t << '\n';
    }
    const auto end=reader.next(); need(end.status==media::VideoReadStatus::EndOfStream,"Nadmiar obrazu lub blad konca");
}
void verifyAudio(const QString& file,int seconds) {
    audio::AudioReader reader; auto opened=reader.open(path(file)); need(bool(opened)&&reader.hasAudio(),"Brak audio");
    double minRms=1e9; qint64 count=0;
    for(int second=0;second<seconds;++second) {
        auto block=reader.read(qint64(second)*48000,48000);
        need(bool(block) && block.samples.size()==96000,QStringLiteral("Brak PCM w %1 s").arg(second));
        for(int chunk=0;chunk<10;++chunk) for(int channel=0;channel<2;++channel) {
            double sum=0; for(int j=0;j<4800;++j) { float v=block.samples[2*(chunk*4800+j)+channel]; need(std::isfinite(v),"Niefinitywne PCM"); sum+=double(v)*v; }
            double rms=std::sqrt(sum/4800); minRms=std::min(minRms,rms);
            need(rms>.003,QStringLiteral("Przerwa audio w %1.%2 s kanal %3 RMS %4").arg(second).arg(chunk).arg(channel).arg(rms));
        }
        for(int channel=0;channel<2;++channel) {
            int expected=(second%15<7 || (second%15==7)) ? 440 : 880;
            // Sekunda graniczna zawiera oba tony; porownujemy polowe przed i po cieciu.
            if(second%15==7) {
                need(amplitude(block.samples,4800,1600,channel,440)>.02 && amplitude(block.samples,32000,1600,channel,880)>.02,"Zly ton przy cieciu 7.5 s");
            } else {
                const double a=amplitude(block.samples,16000,1600,channel,expected);
                const double b=amplitude(block.samples,16000,1600,channel,expected==440?880:440);
                need(a>.02 && a>1.8*b,QStringLiteral("Zly ton audio w %1 s").arg(second));
            }
        }
        count+=48000;
    }
    std::cerr << "audio_samples=" << count << " min_rms_100ms=" << minRms << '\n';
}
}
int main(int argc,char** argv) {
    QGuiApplication app(argc,argv); QJsonObject record;
    try {
        const auto args=app.arguments();
        need(args.size()==5,"Uzycie: bench_long_export <inputs> <new-output-directory> <copy|gpu|cpu> <pairs>");
        const QString inputs=QFileInfo(args[1]).canonicalFilePath(), out=QFileInfo(args[2]).canonicalFilePath(), mode=args[3];
        bool ok=false; const int pairs=args[4].toInt(&ok);
        need(!inputs.isEmpty() && !out.isEmpty() && ok && pairs>=1 && pairs<=40 && (mode=="copy" || mode=="gpu" || mode=="cpu"),"Niepoprawne argumenty");
        need(QDir(out).entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System).isEmpty(),"Katalog wyniku nie jest pusty");
        const QString movie=QDir(out).filePath("output.mp4");
        const auto sa=source(QDir(inputs).filePath("1080p60-0.mp4"));
        const auto sb=source(QDir(inputs).filePath("1080p60-1.mp4"));
        core::Project project;
        for(int i=0;i<pairs;++i) { project=append(project,sa); project=append(project,sb); }
        project.profile.width=1920; project.profile.height=1080; project.profile.fpsNum=60; project.profile.fpsDen=1;
        const int seconds=15*pairs, frames=seconds*60; need(core::projectEndUs(project)==qint64(seconds)*1000000,"Niezgodny czas projektu");
        if(mode!="copy") {
            for(auto& c:project.clips) if(c.track==core::TrackKind::Video) { c.effects.grayscaleIntensity=.6; c.effects.contrast=1.1; c.effects.brightness=.05; }
            core::CaptionStyle style; style.sizeRelative=.06; style.outlineRelative=.004;
            auto cue=core::addCue(project,1000000,"T62 GPU eksport",qint64(seconds-2)*1000000,style);
            need(bool(cue.project),str(cue.error)); project=*cue.project;
        }
        RenderSettings settings; settings.mode=mode=="copy"?RenderMode::Automatic:RenderMode::FullRender;
        settings.encoder.preference=mode=="gpu"?EncoderPreference::Nvidia:EncoderPreference::Cpu;
        settings.tryD3D11Nvenc=mode=="gpu";
        const auto luid=rtxLuid(); int last=-1;
        auto result=RenderJob(project,settings).run(path(movie),[&](const fs::path& f,const RenderResult& r){ return verifyOutput(f,project.profile,r); }, {}, {}, {},
            [&](int p){ if(p/5!=last) {last=p/5; std::cerr << "progress=" << p << "%\n"; } });
        need(result.metrics.has_value(),"Brak metryk eksportu"); const auto& m=*result.metrics; const auto& g=result.videoEncoder.gpu;
        record={{"mode",mode},{"seconds",std::chrono::duration<double>(m.totalElapsed).count()}, {"attempt_seconds",std::chrono::duration<double>(m.successfulAttemptElapsed).count()},
            {"frames",double(result.videoFrames)},{"audio_samples",double(result.audioSamples)},{"bytes",double(QFileInfo(movie).size())},{"encoder",str(result.videoEncoder.name)},
            {"encoder_parameters",str(result.videoEncoder.parameters)},{"route",int(result.videoEncoder.route)},{"video_path",int(m.videoPath)},
            {"video_mode",result.plan.video.mode==ExportMode::Copy?"copy":"encode"},{"audio_mode",result.plan.audio.mode==ExportMode::Copy?"copy":"encode"},
            {"video_reason",str(result.plan.video.reason)},{"audio_reason",str(result.plan.audio.reason)}, {"fallback",str(result.fallbackReason)},
            {"gpu_luid",QString::number(g.adapterLuid,16)},{"decoded_surfaces",double(g.decodedSurfaces)},{"decoder_copies",double(g.decoderSurfaceCopies)},
            {"composite_frames",double(g.compositeFrames)},{"surface_writes",double(g.encoderSurfaceWrites)},{"surface_copies",double(g.encoderSurfaceCopies)},
            {"hardware_frames",double(g.hardwareFrames)},{"readbacks",double(g.fullReadbacks)},{"rgb_uploads",double(g.rgbUploads)},
            {"caption_uploads",double(g.captionUploads)},{"caption_upload_bytes",double(g.captionUploadBytes)},
            {"video_copied_packets",double(result.videoCopiedPackets)},{"audio_copied_packets",double(result.audioCopiedPackets)},
            {"video_encoder_calls",double(result.videoEncoderCalls)},{"audio_encoder_calls",double(result.audioEncoderCalls)},
            {"copy_retries",double(m.copyRetries)},{"ffmpeg_version",str(m.ffmpegVersion)},{"qt_version",str(m.qtVersion)},
            {"width",1920},{"height",1080},{"fps",60},{"duration",seconds},{"pairs",pairs},{"proxy",false},{"status","committed"}};
        save(QDir(out).filePath("committed.json"),QJsonDocument(record).toJson(QJsonDocument::Indented));
        need(result.videoFrames==frames && result.audioSamples==qint64(seconds)*48000,"Bledna dlugosc eksportu");
        need(result.fallbackReason.empty(),"Nieoczekiwany fallback");
        if(mode=="copy") need(m.videoPath==diagnostics::ExportVideoPath::PacketCopy && result.videoCopiedPackets==std::uint64_t(frames),"Brak kopiowania obrazu");
        if(mode=="cpu") need(m.videoPath==diagnostics::ExportVideoPath::FullCpu && result.videoEncoder.name=="libx264","Niewlasciwy koder CPU");
        if(mode=="gpu") need(m.videoPath==diagnostics::ExportVideoPath::FullD3D11Nvenc && result.videoEncoder.route==VideoEncodeRoute::D3D11Nvenc && result.videoEncoder.name=="h264_nvenc" && g.adapterLuid==luid && g.hardwareFrames==std::uint64_t(frames) && g.compositeFrames==std::uint64_t(frames) && g.fullReadbacks==0 && result.videoEncoder.fallbackReason.empty(),"Niewlasciwa trasa GPU");
        runExternal(QString::fromUtf8(FFMPEG_PATH),{"-hide_banner","-v","error","-xerror","-nostdin","-i",movie,"-map","0:v:0","-map","0:a:0","-f","null","-"},QDir(out).filePath("decode"));
        runExternal(QString::fromUtf8(FFPROBE_PATH),{"-v","error","-count_frames","-show_streams","-show_format","-of","json",movie},QDir(out).filePath("ffprobe"));
        verifyFrames(movie,frames); verifyAudio(movie,seconds);
        record.insert("status","ok"); record.insert("frames_checked",frames); record.insert("audio_samples_checked",double(qint64(seconds)*48000));
        save(QDir(out).filePath("result.json"),QJsonDocument(record).toJson(QJsonDocument::Indented));
        return 0;
    } catch(const std::exception& e) { std::cerr << "ERROR: " << e.what() << '\n'; return 1; }
}
