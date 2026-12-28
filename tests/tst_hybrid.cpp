#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"
#include "app/ExportController.h"

#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QColor>
#include <QQuickItem>
#include <QQuickWindow>

#include <stop_token>

using namespace montaz;
using namespace montaz::exporting;

namespace {
QJsonObject probeJson(const QString& file, const QString& log) {
    const auto bytes = process(QString::fromUtf8(FFPROBE_PATH),
        {"-v", "error", "-show_streams", "-show_packets", "-show_format", "-of", "json", file}, log);
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(bytes, &err);
    need(err.error == QJsonParseError::NoError && doc.isObject(), QStringLiteral("Invalid ffprobe JSON"));
    return doc.object();
}

QJsonObject stream(const QJsonObject& audit, const QString& type) {
    for (const auto item : audit.value("streams").toArray()) {
        const auto obj = item.toObject();
        if (obj.value("codec_type").toString() == type) return obj;
    }
    throw std::runtime_error("Missing stream");
}
QList<QJsonObject> packets(const QJsonObject& audit, int index) {
    QList<QJsonObject> result;
    for (const auto item : audit.value("packets").toArray()) {
        const auto p = item.toObject();
        if (p.value("stream_index").toInt(-1) == index) result.append(p);
    }
    return result;
}
qint64 integer(const QJsonObject& o, const char* key) {
    need(o.contains(key), QStringLiteral("Missing packet field: ") + QString::fromLatin1(key));
    bool ok = false; const auto v = o.value(key).toVariant().toLongLong(&ok);
    need(ok, QStringLiteral("Invalid packet timestamp")); return v;
}
void videoAudit(const QJsonObject& audit, int count) {
    const auto s = stream(audit, "video");
    need(s.value("pix_fmt").toString() == "yuv420p", QStringLiteral("Invalid pixel format"));
    for (const char* key : {"color_space", "color_transfer", "color_primaries"})
        need(s.value(key).toString() == "bt709", QStringLiteral("Invalid video colour metadata"));
    const auto ps = packets(audit, s.value("index").toInt(-1));
    need(ps.size() == count, QStringLiteral("Invalid video packet count"));
    bool reordered = false; qint64 last = std::numeric_limits<qint64>::min();
    for (const auto& p : ps) {
        const auto dts = integer(p, "dts"), pts = integer(p, "pts");
        need(dts > last, QStringLiteral("Non-monotonic video DTS"));
        reordered |= pts != dts; last = dts;
    }
    need(reordered, QStringLiteral("No B-frame PTS/DTS difference"));
}

void pairVideoTimes(const QJsonObject& a, const QJsonObject& b, const QJsonObject& output, const QString& reportPath) {
    const auto os = stream(output, "video");
    need(integer(os, "start_pts") == 0, QStringLiteral("Wyjscie nie zaczyna obrazu od wspolnego zera"));
    const auto outTb = os.value("time_base").toString().split('/');
    need(outTb.size() == 2, QStringLiteral("Brak wyjsciowej podstawy wideo"));
    const qint64 on = outTb[0].toLongLong(), od = outTb[1].toLongLong();
    need(on > 0 && od > 0, QStringLiteral("Nieprawidlowa wyjsciowa podstawa wideo"));
    const auto op = packets(output, os.value("index").toInt(-1));
    need(op.size() == 300, QStringLiteral("Nieprawidlowa liczba pakietow obrazu pary"));
    QByteArray report("segment,index,input_pts,input_dts,input_timebase,output_pts,output_dts,output_timebase,input_pts_minus_dts,output_pts_minus_dts\n");
    for (int segment = 0; segment < 2; ++segment) {
        const auto &input = segment == 0 ? a : b;
        const auto is = stream(input, "video");
        const auto audioStream = stream(input, "audio");
        need(integer(audioStream, "start_pts") == 0, QStringLiteral("Audio zrodla ma inny poczatek"));
        const auto tb = is.value("time_base").toString().split('/');
        need(tb.size() == 2, QStringLiteral("Brak wejsciowej podstawy wideo"));
        const qint64 in = tb[0].toLongLong(), id = tb[1].toLongLong();
        need(in > 0 && id > 0 && integer(is, "start_pts") == 0, QStringLiteral("Zrodlo nie zaczyna sie we wspolnym zerze"));
        const auto ip = packets(input, is.value("index").toInt(-1));
        need(ip.size() == 150, QStringLiteral("Nieprawidlowa liczba wejsciowych pakietow"));
        for (qsizetype i = 0; i < ip.size(); ++i) {
            const auto &out = op[segment * 150 + i];
            for (const char* key : {"pts", "dts"}) {
                const auto scaledDifference = integer(out, key)*on*id - integer(ip[i], key)*in*od;
                need(scaledDifference == qint64(segment)*5*od*id, QStringLiteral("Bledne przesuniecie PTS/DTS segmentu"));
            }
            const auto inputOffset = (integer(ip[i], "pts") - integer(ip[i], "dts"))*in*od;
            const auto outputOffset = (integer(out, "pts") - integer(out, "dts"))*on*id;
            need(inputOffset == outputOffset, QStringLiteral("Zmieniona roznica PTS-DTS przy kopiowaniu"));
            report += QByteArray::number(segment) + ',' + QByteArray::number(i) + ',' + QByteArray::number(integer(ip[i], "pts"))
                + ',' + QByteArray::number(integer(ip[i], "dts")) + ',' + QByteArray::number(in) + '/' + QByteArray::number(id)
                + ',' + QByteArray::number(integer(out, "pts")) + ',' + QByteArray::number(integer(out, "dts"))
                + ',' + QByteArray::number(on) + '/' + QByteArray::number(od)
                + ',' + QByteArray::number(integer(ip[i], "pts") - integer(ip[i], "dts"))
                + ',' + QByteArray::number(integer(out, "pts") - integer(out, "dts")) + '\n';
        }
    }
    save(reportPath, report);
    const auto as = stream(output, "audio");
    const auto audioTb = as.value("time_base").toString().split('/');
    need(audioTb.size() == 2 && audioTb[0].toLongLong() > 0 && audioTb[1].toLongLong() > 0, QStringLiteral("Brak podstawy audio"));
    const int vi = os.value("index").toInt(-1), ai = as.value("index").toInt(-1);
    long double last = -std::numeric_limits<long double>::infinity(), maxRegression = 0;
    for (const auto value : output.value("packets").toArray()) {
        const auto packet = value.toObject(); const int index = packet.value("stream_index").toInt(-1);
        if (index != vi && index != ai) continue;
        const long double t = static_cast<long double>(integer(packet, "dts"))
            * (index == vi ? on : audioTb[0].toLongLong()) / (index == vi ? od : audioTb[1].toLongLong());
        if (t < last) maxRegression = std::max(maxRegression, last - t);
        need(t + 1e-12L >= last, QStringLiteral("Malejacy globalny DTS A/V")); last = t;
    }
    qInfo() << "PTS-DTS: 300 pakietow, segmenty 0/5 s; max regresja globalnego DTS:" << double(maxRegression);
}

struct CasePaths {
    QString media;
    QString evidence;
    CasePaths() {
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        media = QDir(QString::fromUtf8(HYBRID_OUTPUT_PATH)).filePath(id);
        evidence = QDir(QString::fromUtf8(HYBRID_EVIDENCE_PATH)).filePath(id);
        need(QDir().mkpath(media) && QDir().mkpath(evidence), QStringLiteral("Nie można utworzyć katalogu próby"));
        qInfo().noquote() << "Materiały:" << media << "dowody:" << evidence;
    }
};

core::Project musicProject(int seconds) {
    auto p = append(append(core::Project{}, source(fixture("A.mp4"))), source(fixture("B.mp4")));
    const auto music = source(fixture("music.wav"));
    const auto index = core::defaultStreamIndex(music, core::TrackKind::Music);
    need(index.has_value(), QStringLiteral("Brak strumienia podkładu"));
    p.sources.push_back(music);
    core::Clip clip; clip.sourceId = music.id; clip.streamIndex = *index;
    clip.track = core::TrackKind::Music; clip.outUs = seconds * 1000000LL;
    p.clips.push_back(clip);
    need(core::projectEndUs(p) == seconds * 1000000LL, QStringLiteral("Nieprawidłowy koniec projektu"));
    return p;
}

QList<QByteArray> frameHashes(const QString& file, const QString& log) {
    const auto result = process(QString::fromUtf8(FFMPEG_PATH),
        {"-v", "error", "-xerror", "-nostdin", "-i", file, "-map", "0:v:0", "-pix_fmt", "yuv420p",
         "-fps_mode", "passthrough", "-f", "framemd5", "-"}, log);
    QList<QByteArray> hashes;
    qint64 last = -1;
    for (const auto& line : result.split('\n')) {
        if (line.isEmpty() || line.startsWith('#')) continue;
        const auto fields = line.split(',');
        need(fields.size() == 6, QStringLiteral("Niepoprawny wiersz framemd5"));
        bool ok = false; const auto pts = fields[2].trimmed().toLongLong(&ok);
        need(ok && pts == last + 1, QStringLiteral("Nieciągły PTS zdekodowanego obrazu"));
        last = pts; hashes.append(fields[5].trimmed());
    }
    need(!hashes.isEmpty(), QStringLiteral("Brak zdekodowanych obrazów"));
    return hashes;
}

void auditFrames(const QString& file, const CasePaths& dirs) {
    const auto raw = dirs.media + "/12s-yuv420p.raw";
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", file,
        "-map", "0:v:0", "-pix_fmt", "yuv420p", "-fps_mode", "passthrough", "-f", "rawvideo", "-n", raw},
        dirs.evidence + "/obrazy-12s.txt");
    QFile f(raw); need(f.open(QIODevice::ReadOnly), QStringLiteral("Nie można odczytać obrazów"));
    constexpr int ySize = 640 * 360, chroma = ySize / 4, frameSize = ySize + 2 * chroma;
    need(f.size() == qint64(frameSize) * 360, QStringLiteral("Niepoprawna liczba obrazów 12 s"));
    QByteArray report("indeks,srednia_y,srednia_u,srednia_v,max_odchylenie_czerni\n");
    for (int i = 0; i < 360; ++i) {
        const auto bytes = f.read(frameSize);
        need(bytes.size() == frameSize, QStringLiteral("Niepełny obraz"));
        double mean[3]{}; int maxBlackDeviation = 0;
        for (int j = 0; j < frameSize; ++j) {
            const int plane = j < ySize ? 0 : (j < ySize + chroma ? 1 : 2);
            const int v = static_cast<unsigned char>(bytes[j]);
            mean[plane] += v;
            if (i >= 300) maxBlackDeviation = std::max(maxBlackDeviation, std::abs(v - (plane == 0 ? 16 : 128)));
        }
        mean[0] /= ySize; mean[1] /= chroma; mean[2] /= chroma;
        if (i < 150) need(mean[2] > 170 && mean[1] < 130, QStringLiteral("Błędny czerwony obraz A"));
        else if (i < 300) need(mean[1] > 170 && mean[2] < 150, QStringLiteral("Błędny niebieski obraz B"));
        else need(maxBlackDeviation <= 12, QStringLiteral("Obraz po końcu wideo nie jest czarny"));
        report += QByteArray::number(i) + ',' + QByteArray::number(mean[0]) + ',' + QByteArray::number(mean[1])
            + ',' + QByteArray::number(mean[2]) + ',' + QByteArray::number(maxBlackDeviation) + '\n';
    }
    need(f.atEnd(), QStringLiteral("Nadmiar danych obrazu"));
    save(dirs.evidence + "/obrazy-12s.csv", report);
    f.close();
    need(QFile::remove(raw), QStringLiteral("Nie mozna usunac wlasnego surowego pliku po analizie"));
}

