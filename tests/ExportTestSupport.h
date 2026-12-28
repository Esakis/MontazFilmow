#pragma once

#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Append.h"
#include "export/RenderJob.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {
using namespace montaz;
namespace fs = std::filesystem;
void need(bool value, const QString& why) { if (!value) throw std::runtime_error(why.toUtf8().constData()); }
fs::path path(const QString& s) { return fs::path(s.toStdWString()); }
QString fixture(const char* name) { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)); }
void save(const QString& name, const QByteArray& bytes)
{
    QFile f(name);
    need(f.open(QIODevice::WriteOnly | QIODevice::NewOnly), QStringLiteral("Nie można utworzyć: ") + name);
    need(f.write(bytes) == bytes.size(), QStringLiteral("Niepełny zapis: ") + name);
}
QByteArray process(const QString& program, const QStringList& args, const QString& log)
{
    QProcess p;
    p.start(program, args);
    need(p.waitForStarted(30000), QStringLiteral("Nie uruchomiono: ") + program);
    if (!p.waitForFinished(300000)) {
        p.kill(); p.waitForFinished(5000);
        throw std::runtime_error("Przekroczono czas procesu");
    }
    const auto out = p.readAllStandardOutput();
    const auto err = p.readAllStandardError();
    save(log, QByteArray("program: ") + program.toUtf8() + "\narguments: " + args.join(' ').toUtf8()
        + "\nexit: " + QByteArray::number(p.exitCode()) + "\nstdout:\n" + out + "\nstderr:\n" + err);
    need(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
         QStringLiteral("Błąd procesu: ") + program + QString::fromUtf8(err));
    return out;
}
core::Source source(const QString& filename)
{
    auto p = media::probe(path(filename));
    need(bool(p), QString::fromStdString(p.error));
    return p.source;
}
core::Project append(core::Project p, const core::Source& s)
{
    const auto found = std::find_if(p.sources.begin(), p.sources.end(), [&](const auto& x) { return x.id == s.id; });
    if (found == p.sources.end()) p.sources.push_back(s);
    const auto r = core::appendSource(p, s.id);
    need(r.ok(), QString::fromStdString(r.error));
    p = *r.project; p.profile.width = 640; p.profile.height = 360;
    return p;
}
core::Project rangeProject(int first, int last)
{
    const QString name = fixture("t17-numbered-30.mp4");
    const auto s = source(name);
    media::VideoReader reader;
    const auto opened = reader.open(path(name));
    need(bool(opened), QString::fromStdString(opened.error));
    const auto a = reader.seekByIndex(static_cast<std::uint64_t>(first));
    const auto b = reader.seekByIndex(static_cast<std::uint64_t>(last));
    const auto e = reader.boundaryAfter(static_cast<std::uint64_t>(last));
    need(a.frame && b.frame && e.boundary && a.frame->presentationUs && b.frame->presentationUs, QStringLiteral("Brak granic I/O"));
    const auto point = [](const media::VideoFrame& f) { return core::SourceFramePoint{f.presentationIndex, f.pts, f.presentationPts, *f.presentationUs}; };
    const core::FrameRange range{a.frame->streamIndex, a.frame->timeBase.num, a.frame->timeBase.den,
        point(*a.frame), point(*b.frame), {e.boundary->pts, e.boundary->timeUs}};
    core::Project p; p.sources.push_back(s);
    const auto added = core::appendFrameRange(p, s.id, range);
    need(added.ok(), QString::fromStdString(added.error));
    p = *added.project; p.profile.width = 640; p.profile.height = 360;
    return p;
}
double amplitude(const std::vector<float>& data, int first, int count, int channel, double hz)
{
    double re = 0, im = 0;
    for (int i = 0; i < count; ++i) {
        const double phase = 2 * std::numbers::pi * hz * i / 48000;
        re += data[static_cast<std::size_t>(2 * (first + i) + channel)] * std::cos(phase);
        im -= data[static_cast<std::size_t>(2 * (first + i) + channel)] * std::sin(phase);
    }
    return 2 * std::hypot(re, im) / count;
}
int number(const render::CpuFrame& frame)
{
    int result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
            const auto o = static_cast<std::size_t>((320 + y) * frame.stride + (36 + bit * 48 + x) * 4);
            sum += (frame.pixels[o] + frame.pixels[o + 1] + frame.pixels[o + 2]) / 3;
        }
        need(sum / 9 < 70 || sum / 9 > 180, QStringLiteral("Nieczytelny numer klatki"));
        if (sum / 9 > 180) result |= 1 << bit;
    }
    return result;
}

