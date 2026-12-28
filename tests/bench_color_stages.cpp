#include "ExportTestSupport.h"
#include "core/Evaluate.h"
#include "export/VideoEncoder.h"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonObject>
#include <iostream>
extern "C" {
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
using namespace montaz;
using namespace montaz::exporting;
namespace {
using Clock=std::chrono::steady_clock;
double ms(Clock::duration d) { return std::chrono::duration<double,std::milli>(d).count(); }
QByteArray hashFile(const QString& name) { QFile f(name); need(f.open(QIODevice::ReadOnly),"Nie mozna odczytac wejscia"); QCryptographicHash h(QCryptographicHash::Sha256); need(h.addData(&f),"Blad SHA256"); return h.result().toHex(); }
struct Measurements { double decode=0, baseline=0, filtered=0, convert=0, encodeBase=0, encodeFilter=0, flushBase=0, flushFilter=0; quint64 packetsBase=0,packetsFilter=0; QByteArray decoded,base,filteredHash,pcm; };
Measurements measure(const QString& input,const QString& audioInput,int frames,int repetition) {
    Measurements m; media::VideoReader reader; auto opened=reader.open(path(input)); need(bool(opened),QString::fromStdString(opened.error));
    core::Project project; project=append(project,source(input)); project.profile.width=1920; project.profile.height=1080; project.profile.fpsNum=60; project.profile.fpsDen=1;
    core::ProjectEvaluator evaluator(project); auto plan=evaluator.evaluateFrame(0); need(plan.has_value() && plan->video.has_value(),"Brak planu obrazu");
    auto filtered=*plan; filtered.video->effects.grayscaleIntensity=.6; filtered.video->effects.contrast=1.2; filtered.video->effects.brightness=.1;
    QCryptographicHash raw(QCryptographicHash::Sha256), baseHash(QCryptographicHash::Sha256), filterHash(QCryptographicHash::Sha256), pcmHash(QCryptographicHash::Sha256);
    VideoEncoder baseEncoder(project.profile), filterEncoder(project.profile);
    auto packetBase=[&](AVPacket& p){ ++m.packetsBase; (void)p; }; auto packetFilter=[&](AVPacket& p){ ++m.packetsFilter; (void)p; };
    for(int i=0;i<frames;++i) {
        auto t=Clock::now(); auto f=reader.next(); m.decode+=ms(Clock::now()-t);
        need(f.status==media::VideoReadStatus::Frame && f.frame && f.frame->image,"Blad odczytu klatki");
        const auto& image=*f.frame->image;
        int bytes=av_image_get_buffer_size(static_cast<AVPixelFormat>(image.format),image.width,image.height,1); need(bytes>0,"Nieznany format obrazu");
        QByteArray packed(bytes,Qt::Uninitialized); need(av_image_copy_to_buffer(reinterpret_cast<uint8_t*>(packed.data()),bytes,image.data,image.linesize,static_cast<AVPixelFormat>(image.format),image.width,image.height,1)==bytes,"Blad pakowania klatki"); raw.addData(packed);
        // Osobna konwersja libswscale jest probka, nie sklada sie ponownie w calosc.
        t=Clock::now(); auto converted=media::makeFrame(); converted->format=AV_PIX_FMT_BGRA; converted->width=1920; converted->height=1080;
        converted->colorspace=AVCOL_SPC_RGB; converted->color_range=AVCOL_RANGE_JPEG; converted->color_primaries=image.color_primaries; converted->color_trc=image.color_trc; converted->alpha_mode=image.alpha_mode;
        need(av_frame_get_buffer(converted.get(),64)>=0,"Blad bufora swscale"); SwsContext* scaler=sws_alloc_context(); need(scaler,"Brak swscale"); scaler->scaler=SWS_SCALE_BILINEAR;
        int ret=sws_scale_frame(scaler,converted.get(),&image); sws_free_context(&scaler); need(ret>=0,"Blad swscale"); m.convert+=ms(Clock::now()-t);
        render::CpuFrame a,b;
        auto baseRender=[&] { auto start=Clock::now(); a=render::renderCpuFrame(*plan,*f.frame,false); m.baseline+=ms(Clock::now()-start); };
        auto filterRender=[&] { auto start=Clock::now(); b=render::renderCpuFrame(filtered,*f.frame,false); m.filtered+=ms(Clock::now()-start); };
        if((i+repetition)%2) { filterRender(); baseRender(); } else { baseRender(); filterRender(); }
        baseHash.addData(QByteArrayView(reinterpret_cast<const char*>(a.pixels.data()),qsizetype(a.pixels.size())));
        filterHash.addData(QByteArrayView(reinterpret_cast<const char*>(b.pixels.data()),qsizetype(b.pixels.size())));
        t=Clock::now(); baseEncoder.encode(a,packetBase); m.encodeBase+=ms(Clock::now()-t);
        t=Clock::now(); filterEncoder.encode(b,packetFilter); m.encodeFilter+=ms(Clock::now()-t);
    }
    auto t=Clock::now(); baseEncoder.finish(packetBase); m.flushBase=ms(Clock::now()-t);
    t=Clock::now(); filterEncoder.finish(packetFilter); m.flushFilter=ms(Clock::now()-t);
    audio::AudioReader audio; auto aopen=audio.open(path(audioInput)); need(bool(aopen) && audio.hasAudio(),"Brak audio oryginalu");
    auto pcm=audio.read(0,48000); need(bool(pcm) && pcm.samples.size()==96000,"Niepelny PCM");
    pcmHash.addData(QByteArrayView(reinterpret_cast<const char*>(pcm.samples.data()),qsizetype(pcm.samples.size()*sizeof(float))));
    m.decoded=raw.result().toHex(); m.base=baseHash.result().toHex(); m.filteredHash=filterHash.result().toHex(); m.pcm=pcmHash.result().toHex();
    return m;
}
QJsonObject data(const Measurements& m,int n) { return {{"frames",n},{"decode_ms_per_frame",m.decode/n},{"sws_direct_ms_per_frame",m.convert/n},{"render_base_ms_per_frame",m.baseline/n},{"render_filtered_ms_per_frame",m.filtered/n},{"filter_increment_ms_per_frame",(m.filtered-m.baseline)/n},{"encode_base_ms_per_frame",(m.encodeBase+m.flushBase)/n},{"encode_filtered_ms_per_frame",(m.encodeFilter+m.flushFilter)/n},{"pipeline_base_ms_per_frame",(m.decode+m.baseline+m.encodeBase+m.flushBase)/n},{"pipeline_filtered_ms_per_frame",(m.decode+m.filtered+m.encodeFilter+m.flushFilter)/n},{"packet_base",double(m.packetsBase)},{"packet_filtered",double(m.packetsFilter)},{"sha_decoded",QString::fromLatin1(m.decoded)},{"sha_base_bgra",QString::fromLatin1(m.base)},{"sha_filtered_bgra",QString::fromLatin1(m.filteredHash)},{"sha_pcm_original",QString::fromLatin1(m.pcm)}}; }
}
int main(int argc,char** argv) {
    QGuiApplication app(argc,argv); try {
        auto args=app.arguments(); need(args.size()==5,"Uzycie: bench_color_stages <original> <proxy> <output.json> <frames>");
        bool ok=false; int n=args[4].toInt(&ok); need(ok && n>=1 && n<=300,"Niepoprawna liczba klatek");
        const QString original=args[1], proxy=args[2], output=args[3]; need(!QFileInfo::exists(output),"Wynik juz istnieje");
        QJsonObject result{{"original_file_sha256",QString::fromLatin1(hashFile(original))},{"proxy_file_sha256",QString::fromLatin1(hashFile(proxy))},{"output_width",1920},{"output_height",1080},{"fps",60},{"effects","grayscale=0.6 contrast=1.2 brightness=0.1"},{"frame_count",n},{"sws_note","Osobny pomiar konwersji; render_base zawiera konwersje i szybka kompozycje; roznica renderow szacuje dodatkowy koszt filtrowanej kompozycji."},{"queue_note","Brak kolejki i okna w pomiarze synchronicznym; patrz pomiary prezentacji T64."},{"transfer_note","Sciezka CPU, brak pomiarow wewnetrznych transferow sterownika."},{"audio_note","PCM z oryginalu; proxy nie jest zrodlem audio."}};
        QJsonArray sets;
        for(const auto& name: {original,proxy}) {
            auto warm=measure(name,original,3,-1); (void)warm;
            QJsonObject entry{{"input",name}}; QJsonArray trials;
            for(int i=0;i<3;++i) { auto m=measure(name,original,n,i); trials.append(data(m,n)); std::cerr << "input=" << qPrintable(name) << " trial=" << i+1 << " decode=" << m.decode/n << " base=" << m.baseline/n << " filter=" << m.filtered/n << " encode=" << (m.encodeFilter+m.flushFilter)/n << '\n'; }
            entry.insert("trials",trials); sets.append(entry);
        }
        result.insert("inputs",sets); save(output,QJsonDocument(result).toJson(QJsonDocument::Indented)); return 0;
    } catch(const std::exception& e) {std::cerr << "ERROR: " << e.what() << '\n'; return 1;}
}