void auditAudio(const QString& file, const CasePaths& dirs, int seconds) {
    const auto pcmPath = dirs.media + QStringLiteral("/%1s.f32le").arg(seconds);
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", file,
        "-map", "0:a:0", "-ac", "2", "-ar", "48000", "-c:a", "pcm_f32le", "-f", "f32le", "-n", pcmPath},
        dirs.evidence + QStringLiteral("/pcm-%1s.txt").arg(seconds));
    QFile f(pcmPath); need(f.open(QIODevice::ReadOnly), QStringLiteral("Nie można odczytać PCM"));
    const auto bytes = f.readAll();
    need(bytes.size() == seconds * 48000 * 8, QStringLiteral("Niepoprawny koniec PCM"));
    std::vector<float> samples(static_cast<std::size_t>(bytes.size() / 4));
    std::memcpy(samples.data(), bytes.constData(), static_cast<std::size_t>(bytes.size()));
    for (float v : samples) need(std::isfinite(v), QStringLiteral("Niepoprawna próbka PCM"));
    QByteArray report("poczatek_probek,kanal,220_hz,440_hz,880_hz\n");
    QList<int> starts{480, 48000, 192000, 240000, 288000, 477920};
    if (seconds == 12) starts.append({10 * 48000 + 4800, 11 * 48000, 12 * 48000 - 2080});
    for (const int start : starts) for (int channel = 0; channel < 2; ++channel) {
        const double music = amplitude(samples, start, 1600, channel, 220);
        const double a = amplitude(samples, start, 1600, channel, 440);
        const double b = amplitude(samples, start, 1600, channel, 880);
        report += QByteArray::number(start) + ',' + QByteArray::number(channel) + ',' + QByteArray::number(music, 'g', 10)
            + ',' + QByteArray::number(a, 'g', 10) + ',' + QByteArray::number(b, 'g', 10) + '\n';
        need(music > .015, QStringLiteral("Brak tonu 220 Hz w podkładzie"));
        if (start < 5 * 48000) need(a > .02 && a > 3 * b, QStringLiteral("Brak tonu 440 Hz w segmencie A"));
        else if (start < 10 * 48000) need(b > .02 && b > 3 * a, QStringLiteral("Brak tonu 880 Hz w segmencie B"));
        else need(a < music * .15 && b < music * .15, QStringLiteral("Po końcu obrazu słychać ton oryginalny"));
    }
    save(dirs.evidence + QStringLiteral("/tony-%1s.csv").arg(seconds), report);
}