// Jedyny czytnik przed commit: projektowe probe, VideoReader i AudioReader.
void inspect(const fs::path& file, int frames, int samples, int firstNumber, bool colours, bool silence,
             QByteArray* evidence, int fpsNum, int fpsDen)
{
    const auto info = media::probe(file);
    need(bool(info), QString::fromStdString(info.error));
    int video = 0, sound = 0;
    for (const auto& stream : info.source.streams) {
        if (stream.kind == core::StreamKind::Video) ++video;
        if (stream.kind == core::StreamKind::Audio) { ++sound; need(stream.sampleRate == 48000 && stream.channels == 2, QStringLiteral("Zły format AAC")); }
    }
    need(video == 1 && sound == 1, QStringLiteral("Brak pary strumieni A/V"));
    media::VideoReader reader;
    auto opened = reader.open(file);
    need(bool(opened), QString::fromStdString(opened.error));
    int index = 0;
    QByteArray report("indeks,pts,licznik,mianownik,sekundy,numer,b,g,r\n");
    for (;;) {
        const auto r = reader.next();
        if (r.status == media::VideoReadStatus::EndOfStream) break;
        need(r.status == media::VideoReadStatus::Frame && r.frame && r.frame->presentationPts, QString::fromStdString(r.error));
        need(index < frames, QStringLiteral("Nadmiar obrazów"));
        const auto& f = *r.frame;
        const double t = double(*f.presentationPts) * f.timeBase.num / f.timeBase.den;
        need(std::abs(t - double(index) * fpsDen / fpsNum) <= double(f.timeBase.num) / f.timeBase.den + 1e-8, QStringLiteral("Błędny PTS obrazu"));
        const auto image = render::renderCpuFrame(f, 640, 360);
        const auto o = static_cast<std::size_t>(180 * image.stride + 320 * 4);
        const int blue = image.pixels[o], green = image.pixels[o + 1], red = image.pixels[o + 2];
        if (colours) need(index < 150 ? (red > 160 && green < 90 && blue < 90) : (blue > 160 && green < 90 && red < 90), QStringLiteral("Zły kolor przy granicy 5 s"));
        int n = 0;
        if (firstNumber) { n = number(image); need(n == (firstNumber == -1 ? 149 + index % 2 : firstNumber + index), QStringLiteral("Zły numer I/O")); }
        report += QByteArray::number(index) + ',' + QByteArray::number(*f.presentationPts) + ','
            + QByteArray::number(f.timeBase.num) + ',' + QByteArray::number(f.timeBase.den) + ','
            + QByteArray::number(t, 'f', 9) + ',' + QByteArray::number(n) + ','
            + QByteArray::number(blue) + ',' + QByteArray::number(green) + ',' + QByteArray::number(red) + '\n';
        ++index;
    }
    need(index == frames, QStringLiteral("Zła liczba obrazów"));
    audio::AudioReader ar;
    const auto ao = ar.open(file);
    need(bool(ao) && ar.hasAudio(), QStringLiteral("Nie otwarto audio"));
    const auto block = ar.read(0, static_cast<std::size_t>(samples));
    need(bool(block) && block.samples.size() == static_cast<std::size_t>(samples) * 2, QStringLiteral("Błąd odczytu audio"));
    if (silence) for (float v : block.samples) need(std::abs(v) < 0.001f, QStringLiteral("Brak ciszy"));
    if (colours) for (int channel = 0; channel < 2; ++channel) {
        for (int start : {48000, 192000, 240000, 288000, 432000}) {
            const int length = 24000;
            const auto a = amplitude(block.samples, start, length, channel, 440);
            const auto b = amplitude(block.samples, start, length, channel, 880);
            report += QByteArray("widmo,start,") + QByteArray::number(start) + ",długość," + QByteArray::number(length)
                + ",kanał," + QByteArray::number(channel) + ",440," + QByteArray::number(a, 'g', 9)
                + ",880," + QByteArray::number(b, 'g', 9) + '\n';
            need(start < 240000 ? (a > 0.02 && a > 10 * b) : (b > 0.02 && b > 10 * a), QStringLiteral("Błędne widmo audio"));
        }
    }
    if (evidence) *evidence = report;
}

