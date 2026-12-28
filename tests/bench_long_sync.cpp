#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <cstdio>

using namespace montaz;
using namespace montaz::exporting;
namespace {
struct Mark { qint64 expected; int clip; int marker; };
struct ProjectData { core::Project project; std::vector<Mark> marks; };
ProjectData makeProject(const QString& input, bool vfr, bool smoke) {
    ProjectData data;
    auto s = source(input);
    need(s.durationUs >= 4000000, "Źródło krótsze niż 4 s");
    const auto vi = core::defaultStreamIndex(s, core::TrackKind::Video);
    const auto ai = core::defaultStreamIndex(s, core::TrackKind::Original);
    need(vi.has_value() && ai.has_value(), "Brak obrazu lub audio");
    data.project.sources.push_back(s);
    data.project.profile.width=160; data.project.profile.height=90;
    data.project.profile.fpsNum=30000; data.project.profile.fpsDen=1001;
    const qint64 end = smoke ? (vfr ? 14000000 : 12000000) : 1800000000;
    qint64 t=0; int index=0;
    while(t<end) {
        int num=1, den=1;
        if(vfr) { const int phase=index%3; if(phase==1) den=2; if(phase==2) num=2; }
        qint64 duration=4000000LL*den/num;
        if(duration>end-t) { num=1; den=1; duration=end-t; }
        need(duration>0 && duration*num%den==0, "Niecałkowita granica czasu źródła");
        const qint64 sourceDuration=duration*num/den;
        need(sourceDuration>=3600000, "Ostatni klip nie zawiera obu znaczników");
        core::Clip video; video.sourceId=s.id; video.streamIndex=*vi; video.track=core::TrackKind::Video;
        video.startUs=t; video.inUs=0; video.outUs=sourceDuration; video.rateNum=num; video.rateDen=den;
        core::Clip audio=video; audio.id=core::newId(); audio.streamIndex=*ai; audio.track=core::TrackKind::Original;
        data.project.clips.push_back(video); data.project.clips.push_back(audio);
        for(int j=0;j<2;++j) {
            const qint64 sourceMark=vfr ? (j==0?400000LL:3500000LL) : (j==0?500500LL:3503500LL);
            data.marks.push_back({t+sourceMark*den/num,index,j});
        }
        t+=duration; ++index;
    }
    need(core::projectEndUs(data.project)==end, "Błędna długość osi");
    return data;
}
std::vector<qint64> videoMarks(const QString& file, qint64 expectedFrames) {
    media::VideoReader reader; auto opened=reader.open(path(file)); need(bool(opened),QString::fromStdString(opened.error));
    std::vector<qint64> found; bool previous=false; qint64 frames=0;
    for(;;) {
        auto r=reader.next(); if(r.status==media::VideoReadStatus::EndOfStream) break;
        need(r.status==media::VideoReadStatus::Frame && r.frame && r.frame->presentationUs, "Błąd dekodowania obrazu lub brak PTS");
        auto image=render::renderCpuFrame(*r.frame,160,90);
        qint64 sum=0; for(int y=10;y<80;y+=5) for(int x=10;x<150;x+=5) {
            auto pos=std::size_t(y*image.stride+x*4); sum+=image.pixels[pos]+image.pixels[pos+1]+image.pixels[pos+2];
        }
        const bool white=sum > 14LL*28*3*150;
        if(white && !previous) found.push_back(*r.frame->presentationUs);
        previous=white; ++frames;
    }
    need(frames==expectedFrames,QString("Liczba klatek %1 zamiast %2").arg(frames).arg(expectedFrames));
    return found;
}
std::vector<qint64> audioMarks(const QString& file, qint64 samples, QJsonArray& rawActivations) {
    const auto metadata=source(file);
    const auto stream=core::defaultStreamIndex(metadata,core::TrackKind::Original);
    need(stream.has_value(),"Brak strumienia audio");
    const auto timeline=audio::AudioReader::inspectTimeline(path(file),*stream);
    need(bool(timeline) && timeline.endSample>=samples,"Niepełne dekodowanie audio do EOF");
    audio::AudioReader reader; auto opened=reader.open(path(file));
    need(bool(opened) && reader.hasAudio(),"Brak audio wyjścia");
    std::vector<qint64> found; bool previous=false;
    constexpr int block=4800, window=48;
    double sum=0; float history[window]{}; qint64 seen=0, lastActive=-1441;
    for(qint64 start=0;start<samples;start+=block) {
        const auto count=std::size_t(std::min<qint64>(block,samples-start));
        auto data=reader.read(start,count); need(bool(data) && data.samples.size()==count*2,"Błąd dekodowania audio");
        for(std::size_t i=0;i<count;++i) {
            const float x=data.samples[i*2]; need(std::isfinite(x),"Niepoprawna próbka");
            const auto slot=std::size_t(seen%window); const float old=history[slot]; history[slot]=x;
            sum+=double(x)*x-double(old)*old; ++seen;
            if(seen<window) continue;
            const bool active=sum/window>0.0004;
            if(active && !previous) {
                qint64 first=seen-window;
                for(int j=0;j<window;++j) if(std::abs(history[std::size_t((seen-window+j)%window)])>.02f) { first+=j; break; }
                const qint64 gap=seen-window-lastActive;
                const bool merged=!found.empty() && gap<=1440;
                rawActivations.append(QJsonObject{{"sample",double(first)},{"time_us",double(first)*1000000.0/48000.0},
                    {"gap_samples",double(gap)},{"merged",merged}});
                if(!merged) found.push_back(first);
            }
            if(active) lastActive=seen-window;
            previous=active;
        }
    }
    return found;
}
void run(const QString& dir, const QString& variant, int trial, bool smoke) {
    const QString name=variant+(trial==0?"-warmup":QString("-%1").arg(trial));
    const auto data=makeProject(QDir(dir).filePath(variant+".mp4"),variant=="vfr",smoke);
    const QString output=QDir(dir).filePath(name+".mp4");
    const QString log=QDir(dir).filePath(name+".json");
    need(!QFileInfo::exists(output) && !QFileInfo::exists(log),"Wynik już istnieje");
    QJsonObject record{{"variant",variant},{"trial",trial},{"warmup",trial==0},{"smoke",smoke},{"status","started"},
                       {"project_end_us",double(core::projectEndUs(data.project))},{"fps_num",30000},{"fps_den",1001}};
    QJsonArray rows;
    try {
        RenderSettings settings; settings.mode=RenderMode::FullCpu;
        QElapsedTimer timer; timer.start();
        auto result=RenderJob(data.project,settings).run(path(output),[&](const fs::path& f,const RenderResult& r) {
            return verifyOutput(f,data.project.profile,r);
        });
        record.insert("render_ms",double(timer.elapsed()));
        record.insert("encoder",QString::fromStdString(result.videoEncoder.name));
        record.insert("encoder_parameters",QString::fromStdString(result.videoEncoder.parameters));
        record.insert("video_frames",double(result.videoFrames)); record.insert("audio_samples",double(result.audioSamples));
        if(result.metrics) { record.insert("ffmpeg_version",QString::fromStdString(result.metrics->ffmpegVersion)); record.insert("qt_version",QString::fromStdString(result.metrics->qtVersion)); }
        QJsonArray inputRaw, outputRaw;
        auto inputAudio=audioMarks(QDir(dir).filePath(variant+".mp4"),192000,inputRaw);
        record.insert("input_audio_raw_activations",inputRaw);
        QJsonArray inputChecks;
        const qint64 inputExpected[2]={variant=="vfr"?19200:24024,variant=="vfr"?168000:168168};
        bool inputPass=inputAudio.size()==2;
        for(int i=0;i<2;++i) {
            QJsonObject check{{"expected_sample",double(inputExpected[i])}};
            if(i<int(inputAudio.size())) { check.insert("detected_sample",double(inputAudio[std::size_t(i)]));
                check.insert("error_samples",double(inputAudio[std::size_t(i)]-inputExpected[i]));
                inputPass=inputPass && std::abs(inputAudio[std::size_t(i)]-inputExpected[i])<=48; }
            else inputPass=false;
            inputChecks.append(check);
        }
        record.insert("input_audio_checks",inputChecks);
        need(inputPass,"Znacznik wejścia nie odpowiada wzorcowi w granicy 1 ms");
        auto video=videoMarks(output,result.videoFrames); auto audio=audioMarks(output,result.audioSamples,outputRaw);
        record.insert("output_audio_raw_activations",outputRaw);
        bool pass=video.size()==data.marks.size() && audio.size()==data.marks.size();
        record.insert("video_detected",int(video.size())); record.insert("audio_detected",int(audio.size()));
        // Dopasowanie po kolejności; brak lub dodatkowy impuls jest błędem serii.
        for(std::size_t i=0;i<data.marks.size();++i) {
            const auto& m=data.marks[i]; QJsonObject row{{"clip",m.clip},{"marker",m.marker},{"expected_us",double(m.expected)}};
            bool ok=i<video.size() && i<audio.size();
            if(ok) {
                const qint64 dv=video[i]-m.expected;
                const double audioUs=double(audio[i])*1000000.0/48000.0;
                const double da=audioUs-double(m.expected), av=double(video[i])-audioUs;
                row.insert("video_us",double(video[i])); row.insert("audio_sample",double(audio[i])); row.insert("audio_us",audioUs);
                row.insert("video_error_us",double(dv)); row.insert("audio_error_us",double(da)); row.insert("av_error_us",double(av));
                ok=std::abs(dv)*30000<=1001000000LL && std::abs(da)*30000<=1001000000.0 && std::abs(av)*30000<=1001000000.0;
            }
            row.insert("pass",ok); pass=pass && ok; rows.append(row);
        }
        record.insert("observations",rows); record.insert("status",pass?"pass":"fail");
        save(log,QJsonDocument(record).toJson(QJsonDocument::Indented));
        need(pass,QString("Błąd synchronizacji lub liczby znaczników: %1").arg(log));
    } catch(const std::exception& e) {
        if(!QFileInfo::exists(log)) { record.insert("status","error"); record.insert("error",QString::fromUtf8(e.what())); record.insert("observations",rows); save(log,QJsonDocument(record).toJson(QJsonDocument::Indented)); }
        throw;
    }
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    try {
        auto args=app.arguments(); need(args.size()==3 && (args[2]=="smoke" || args[2]=="long"),"Użycie: bench_long_sync <katalog_z_fixture> <smoke|long>");
        need(QFileInfo(args[1]).isDir(),"Brak katalogu próbek");
        for(const QString variant:{QStringLiteral("fractional"),QStringLiteral("vfr")})
            for(int trial=0;trial<(args[2]=="smoke"?1:4);++trial) {
                try { run(args[1],variant,trial,args[2]=="smoke"); }
                catch(const std::exception& e) { std::fprintf(stderr,"%s trial %d: %s\n",qPrintable(variant),trial,e.what()); return 1; }
            }
        return 0;
    } catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}