void runCase(int seconds) {
    CasePaths dirs;
    const auto p = musicProject(seconds);
    const auto target = dirs.media + QStringLiteral("/wynik-%1s.mp4").arg(seconds);
    RenderSettings settings; settings.mode = RenderMode::Automatic;
    QList<int> progress; int verifications = 0; bool hundredBeforeCommit = false;
    QList<ExportPlan> plans;
    const auto result = RenderJob(p, settings).run(path(target), [&](const fs::path& partial, const RenderResult& expected) {
        ++verifications;
        need(!QFileInfo::exists(target), QStringLiteral("Zatwierdzono przed weryfikacją"));
        return verifyOutput(partial, p.profile, expected);
    }, {}, {}, {}, [&](int value) {
        progress.append(value);
        if (value == 100 && !QFileInfo::exists(target)) hundredBeforeCommit = true;
    }, [&](const ExportPlan& plan, const std::string&) { plans.append(plan); });
    need(verifications == 1 && !hundredBeforeCommit && !progress.isEmpty() && progress.last() == 100,
         QStringLiteral("Błędna weryfikacja lub postęp"));
    for (qsizetype i = 0; i < progress.size(); ++i)
        need(progress[i] >= 0 && progress[i] <= 100 && (i == 0 || progress[i] >= progress[i-1])
             && (i + 1 == progress.size() || progress[i] < 100), QStringLiteral("Nieprawidłowy postęp"));
    need(!plans.isEmpty() && plans.last().video.mode == result.plan.video.mode && plans.last().audio.mode == result.plan.audio.mode
         && plans.last().video.reason == result.plan.video.reason && plans.last().audio.reason == result.plan.audio.reason,
         QStringLiteral("Zgłoszony plan różni się od użytego"));
    need(!result.plan.video.reason.empty() && !result.plan.audio.reason.empty(), QStringLiteral("Brak uzasadnienia planu"));
    need(result.plan.video.canCopy() == (seconds == 10) && !result.plan.audio.canCopy(), QStringLiteral("Błędny plan"));
    need(result.videoFrames == seconds * 30 && result.audioSamples == seconds * 48000, QStringLiteral("Błędne liczniki A/V"));
    need(result.audioEncoderCalls > 0 && result.audioCopiedPackets == 0, QStringLiteral("Dźwięk nie został zakodowany"));
    if (seconds == 10) need(result.videoEncoderCalls == 0 && result.videoCopiedPackets == 300, QStringLiteral("Obraz nie został w pełni skopiowany"));
    else need(result.videoEncoderCalls > 0 && result.videoCopiedPackets == 0, QStringLiteral("Wydłużony obraz nie został wyrenderowany"));
    qInfo() << "Liczniki" << seconds << "s: koder obrazu" << result.videoEncoderCalls
            << "kopie obrazu" << result.videoCopiedPackets << "koder audio" << result.audioEncoderCalls
            << "kopie audio" << result.audioCopiedPackets;
    save(dirs.evidence + "/plan.txt", QByteArray("obraz: ") + QByteArray::fromStdString(result.plan.video.reason)
        + "\ndźwięk: " + QByteArray::fromStdString(result.plan.audio.reason) + "\npostęp: "
        + QByteArray::number(progress.size()) + " zmian\nwywolania kodera obrazu: " + QByteArray::number(result.videoEncoderCalls)
        + "\nskopiowane pakiety obrazu: " + QByteArray::number(result.videoCopiedPackets)
        + "\nwywolania kodera audio: " + QByteArray::number(result.audioEncoderCalls)
        + "\nskopiowane pakiety audio: " + QByteArray::number(result.audioCopiedPackets) + '\n');
    // Kontrola pakietów, czasów i pełne dekodowanie CLI po zatwierdzeniu.
    independent(target, dirs.evidence + QStringLiteral("/audyt-%1s").arg(seconds), seconds * 30, seconds * 48000, dirs.media);
    auditAudio(target, dirs, seconds);
    const auto outputProbe = probeJson(target, dirs.evidence + "/wynik-pakiety-ffprobe.txt");
    for (const QString type : {QStringLiteral("video"), QStringLiteral("audio")}) {
        const auto info = stream(outputProbe, type);
        bool startOk = false, durationOk = false;
        const double start = info.value("start_time").toString().toDouble(&startOk);
        const double duration = info.value("duration").toString().toDouble(&durationOk);
        need(startOk && durationOk && std::abs(start) < 1e-6 && std::abs(duration - seconds) < 1e-6,
             QStringLiteral("Błędny początek lub koniec strumienia ") + type);
    }
    if (seconds == 10) {
        auto expected = frameHashes(fixture("A.mp4"), dirs.evidence + "/a-framemd5.txt");
        const auto b = frameHashes(fixture("B.mp4"), dirs.evidence + "/b-framemd5.txt");
        need(expected.size() == 150 && b.size() == 150, QStringLiteral("Błędne wejściowe klatki"));
        expected.append(b);
        const auto inputA = probeJson(fixture("A.mp4"), dirs.evidence + "/a-ffprobe.txt");
        const auto inputB = probeJson(fixture("B.mp4"), dirs.evidence + "/b-ffprobe.txt");
        videoAudit(outputProbe, 300);
        pairVideoTimes(inputA, inputB, outputProbe, dirs.evidence + "/pts-dts.csv");
        need(frameHashes(target, dirs.evidence + "/wynik-framemd5.txt") == expected,
             QStringLiteral("Zmieniona kolejność lub zawartość 300 obrazów"));
    } else {
        need(frameHashes(target, dirs.evidence + "/wynik-12s-framemd5.txt").size() == 360,
             QStringLiteral("Błędne PTS lub liczba obrazów 12 s"));
        auditFrames(target, dirs);
    }
    need(QDir(dirs.media).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty(), QStringLiteral("Pozostał plik tymczasowy"));
}