void independent(const QString& file, const QString& base, int frames, int samples, const QString& pcmDirectory = {},
                 const QString& spectrumCase = {})
{
    const auto bytes = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-count_frames", "-show_streams", "-show_packets", "-show_format", "-of", "json", file}, base + "-ffprobe.txt");
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(bytes, &error);
    need(error.error == QJsonParseError::NoError && doc.isObject(), QStringLiteral("Niepoprawny JSON ffprobe"));
    int vi = -1, ai = -1;
    qint64 audioTbNum = 0, audioTbDen = 0, videoTbNum = 0, videoTbDen = 0;
    for (const auto value : doc.object().value("streams").toArray()) {
        const auto s = value.toObject();
        if (s.value("codec_type").toString() == "video") {
            vi = s.value("index").toInt(-1);
            need(s.value("codec_name").toString() == "h264" && s.value("nb_read_frames").toString().toInt() == frames, QStringLiteral("Złe wideo ffprobe"));
            const auto tb = s.value("time_base").toString().split('/');
            need(tb.size() == 2, QStringLiteral("Brak skali czasu wideo"));
            videoTbNum = tb[0].toLongLong(); videoTbDen = tb[1].toLongLong();
            need(videoTbNum > 0 && videoTbDen > 0, QStringLiteral("Zla skala czasu wideo"));
        }
        if (s.value("codec_type").toString() == "audio") {
            ai = s.value("index").toInt(-1);
            need(s.value("codec_name").toString() == "aac" && s.value("sample_rate").toString().toInt() == 48000 && s.value("channels").toInt() == 2, QStringLiteral("Złe audio ffprobe"));
            const auto tb = s.value("time_base").toString().split('/');
            need(tb.size() == 2, QStringLiteral("Brak skali czasu audio"));
            audioTbNum = tb[0].toLongLong(); audioTbDen = tb[1].toLongLong();
            need(audioTbNum > 0 && audioTbDen > 0, QStringLiteral("Zła skala czasu audio"));
            const double duration = s.value("duration").toString().toDouble();
            need(std::abs(duration - double(samples) / 48000) < 0.000001, QStringLiteral("Błędny czas audio po uwzględnieniu paddingu"));
        }
    }
    need(vi >= 0 && ai >= 0, QStringLiteral("Brak strumieni ffprobe"));
    qint64 lastV = std::numeric_limits<qint64>::min(), lastA = lastV;
    qint64 firstAudioPts = 0, lastAudioPts = 0, lastAudioDuration = 0, skip = 0, discard = 0;
    long double lastGlobal = -std::numeric_limits<long double>::infinity(), maxRegression = 0;
    int vp = 0, ap = 0, transitions = 0, previous = -1;
    for (const auto value : doc.object().value("packets").toArray()) {
        const auto p = value.toObject();
        const int stream = p.value("stream_index").toInt(-1);
        if (stream != vi && stream != ai) continue;
        bool ok = false;
        const auto dts = p.value("dts").toVariant().toLongLong(&ok);
        need(ok, QStringLiteral("Pakiet bez DTS"));
        const long double global = static_cast<long double>(dts) * (stream == vi ? videoTbNum : audioTbNum)
            / (stream == vi ? videoTbDen : audioTbDen);
        if (global < lastGlobal) maxRegression = std::max(maxRegression, lastGlobal - global);
        need(global + 1e-12L >= lastGlobal, QStringLiteral("Malejacy globalny DTS pakietow A/V"));
        lastGlobal = global;
        auto& last = stream == vi ? lastV : lastA;
        need(dts > last, QStringLiteral("Nierosnący DTS strumienia")); last = dts;
        need(p.value("duration").toVariant().toLongLong() > 0, QStringLiteral("Pakiet bez dodatniej długości"));
        if (previous != -1 && previous != stream) ++transitions;
        previous = stream;
        if (stream == vi) ++vp;
        else {
            bool ptsOk = false;
            const auto pts = p.value("pts").toVariant().toLongLong(&ptsOk);
            need(ptsOk, QStringLiteral("Pakiet AAC bez PTS"));
            if (ap == 0) firstAudioPts = pts;
            lastAudioPts = pts; lastAudioDuration = p.value("duration").toVariant().toLongLong();
            for (const auto side : p.value("side_data_list").toArray()) {
                const auto data = side.toObject();
                skip += data.value("skip_samples").toVariant().toLongLong();
                discard += data.value("discard_padding").toVariant().toLongLong();
            }
            ++ap;
        }
    }
    need(vp == frames && ap > 0 && transitions >= 1, QStringLiteral("Brak pakietów lub przeplatania"));
    if (frames >= 60) need(transitions >= 4, QStringLiteral("Pakiety nie są przeplatane"));
    need(firstAudioPts <= 0 && skip > 0, QStringLiteral("Brak informacji o opóźnieniu AAC"));
    need(std::abs(double(firstAudioPts) * audioTbNum / audioTbDen + double(skip) / 48000) <= 1.0 / 48000 + 0.000001,
        QStringLiteral("Priming AAC przesuwa początek dźwięku"));
    const double end = double(lastAudioPts + lastAudioDuration) * audioTbNum / audioTbDen - double(discard) / 48000;
    need(std::abs(end - double(samples) / 48000) < 0.000001, QStringLiteral("Ostatni pakiet AAC nie kończy się na granicy projektu po odjęciu discard_padding"));
    const auto finalSamples = (qint64(lastAudioDuration) * audioTbNum * 48000) / audioTbDen - discard;
    const int remainder = samples % 1024;
    need(remainder == 0 || finalSamples == remainder,
         QStringLiteral("Ostatni blok AAC nie zostal skrocony do konca projektu"));
    const QByteArray packetReport = QByteArray("audio_time_base,") + QByteArray::number(audioTbNum) + '/' + QByteArray::number(audioTbDen)
        + "\nfirst_pts," + QByteArray::number(firstAudioPts) + "\npriming_skip_samples," + QByteArray::number(skip)
        + "\nlast_pts," + QByteArray::number(lastAudioPts) + "\nlast_duration," + QByteArray::number(lastAudioDuration)
        + "\ndiscard_padding," + QByteArray::number(discard) + "\nlast_packet_samples," + QByteArray::number(finalSamples)
        + "\nproject_samples," + QByteArray::number(samples)
        + "\nvideo_packets," + QByteArray::number(vp) + "\naudio_packets," + QByteArray::number(ap)
        + "\nstream_transitions," + QByteArray::number(transitions) + '\n';
    save(base + "-pakiety.csv", packetReport + "max_global_dts_regression_seconds," + QByteArray::number(double(maxRegression), 'g', 12) + '\n');
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", file, "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, base + "-ffmpeg.txt");
    const QString pcmPath = pcmDirectory.isEmpty() ? base + "-decoded.f32le"
        : QDir(pcmDirectory).filePath(QFileInfo(base).fileName() + "-decoded.f32le");
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", file,
        "-map", "0:a:0", "-ac", "2", "-ar", "48000", "-c:a", "pcm_f32le", "-f", "f32le", "-n", pcmPath}, base + "-pcm-ffmpeg.txt");
    QFile pcmFile(pcmPath);
    need(pcmFile.open(QIODevice::ReadOnly), QStringLiteral("Nie mozna odczytac niezaleznego PCM"));
    const auto raw = pcmFile.readAll();
    need(raw.size() % 8 == 0, QStringLiteral("Niepelna ramka stereo PCM"));
    const qint64 decoded = raw.size() / 8;
    need(decoded == samples, QStringLiteral("Bledna liczba ramek po dekodowaniu AAC: %1 zamiast %2").arg(decoded).arg(samples));
    std::vector<float> pcm(static_cast<std::size_t>(raw.size() / 4));
    std::memcpy(pcm.data(), raw.constData(), static_cast<std::size_t>(raw.size()));
    for (float v : pcm) need(std::isfinite(v), QStringLiteral("Niefinitywna probka PCM"));
    const QString name = spectrumCase.isEmpty() ? QFileInfo(base).fileName() : spectrumCase;
    QByteArray report = QByteArray("project_frames,") + QByteArray::number(samples) + "\ndecoded_frames,"
        + QByteArray::number(decoded) + "\ndecoder_tail_frames," + QByteArray::number(decoded - samples)
        + "\npriming_skip_samples," + QByteArray::number(skip) + "\ncontainer_discard_padding," + QByteArray::number(discard) + '\n';
    const auto spectrum = [&](int start, int count, double expected, double rival1, double rival2, const char* label) {
        need(start >= 0 && start + count <= samples, QStringLiteral("Okno PCM poza projektem"));
        for (int channel = 0; channel < 2; ++channel) {
            const auto peak = amplitude(pcm, start, count, channel, expected);
            const auto rival = std::max(amplitude(pcm, start, count, channel, rival1), amplitude(pcm, start, count, channel, rival2));
            report += QByteArray(label) + ',' + QByteArray::number(start) + ',' + QByteArray::number(count) + ','
                + QByteArray::number(channel) + ',' + QByteArray::number(expected) + ',' + QByteArray::number(peak, 'g', 10)
                + ',' + QByteArray::number(rival, 'g', 10) + '\n';
            need(peak > 0.02 && peak > 1.8 * rival, QStringLiteral("Niezgodny ton w niezaleznym PCM: ") + QString::fromLatin1(label));
        }
    };
    if (name == "ab") {
        spectrum(240000 - 1600, 1600, 440, 880, 660, "przed_cieciem");
        spectrum(240000, 1600, 880, 440, 660, "po_cieciu");
        spectrum(480, 1600, 440, 880, 660, "blisko_poczatku");
        spectrum(samples - 2080, 1600, 880, 440, 660, "blisko_konca");
    } else if (name == "io-31-90") {
        spectrum(24000 - 480, 960, 550, 350, 750, "chirp_0_5s");
        spectrum(72000 - 480, 960, 650, 450, 850, "chirp_1_5s");
    } else if (name == "io-31-31") {
        spectrum(320, 960, 502, 302, 702, "chirp_klatka_31");
    } else if (name == "io-149-150") {
        spectrum(1120, 960, 897, 697, 1097, "chirp_klatki_149_150");
    } else if (name == "audio-za-obrazem") {
        spectrum(6 * 48000, 1600, 880, 440, 660, "dzwiek_przy_czarnym_obrazie");
    } else if (name == "audio-end-1000010" || name == "audio-end-reimport" || name == "audio-end-2997") {
        spectrum(480, 1600, 440, 880, 660, "krotki_poczatek");
        spectrum(46400, 1600, 440, 880, 660, "krotki_koniec");
    }
    if (name == "silent" || name == "luka") {
        const qint64 from = name == "silent" ? 0 : 5 * 48000 + 4096;
        const qint64 until = name == "silent" ? samples : 6 * 48000 - 4096;
        float maxAbs = 0;
        for (qint64 i = from * 2; i < until * 2; ++i) maxAbs = std::max(maxAbs, std::abs(pcm[static_cast<std::size_t>(i)]));
        report += QByteArray("cisza_max,") + QByteArray::number(maxAbs, 'g', 9) + '\n';
        need(maxAbs < 0.002f, QStringLiteral("PCM nie jest cichy w potwierdzonym zakresie"));
    }
    save(base + "-pcm.csv", report);
}
}
