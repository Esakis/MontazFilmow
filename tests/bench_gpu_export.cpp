#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"
#include "core/Cue.h"
#include "core/Evaluate.h"
#include "render/CaptionRaster.h"
#include <QGuiApplication>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <QCoreApplication>
#include <QJsonObject>
#include <iostream>

using namespace montaz;
using namespace montaz::exporting;

namespace {
QString string(const std::string& value) { return QString::fromStdString(value); }
QString pathName(const fs::path& value) { return QString::fromStdWString(value.wstring()); }
QString modeName(ExportMode value) { return value == ExportMode::Copy ? "copy" : "encode"; }
void jsonFile(const QString& file, const QJsonObject& object)
{
    save(file, QJsonDocument(object).toJson(QJsonDocument::Indented));
}
void checkNumbers(const QString& file, int frames, int width, int height, int fps)
{
    media::VideoReader reader;
    auto opened = reader.open(path(file));
    need(bool(opened), string(opened.error));
    int i = 0;
    for (;;) {
        const auto result = reader.next();
        if (result.status == media::VideoReadStatus::EndOfStream) break;
        need(result.status == media::VideoReadStatus::Frame && result.frame && result.frame->presentationPts,
             QStringLiteral("Błąd dekodowania obrazu: ") + string(result.error));
        need(i < frames, QStringLiteral("Nadmiar obrazów"));
        const auto& frame = *result.frame;
        const double t = double(*frame.presentationPts) * frame.timeBase.num / frame.timeBase.den;
        need(std::abs(t - double(i) / fps) <= double(frame.timeBase.num) / frame.timeBase.den + 1e-8,
             QStringLiteral("Nieprawidłowy PTS obrazu"));
        const auto image = render::renderCpuFrame(frame, width, height);
        int number = 0;
        for (int bit = 0; bit < 11; ++bit) {
            int sum = 0;
            for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                const auto o = std::size_t((120 + y) * image.stride + (36 + bit * 48 + x) * 4);
                sum += (image.pixels[o] + image.pixels[o+1] + image.pixels[o+2]) / 3;
            }
            need(sum / 9 < 70 || sum / 9 > 180, QStringLiteral("Nieczytelny numer obrazu"));
            if (sum / 9 > 180) number |= 1 << bit;
        }
        need(number == i + 1, QStringLiteral("Nieprawidłowy numer obrazu %1: %2").arg(i).arg(number));
        ++i;
    }
    need(i == frames, QStringLiteral("Nieprawidłowa liczba obrazów"));
}
void compareVisual(const QString& reference, const QString& file, const core::Project& project, int fps)
{
    media::VideoReader cpu, candidate;
    auto ca=cpu.open(path(reference)); auto cb=candidate.open(path(file));
    need(bool(ca) && bool(cb),QStringLiteral("Nie mozna otworzyc wyjsc do porownania"));
    core::ProjectEvaluator evaluator(project);
    qint64 sum=0, channels=0, captionMatched=0, captionPixels=0;
    int flatMax=0, flatSamples=0;
    for(int frame : {fps-1,fps,fps+1,7*fps,14*fps-1,14*fps}) {
        auto a=cpu.seekByIndex(frame); auto b=candidate.seekByIndex(frame);
        need(a.frame && b.frame,QStringLiteral("Brak probki wyjscia"));
        const auto x=render::renderCpuFrame(*a.frame,640,360), y=render::renderCpuFrame(*b.frame,640,360);
        const auto plan=evaluator.evaluateFrame(frame); need(bool(plan),QStringLiteral("Brak planu probki"));
        const auto ink=render::rasterizeCaptions(QSize(640,360),plan->captions);
        for(int py=2;py<358;py+=2) for(int px=2;px<638;px+=2) {
            const int pos=py*x.stride+px*4;
            const auto* ref=x.pixels.data()+pos; const auto* got=y.pixels.data()+pos;
            for(int ch=0;ch<3;++ch) { sum+=std::abs(int(ref[ch])-int(got[ch])); ++channels; }
            bool flat=true;
            for(int dy=-1;dy<=1;++dy) for(int dx=-1;dx<=1;++dx) for(int ch=0;ch<3;++ch)
                flat &= std::abs(int(x.pixels[(py+dy)*x.stride+(px+dx)*4+ch])-int(ref[ch]))<=3;
            if(flat && px%8==2 && py%8==2) {
                for(int ch=0;ch<3;++ch) flatMax=std::max(flatMax,std::abs(int(ref[ch])-int(got[ch])));
                ++flatSamples;
            }
            if(!ink.isNull() && qAlpha(ink.pixel(px,py))>240 && ref[0]>180 && ref[1]>180 && ref[2]>180) {
                ++captionPixels;
                if(std::abs(int(ref[0])-int(got[0]))<60 && std::abs(int(ref[1])-int(got[1]))<60 && std::abs(int(ref[2])-int(got[2]))<60) ++captionMatched;
            }
        }
        qInfo("Klatka graniczna %d PTS CPU/GPU zgodne=%d aktywnych napisow=%llu",frame, a.frame->presentationUs==b.frame->presentationUs, static_cast<unsigned long long>(plan->captions.size()));
        need(a.frame->presentationUs==b.frame->presentationUs,QStringLiteral("Rozny PTS probki"));
    }
    const double mean=channels ? double(sum)/channels : 999.;
    qInfo("Porownanie %s meanRGB=%.4f flatMax=%d flatSamples=%d captionPixels=%lld matched=%lld",qPrintable(file),mean,flatMax,flatSamples,static_cast<long long>(captionPixels),static_cast<long long>(captionMatched));
    need(channels>0 && mean<12.,QStringLiteral("Roznica kolorow wzgledem CPU"));
    need(flatSamples>100 && flatMax<80,QStringLiteral("Roznica plaskich pol wzgledem CPU"));
    need(captionPixels>10 && captionMatched*100>=captionPixels*80,QStringLiteral("Niezgodny widoczny napis"));
}
void checkAudio(const QString& file)
{
    audio::AudioReader reader;
    const auto opened = reader.open(path(file));
    need(bool(opened) && reader.hasAudio(), QStringLiteral("Brak audio"));
    constexpr int samples = 15 * 48000;
    const auto data = reader.read(0, samples);
    need(bool(data) && data.samples.size() == samples * 2, QStringLiteral("Niepełne audio"));
    for (float v : data.samples) need(std::isfinite(v), QStringLiteral("Niepoprawna próbka audio"));
    for (int channel = 0; channel < 2; ++channel) for (int start : {480, 358400, 360000, 717920}) {
        const bool first = start < 360000;
        const auto expected = amplitude(data.samples, start, 1600, channel, first ? 440 : 880);
        const auto other = amplitude(data.samples, start, 1600, channel, first ? 880 : 440);
        need(expected > 0.02 && expected > 1.8 * other, QStringLiteral("Niepoprawna zawartość audio"));
    }
}
}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    try {
        const auto args = app.arguments();
        need(args.size() == 4, QStringLiteral("Użycie: bench_export <run> <1080p60|4k30> <trial>"));
        const QString run = QFileInfo(args[1]).canonicalFilePath();
        const QString trial = QFileInfo(args[3]).canonicalFilePath();
        need(!run.isEmpty() && !trial.isEmpty() && QFileInfo(args[1]).isDir() && QFileInfo(args[3]).isDir()
             && QFileInfo(trial).dir().canonicalPath() == run && !QFileInfo(args[3]).isSymLink(),
             QStringLiteral("Trial musi być istniejącym katalogiem bezpośrednio w run"));
        const QString size = args[2];
        need(size == "1080p60" || size == "4k30", QStringLiteral("Nieznany profil"));
        const int width = size == "1080p60" ? 1920 : 3840;
        const int height = size == "1080p60" ? 1080 : 2160;
        const int fps = size == "1080p60" ? 60 : 30;
        const int frames = fps * 15;
        core::Project project;
        for (int i = 0; i < 2; ++i) {
            const QString input = QDir(run).filePath(size + "-" + QString::number(i) + ".mp4");
            need(QFileInfo(input).isFile(), QStringLiteral("Brak wejścia: ") + input);
            project = append(project, source(input));
        }
        project.profile.width = width; project.profile.height = height;
        project.profile.fpsNum = fps; project.profile.fpsDen = 1;
        need(core::projectEndUs(project) == 15000000, QStringLiteral("Projekt nie ma 15 sekund"));
        for(auto& clip:project.clips) if(clip.track==core::TrackKind::Video) {
            clip.effects.grayscaleIntensity=.6; clip.effects.contrast=1.1; clip.effects.brightness=.05;
        }
        core::CaptionStyle style; style.sizeRelative=.06; style.outlineRelative=.004;
        auto caption=core::addCue(project,1000000,"T62 GPU eksport",13000000,style);
        need(bool(caption.project), QString::fromStdString(caption.error)); project=*caption.project;
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIFactory1> factory; need(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))),"DXGI factory failed");
        std::optional<std::uint64_t> rtxLuid;
        for(UINT n=0;;++n) { ComPtr<IDXGIAdapter1> adapter; if(factory->EnumAdapters1(n,&adapter)==DXGI_ERROR_NOT_FOUND) break;
            need(bool(adapter),"DXGI adapter missing"); DXGI_ADAPTER_DESC1 desc{}; need(SUCCEEDED(adapter->GetDesc1(&desc)),"DXGI desc failed");
            if(desc.VendorId==0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && QString::fromWCharArray(desc.Description).contains("RTX",Qt::CaseInsensitive)) {
                rtxLuid=(std::uint64_t(std::uint32_t(desc.AdapterLuid.HighPart))<<32)|desc.AdapterLuid.LowPart; break;
            }
        }
        need(rtxLuid.has_value(),"RTX not found");
        QString reference;
        bool failed = false;
        for (const QString mode : {QStringLiteral("cpu"), QStringLiteral("nvenc_ram"), QStringLiteral("d3d11_nvenc")}) {
            for (int index = 0; index < 4; ++index) {
                const QString name = mode + (index == 0 ? "-warmup" : "-" + QString::number(index));
                const QString base = QDir(trial).filePath(name);
                const QString output = base + ".mp4";
                QJsonObject record{{"mode", mode}, {"trial", index}, {"warmup", index == 0},
                    {"profile", size}, {"width", width}, {"height", height}, {"fps_profile", fps},
                    {"output", output}, {"status", "started"}};
                try {
                    need(!QFileInfo::exists(base + ".json") && !QFileInfo::exists(output), QStringLiteral("Wynik już istnieje"));
                    RenderSettings settings;
                    settings.mode = RenderMode::FullRender;
                    settings.encoder.preference = mode == "cpu" ? EncoderPreference::Cpu : EncoderPreference::Nvidia;
                    settings.tryD3D11Nvenc = mode == "d3d11_nvenc";
                    RenderJob job(project, settings);
                    const auto result = job.run(path(output), [&](const fs::path& partial, const RenderResult& expected) {
                        return verifyOutput(partial, project.profile, expected);
                    });
                    need(result.metrics.has_value(), QStringLiteral("Brak metryk po commit"));
                    const auto& m = *result.metrics;
                    const double seconds = std::chrono::duration<double>(m.totalElapsed).count();
                    need(seconds > 0, QStringLiteral("Nieprawidłowy czas pomiaru"));
                    record.insert("status", "committed");
                    record.insert("seconds", seconds);
                    record.insert("successful_attempt_seconds", std::chrono::duration<double>(m.successfulAttemptElapsed).count());
                    record.insert("frames", double(result.videoFrames));
                    record.insert("audio_samples", double(result.audioSamples));
                    record.insert("fps", double(result.videoFrames) / seconds);
                    record.insert("bytes", double(QFileInfo(output).size()));
                    record.insert("video_decision", modeName(result.plan.video.mode));
                    record.insert("video_reason", string(result.plan.video.reason));
                    record.insert("audio_decision", modeName(result.plan.audio.mode));
                    record.insert("audio_reason", string(result.plan.audio.reason));
                    record.insert("fallback_reason", string(result.fallbackReason));
                    record.insert("encoder", string(result.videoEncoder.name));
                    record.insert("encoder_parameters", string(result.videoEncoder.parameters));
                    const auto& g=result.videoEncoder.gpu;
                    record.insert("route", int(result.videoEncoder.route));
                    record.insert("gpu_luid", QString::number(g.adapterLuid,16));
                    record.insert("decoded_surfaces", double(g.decodedSurfaces));
                    record.insert("decoder_surface_copies", double(g.decoderSurfaceCopies));
                    record.insert("composite_frames", double(g.compositeFrames));
                    record.insert("encoder_surface_writes", double(g.encoderSurfaceWrites));
                    record.insert("encoder_surface_copies", double(g.encoderSurfaceCopies));
                    record.insert("hardware_frames", double(g.hardwareFrames));
                    record.insert("full_readbacks", double(g.fullReadbacks));
                    record.insert("rgb_uploads", double(g.rgbUploads));
                    record.insert("caption_uploads", double(g.captionUploads));
                    record.insert("caption_upload_bytes", double(g.captionUploadBytes));
                    record.insert("encoder_fallback_reason", string(result.videoEncoder.fallbackReason));
                    record.insert("encoder_frames", double(result.videoEncoder.encodedFrames));
                    record.insert("video_encoder_calls", double(result.videoEncoderCalls));
                    record.insert("audio_encoder_calls", double(result.audioEncoderCalls));
                    record.insert("video_copied_packets", double(result.videoCopiedPackets));
                    record.insert("audio_copied_packets", double(result.audioCopiedPackets));
                    record.insert("successful_video_encoder_calls", double(m.successfulAttempt.videoEncoderCalls));
                    record.insert("successful_audio_encoder_calls", double(m.successfulAttempt.audioEncoderCalls));
                    record.insert("successful_video_copied_packets", double(m.successfulAttempt.videoCopiedPackets));
                    record.insert("successful_audio_copied_packets", double(m.successfulAttempt.audioCopiedPackets));
                    record.insert("copy_retries", double(m.copyRetries));
                    record.insert("ffmpeg_version", string(m.ffmpegVersion));
                    record.insert("qt_version", string(m.qtVersion));
                    const auto expectedPath = mode == "cpu" ? diagnostics::ExportVideoPath::FullCpu
                        : mode == "nvenc_ram" ? diagnostics::ExportVideoPath::FullNvenc
                        : diagnostics::ExportVideoPath::FullD3D11Nvenc;
                    need(m.videoPath == expectedPath, QStringLiteral("Metryka trasy niezgodna z zadana trasa"));
                    const char* pathName = m.videoPath == diagnostics::ExportVideoPath::PacketCopy ? "packet_copy"
                        : m.videoPath == diagnostics::ExportVideoPath::FullNvenc ? "nvenc_ram"
                        : m.videoPath == diagnostics::ExportVideoPath::FullD3D11Nvenc ? "d3d11_nvenc" : "cpu";
                    record.insert("hardware_path", pathName);
                    jsonFile(base + "-committed.json", record);
                    need(result.videoFrames == frames && result.audioSamples == 720000, QStringLiteral("Nieprawidłowa długość wyniku"));
                    const auto route=mode=="cpu" ? VideoEncodeRoute::Cpu : mode=="nvenc_ram" ? VideoEncodeRoute::NvencRam : VideoEncodeRoute::D3D11Nvenc;
                    need(result.videoEncoder.route==route,QStringLiteral("Nieprawidlowa rzeczywista trasa"));
                    need(result.videoEncoder.name==(mode=="cpu" ? "libx264" : "h264_nvenc"),QStringLiteral("Nieprawidlowy koder"));
                    need(result.videoEncoder.fallbackReason.empty() && result.fallbackReason.empty(),QStringLiteral("Nieoczekiwany fallback"));
                    if(mode=="d3d11_nvenc") {
                        need(g.adapterLuid==*rtxLuid,QStringLiteral("Niezgodny LUID GPU"));
                        need(g.hardwareFrames==std::uint64_t(frames) && g.compositeFrames==std::uint64_t(frames),QStringLiteral("Niepelne klatki GPU"));
                        need(g.fullReadbacks==0,QStringLiteral("GPU wykonal odczyt do RAM"));
                    }
                    independent(output, base, frames, 720000);
                    checkNumbers(output, frames, width, height, fps);
                    checkAudio(output);
                    if (mode == "cpu" && reference.isEmpty()) reference = output;
                    if (output != reference) {
                        compareVisual(reference, output, project, fps);
                        need(!reference.isEmpty(), QStringLiteral("Brak referencji CPU dla PSNR/SSIM"));
                        process(QString::fromUtf8(FFMPEG_PATH), {"-hide_banner", "-nostdin", "-xerror", "-i", output, "-i", reference,
                            "-filter_complex", "[0:v]split=2[a][b];[1:v]split=2[c][d];[a][c]psnr[p];[b][d]ssim[s]",
                            "-map", "[p]", "-map", "[s]", "-f", "null", "-"}, base + "-quality.txt");
                        record.insert("quality_log", base + "-quality.txt");
                    }
                    record.insert("status", "ok");
                } catch (const std::exception& e) {
                    failed = true; record.insert("status", "error"); record.insert("error", QString::fromUtf8(e.what()));
                    std::cerr << name.toStdString() << ": " << e.what() << '\n';
                }
                jsonFile(base + ".json", record);
            }
        }
        return failed ? 1 : 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