void runHybridFallback() {
    CasePaths dirs;
    const auto p = musicProject(10);
    const auto target = dirs.media + "/fallback-hybrid.mp4";
    RenderSettings settings; settings.mode = RenderMode::Automatic; settings.rejectCopyAfterPackets = 20;
    QList<ExportPlan> plans; QList<QString> reasons; QList<int> progress;
    int verifies = 0; bool hundredBeforeCommit = false;
    const auto result = RenderJob(p, settings).run(path(target), [&](const fs::path& partial, const RenderResult& expected) {
        ++verifies; return verifyOutput(partial, p.profile, expected);
    }, {}, {}, {}, [&](int value) {
        progress.append(value);
        if (value == 100 && !QFileInfo::exists(target)) hundredBeforeCommit = true;
    }, [&](const ExportPlan& plan, const std::string& reason) {
        plans.append(plan); reasons.append(QString::fromStdString(reason));
    });
    need(plans.size() >= 2 && plans.first().video.canCopy() && !plans.first().audio.canCopy(),
         QStringLiteral("Brak pierwotnego planu hybrydowego"));
    need(!plans.last().video.canCopy() && !plans.last().audio.canCopy()
         && !result.plan.video.canCopy() && !result.plan.audio.canCopy(), QStringLiteral("Brak planu pelnego renderu po ponowieniu"));
    const auto fallback = QString::fromStdString(result.fallbackReason);
    need(fallback.contains("DTS") && fallback.contains("PTS") && reasons.last() == fallback,
         QStringLiteral("Brak przyczyny ponowienia DTS/PTS w planChanged"));
    need(result.attemptPaths.size() == 2 && result.attemptPaths[0] != result.attemptPaths[1], QStringLiteral("Brak dwoch roznych prob"));
    for (const auto& partial : result.attemptPaths) need(!fs::exists(partial), QStringLiteral("Pozostal plik proby"));
    need(result.videoCopiedPackets == 20 && result.audioCopiedPackets == 0 && result.videoEncoderCalls == 300
         && result.audioEncoderCalls > 0 && result.videoFrames == 300 && result.audioSamples == 480000,
         QStringLiteral("Bledne liczniki po ponowieniu hybrydy"));
    need(verifies == 1 && !hundredBeforeCommit && !progress.isEmpty() && progress.last() == 100, QStringLiteral("Bledne verify/postep ponowienia"));
    for (qsizetype i = 0; i < progress.size(); ++i)
        need(progress[i] >= 0 && progress[i] <= 100 && (i == 0 || progress[i] >= progress[i-1])
             && (i + 1 == progress.size() || progress[i] < 100), QStringLiteral("Niemonotoniczny postęp ponowienia"));
    qInfo().noquote() << "Fallback hybrydowy:" << fallback << "kopia wideo" << result.videoCopiedPackets
                      << "kodery wideo/audio" << result.videoEncoderCalls << result.audioEncoderCalls;
    save(dirs.evidence + "/fallback-plan.txt", QByteArray("powod: ") + fallback.toUtf8()
         + "\nkopie obrazu: " + QByteArray::number(result.videoCopiedPackets)
         + "\nkoder obrazu: " + QByteArray::number(result.videoEncoderCalls)
         + "\nkoder audio: " + QByteArray::number(result.audioEncoderCalls) + '\n');
    independent(target, dirs.evidence + "/fallback-audyt", 300, 480000, dirs.media);
    auditAudio(target, dirs, 10);
    need(frameHashes(target, dirs.evidence + "/fallback-frames.txt").size() == 300, QStringLiteral("Niepelny obraz po ponowieniu"));
    need(QDir(dirs.media).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty(), QStringLiteral("Pozostal partial"));
}
}

