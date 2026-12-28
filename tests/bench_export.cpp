#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"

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
    QCoreApplication app(argc, argv);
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
        QString reference;
        bool failed = false;
        for (const QString mode : {QStringLiteral("copy"), QStringLiteral("cpu"), QStringLiteral("nvidia")}) {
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
                    settings.mode = mode == "copy" ? RenderMode::Automatic : RenderMode::FullRender;
                    settings.encoder.preference = mode == "nvidia" ? EncoderPreference::Nvidia : EncoderPreference::Cpu;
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
                    record.insert("hardware_path", m.videoPath == diagnostics::ExportVideoPath::PacketCopy ? "packet_copy" : m.videoPath == diagnostics::ExportVideoPath::FullNvenc ? "nvenc" : "cpu");
                    jsonFile(base + "-committed.json", record);
                    need(result.videoFrames == frames && result.audioSamples == 720000, QStringLiteral("Nieprawidłowa długość wyniku"));
                    if (mode == "copy") need(m.videoPath == diagnostics::ExportVideoPath::PacketCopy && result.videoEncoderCalls == 0 && result.videoEncoder.name.empty() && result.videoCopiedPackets == std::uint64_t(frames), QStringLiteral("Kopiowanie obrazu nie zostało wykonane"));
                    else if (mode == "cpu") need(m.videoPath == diagnostics::ExportVideoPath::FullCpu && result.videoEncoder.name == "libx264" && result.videoEncoderCalls == std::uint64_t(frames), QStringLiteral("Nie wykonano renderu libx264"));
                    else need(m.videoPath == diagnostics::ExportVideoPath::FullNvenc && result.videoEncoder.name == "h264_nvenc" && result.videoEncoderCalls == std::uint64_t(frames), QStringLiteral("Nie wykonano renderu NVENC"));
                    independent(output, base, frames, 720000);
                    checkNumbers(output, frames, width, height, fps);
                    checkAudio(output);
                    if (mode == "copy" && reference.isEmpty()) reference = output;
                    if (index == 1) {
                        need(!reference.isEmpty(), QStringLiteral("Brak referencji kopiowanej dla PSNR/SSIM"));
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