class HybridTest : public QObject {
    Q_OBJECT
private slots:
    void engine() { try { runCase(10); runCase(12); runHybridFallback(); } catch (const std::exception& e) { QFAIL(e.what()); } }
    void diskFailure() { try {
        CasePaths dirs;
        for (int seconds : {10, 12}) {
            const auto project = musicProject(seconds);
            const auto target = dirs.media + QStringLiteral("/brak-miejsca-%1s.mp4").arg(seconds);
            RenderSettings settings; settings.mode = RenderMode::Automatic;
            bool verified = false, failed = false;
            try {
                static_cast<void>(RenderJob(project, settings).run(path(target),
                    [&](const fs::path& partial, const RenderResult& expected) {
                        verified = true; return verifyOutput(partial, project.profile, expected);
                    }, {}, OutputOptions{100, false}));
            } catch (const OutputError& error) {
                failed = true;
                need(error.windowsCode() == 112, QStringLiteral("Niewłaściwy kod błędu dysku"));
            }
            QVERIFY(failed); QVERIFY(!verified); QVERIFY(!QFileInfo::exists(target));
            QVERIFY(QDir(dirs.media).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty());
        }
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void window();
};

void HybridTest::window() { try {
    CasePaths dirs;
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto* controller = window->findChild<app::ExportController*>(QStringLiteral("exportController"));
    QVERIFY(controller);
    const auto visibleText = [](QQuickItem* root, const QString& expected, const auto& self) -> bool {
        if (!root || !root->isVisible()) return false;
        if (root->property("text").toString().contains(expected, Qt::CaseInsensitive)
            && root->width() > 0 && root->height() > 0) return true;
        for (auto* child : root->childItems()) if (self(child, expected, self)) return true;
        return false;
    };
    const auto findNamed = [](QQuickItem* root, const QString& name, const auto& self) -> QQuickItem* {
        if (!root) return nullptr;
        if (root->objectName() == name) return root;
        for (auto* child : root->childItems()) if (auto* found = self(child, name, self)) return found;
        return nullptr;
    };
    for (int seconds : {10, 12}) {
        const auto p = musicProject(seconds);
        const auto target = dirs.media + QStringLiteral("/okno-%1s.mp4").arg(seconds);
        QList<int> progress; bool observedBusy = false, observedVerify = false;
        const auto connection = QObject::connect(controller, &app::ExportController::changed, controller, [&] {
            progress.append(controller->progress());
            observedBusy |= controller->busy();
            observedVerify |= controller->state() == app::ExportController::Verifying;
        });
        controller->setEncoderChoice(app::ExportController::Cpu);
        QVERIFY(controller->startSnapshot(p, QUrl::fromLocalFile(target), {}, app::ExportController::Cpu));
        QTRY_VERIFY_WITH_TIMEOUT(!controller->busy(), 300000);
        QObject::disconnect(connection);
        QCOMPARE(controller->state(), app::ExportController::Succeeded);
        QCOMPARE(controller->progress(), 100);
        QVERIFY(observedBusy); QVERIFY(observedVerify);
        QVERIFY(!progress.isEmpty());
        for (qsizetype i = 0; i < progress.size(); ++i) {
            QVERIFY(progress[i] >= 0 && progress[i] <= 100);
            if (i) QVERIFY(progress[i] >= progress[i-1]);
        }
        const auto mode = controller->exportMode(), video = controller->videoPlan(), audio = controller->audioPlan();
        QVERIFY(!mode.trimmed().isEmpty()); QVERIFY(!video.trimmed().isEmpty()); QVERIFY(!audio.trimmed().isEmpty());
        QVERIFY(video != audio);
        const auto expectedPlan = ExportPlanner::plan(p);
        QCOMPARE(expectedPlan.video.canCopy(), seconds == 10);
        QVERIFY(!expectedPlan.audio.canCopy());
        QVERIFY(video.contains(QString::fromStdString(expectedPlan.video.reason)));
        QVERIFY(audio.contains(QString::fromStdString(expectedPlan.audio.reason)));
        QCOMPARE(mode, seconds == 10 ? QStringLiteral("Kopia obrazu z miksem audio") : QStringLiteral("Pełny render CPU"));
        auto* status = findNamed(window->contentItem(), QStringLiteral("exportStatus"), findNamed);
        auto* messageItem = findNamed(window->contentItem(), QStringLiteral("exportMessage"), findNamed);
        auto* modeItem = findNamed(window->contentItem(), QStringLiteral("exportMode"), findNamed);
        auto* videoItem = findNamed(window->contentItem(), QStringLiteral("exportVideoPlan"), findNamed);
        auto* audioItem = findNamed(window->contentItem(), QStringLiteral("exportAudioPlan"), findNamed);
        QVERIFY(status && messageItem && modeItem && videoItem && audioItem);
        QTRY_VERIFY_WITH_TIMEOUT(!status->property("detailsExpanded").toBool(), 5000);
        for (auto* item : {messageItem, modeItem, videoItem, audioItem}) {
            QVERIFY(item->isVisible()); QVERIFY(item->width() > 0 && item->height() > 0);
            QVERIFY(!item->property("text").toString().trimmed().isEmpty());
        }
        QTest::qWait(150);
        auto beforeDetails = window->grabWindow(); QVERIFY(!beforeDetails.isNull());
        QVERIFY(beforeDetails.save(dirs.media + QStringLiteral("/okno-przed-szczegolami-%1s.png").arg(seconds)));
        auto* button = findNamed(window->contentItem(), QStringLiteral("exportDetailsButton"), findNamed);
        QVERIFY(button && button->isVisible() && button->isEnabled());
        const auto point = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(0, 0), window->size()).contains(point));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
        QTRY_VERIFY_WITH_TIMEOUT(status->property("detailsExpanded").toBool(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleText(window->contentItem(), mode, visibleText), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleText(window->contentItem(), video, visibleText), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleText(window->contentItem(), audio, visibleText), 5000);
        auto* details = findNamed(window->contentItem(), QStringLiteral("exportDetails"), findNamed);
        auto* detailsText = findNamed(window->contentItem(), QStringLiteral("exportDetailsText"), findNamed);
        QVERIFY(details && detailsText);
        QTRY_VERIFY_WITH_TIMEOUT(detailsText->hasActiveFocus(), 5000);
        QTest::qWait(150);
        const auto screenshot = window->grabWindow(); QVERIFY(!screenshot.isNull());
        QVERIFY(screenshot.save(dirs.media + QStringLiteral("/okno-szczegoly-poczatek-%1s.png").arg(seconds)));
        auto* flick = qobject_cast<QQuickItem*>(details->property("contentItem").value<QObject*>());
        QVERIFY(flick);
        const qreal beforeY = flick->property("contentY").toReal();
        const qreal maxY = qMax(qreal(0), flick->property("contentHeight").toReal() - flick->height());
        QTest::keyClick(window, Qt::Key_End, Qt::ControlModifier);
        const auto reportText = detailsText->property("text").toString();
        QTRY_COMPARE_WITH_TIMEOUT(detailsText->property("cursorPosition").toInt(), reportText.size(), 5000);
        if (maxY > 1) QTRY_VERIFY_WITH_TIMEOUT(flick->property("contentY").toReal() > beforeY + 0.5, 5000);
        qInfo() << "Szczegoly" << seconds << "s: przewiniecie" << beforeY << "->" << flick->property("contentY").toReal() << "zakres" << maxY;
        QTest::qWait(150);
        const auto bottom = window->grabWindow(); QVERIFY(!bottom.isNull());
        QVERIFY(bottom.save(dirs.media + QStringLiteral("/okno-szczegoly-koniec-%1s.png").arg(seconds)));
        QTest::keyClick(window, Qt::Key_Home, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(detailsText->property("cursorPosition").toInt(), 0, 5000);
        if (maxY > 1) QTRY_VERIFY_WITH_TIMEOUT(flick->property("contentY").toReal() <= 0.5, 5000);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!status->property("detailsExpanded").toBool(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), 5000);
        for (auto* item : {messageItem, modeItem, videoItem, audioItem}) QVERIFY(item->isVisible());
        save(dirs.evidence + QStringLiteral("/okno-plan-%1s.txt").arg(seconds),
             mode.toUtf8() + '\n' + video.toUtf8() + '\n' + audio.toUtf8() + '\n' + controller->details().toUtf8());
        independent(target, dirs.evidence + QStringLiteral("/okno-audyt-%1s").arg(seconds), seconds * 30, seconds * 48000, dirs.media);
        auditAudio(target, dirs, seconds);
        if (seconds == 12) auditFrames(target, dirs);
        else {
            auto hashes = frameHashes(fixture("A.mp4"), dirs.evidence + "/okno-a-framemd5.txt");
            hashes.append(frameHashes(fixture("B.mp4"), dirs.evidence + "/okno-b-framemd5.txt"));
            QCOMPARE(hashes.size(), 300);
            QVERIFY(frameHashes(target, dirs.evidence + "/okno-wynik-framemd5.txt") == hashes);
        }
    }
    // Osobna instancja prawdziwego komponentu nie zmienia powiazania raportu
    // kontrolera w glownym oknie i zapewnia tresc wyzsza od widocznego pola.
    {
        QString report;
        for (int i = 0; i < 40; ++i)
            report += QStringLiteral("Wiersz %1 — szczegóły obrazu i dźwięku: zażółć gęślą, pełne informacje o eksporcie.\n").arg(i, 2, 10, QLatin1Char('0'));
        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qt/qml/Montaz/ExportDetails.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QVariantMap properties{{QStringLiteral("report"), report}, {QStringLiteral("textColor"), QColor(Qt::white)},
                               {QStringLiteral("borderColor"), QColor(Qt::gray)}};
        auto* longView = qobject_cast<QQuickItem*>(component.createWithInitialProperties(properties));
        QVERIFY2(longView, qPrintable(component.errorString()));
        longView->setParent(window->contentItem()); longView->setParentItem(window->contentItem());
        longView->setX(180); longView->setY(100); longView->setWidth(530); longView->setHeight(130); longView->setZ(10000);
        auto* textItem = findNamed(longView, QStringLiteral("exportDetailsText"), findNamed); QVERIFY(textItem);
        auto* longFlick = qobject_cast<QQuickItem*>(longView->property("contentItem").value<QObject*>()); QVERIFY(longFlick);
        QTRY_VERIFY_WITH_TIMEOUT(longFlick->height() > 0 && longFlick->property("contentHeight").toReal() > longFlick->height() + 20, 5000);
        QTest::qWait(150);
        textItem->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(textItem->hasActiveFocus(), 5000);
        QTest::keyClick(window, Qt::Key_Home, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(textItem->property("cursorPosition").toInt(), 0, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(longFlick->property("contentY").toReal() <= 0.5, 5000);
        const auto topShot = window->grabWindow(); QVERIFY(!topShot.isNull());
        QVERIFY(topShot.save(dirs.media + "/dlugi-raport-poczatek.png"));
        QTest::keyClick(window, Qt::Key_End, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(textItem->property("cursorPosition").toInt(), report.size(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(longFlick->property("contentY").toReal() > 20, 5000);
        const auto caret = textItem->property("cursorRectangle").toRectF();
        const auto caretAtBottom = textItem->mapToItem(longFlick, caret.center());
        QVERIFY2(caretAtBottom.y() >= 0 && caretAtBottom.y() <= longFlick->height(), "Koniec raportu poza widocznym obszarem");
        const auto endShot = window->grabWindow(); QVERIFY(!endShot.isNull());
        QVERIFY(endShot.save(dirs.media + "/dlugi-raport-koniec.png"));
        const auto bottomY = longFlick->property("contentY").toReal();
        QTest::keyClick(window, Qt::Key_Home, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(textItem->property("cursorPosition").toInt(), 0, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(longFlick->property("contentY").toReal() < bottomY - 20, 5000);
        const auto topCaret = textItem->mapToItem(longFlick, textItem->property("cursorRectangle").toRectF().center());
        QVERIFY2(topCaret.y() >= 0 && topCaret.y() <= longFlick->height(), "Poczatek raportu poza widocznym obszarem");
        qInfo() << "Dlugi raport: dlugosc" << report.size() << "dol" << bottomY << "powrot" << longFlick->property("contentY").toReal();
        delete longView;
    }
    // Dłuższy rzeczywisty render umożliwia zarejestrowanie stanu w toku.
    auto longProject = musicProject(12);
    const auto a = source(fixture("A.mp4"));
    for (int i = 0; i < 8; ++i) longProject = append(longProject, a);
    for (auto& clip : longProject.clips)
        if (clip.track == core::TrackKind::Video) clip.effects.grayscale = true;
    const auto longTarget = dirs.media + "/dlugi-anulowany.mp4";
    QVERIFY(controller->startSnapshot(longProject, QUrl::fromLocalFile(longTarget)));
    QTRY_VERIFY_WITH_TIMEOUT(controller->busy() && controller->progress() > 0, 30000);
    QVERIFY(controller->busy());
    auto* runningStatus = findNamed(window->contentItem(), QStringLiteral("exportStatus"), findNamed);
    auto* runningMode = findNamed(window->contentItem(), QStringLiteral("exportMode"), findNamed);
    auto* runningVideo = findNamed(window->contentItem(), QStringLiteral("exportVideoPlan"), findNamed);
    auto* runningAudio = findNamed(window->contentItem(), QStringLiteral("exportAudioPlan"), findNamed);
    QVERIFY(runningStatus && runningMode && runningVideo && runningAudio);
    for (auto* item : {runningMode, runningVideo, runningAudio}) {
        QTRY_VERIFY_WITH_TIMEOUT(item->isVisible() && !item->property("text").toString().isEmpty(), 5000);
    }
    const auto inProgress = window->grabWindow();
    QVERIFY(!inProgress.isNull());
    QVERIFY(inProgress.save(dirs.media + "/okno-eksport-w-toku.png"));
    QVERIFY(controller->busy());
    controller->cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!controller->busy(), 300000);
    QCOMPARE(controller->state(), app::ExportController::Cancelled);
    QVERIFY(!QFileInfo::exists(longTarget));
    QVERIFY(QDir(dirs.media).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty());
    QTest::qWait(150);
    const auto cancelledShot = window->grabWindow(); QVERIFY(!cancelledShot.isNull());
    QVERIFY(cancelledShot.save(dirs.media + "/okno-anulowano.png"));
} catch (const std::exception& e) { QFAIL(e.what()); } }

QTEST_MAIN(HybridTest)
#include "tst_hybrid.moc"
