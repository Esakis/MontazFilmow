#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"

#include <QCryptographicHash>
#include <QSet>
#include <stop_token>

using namespace montaz;
using namespace montaz::exporting;

namespace {
QString dirFor(const QString& root, const QString& id) {
    const auto dir = QDir(root).filePath(id);
    need(QDir().mkpath(dir), QStringLiteral("Cannot create test directory: ") + dir);
    return dir;
}
QJsonObject probeJson(const QString& file, const QString& log) {
    const auto bytes = process(QString::fromUtf8(FFPROBE_PATH),
        {"-v", "error", "-show_streams", "-show_packets", "-of", "json", file}, log);
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(bytes, &err);
    need(err.error == QJsonParseError::NoError && doc.isObject(), QStringLiteral("Invalid ffprobe JSON"));
    return doc.object();
}
QList<QByteArray> frames(const QString& file, const QString& log) {
    const auto bytes = process(QString::fromUtf8(FFMPEG_PATH),
        {"-v", "error", "-xerror", "-nostdin", "-i", file, "-map", "0:v:0", "-pix_fmt", "yuv420p",
         "-fps_mode", "passthrough", "-f", "framemd5", "-"}, log);
    QList<QByteArray> hashes;
    qint64 firstPts = 0, previousPts = 0, step = 0;
    for (const auto& line : bytes.split('\n')) {
        if (line.isEmpty() || line.startsWith('#')) continue;
        const auto cols = line.split(',');
        need(cols.size() == 6, QStringLiteral("Invalid framemd5 row"));
        bool ok = false;
        const auto pts = cols[2].trimmed().toLongLong(&ok);
        need(ok, QStringLiteral("Invalid decoded frame PTS"));
        if (hashes.isEmpty()) firstPts = pts;
        else if (hashes.size() == 1) { step = pts - previousPts; need(step > 0, QStringLiteral("Non-increasing frame PTS")); }
        else need(pts - previousPts == step, QStringLiteral("Discontinuous decoded frame PTS"));
        previousPts = pts;
        hashes.append(cols.last().trimmed());
    }
    need(!hashes.isEmpty() && firstPts == 0, QStringLiteral("No decoded frames or nonzero start PTS"));
    return hashes;
}
QByteArray pcm(const QString& file, const QString& out, const QString& log) {
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", file,
        "-map", "0:a:0", "-ac", "2", "-ar", "48000", "-c:a", "pcm_f32le", "-f", "f32le", "-n", out}, log);
    QFile f(out); need(f.open(QIODevice::ReadOnly), QStringLiteral("Cannot read PCM"));
    return f.readAll();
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
void compareVideoTimes(const QJsonObject& before, const QJsonObject& after) {
    const auto a = stream(before, "video"), b = stream(after, "video");
    const auto atb = a.value("time_base").toString().split('/');
    const auto btb = b.value("time_base").toString().split('/');
    need(atb.size() == 2 && btb.size() == 2, QStringLiteral("Missing video time base"));
    const auto an = atb[0].toLongLong(), ad = atb[1].toLongLong();
    const auto bn = btb[0].toLongLong(), bd = btb[1].toLongLong();
    need(an > 0 && ad > 0 && bn > 0 && bd > 0, QStringLiteral("Invalid video time base"));
    const auto ap = packets(before, a.value("index").toInt(-1));
    const auto bp = packets(after, b.value("index").toInt(-1));
    need(ap.size() == 150 && bp.size() == ap.size(), QStringLiteral("Wrong packet count"));
    for (qsizetype i = 0; i < ap.size(); ++i) {
        for (const char* key : {"pts", "dts"}) {
            need(integer(ap[i], key) * an * bd == integer(bp[i], key) * bn * ad,
                 QStringLiteral("Changed PTS/DTS for copied video packet"));
        }
    }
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
void pairTones(const QByteArray& bytes) {
    need(bytes.size() == 480000 * 8, QStringLiteral("Nieprawidlowa liczba probek pary"));
    std::vector<float> samples(static_cast<std::size_t>(bytes.size()/4));
    std::memcpy(samples.data(), bytes.constData(), static_cast<std::size_t>(bytes.size()));
    for (int channel = 0; channel < 2; ++channel) {
        const auto a = amplitude(samples, 238400, 1600, channel, 440), ar = amplitude(samples, 238400, 1600, channel, 880);
        const auto b = amplitude(samples, 240000, 1600, channel, 880), br = amplitude(samples, 240000, 1600, channel, 440);
        qInfo() << "Kanal" << channel << "przed 5s 440/880:" << a << ar << "po 5s 880/440:" << b << br;
        need(a > .02 && a > 3*ar && b > .02 && b > 3*br, QStringLiteral("Niepoprawna zmiana tonu pary"));
    }
}
void audioAudit(const QJsonObject& audit) {
    const auto s = stream(audit, "audio");
    need(s.value("time_base").toString() == "1/48000", QStringLiteral("Unexpected AAC time base"));
    const auto ps = packets(audit, s.value("index").toInt(-1));
    need(ps.size() == 236, QStringLiteral("Expected 236 AAC packets"));
    need(integer(ps.first(), "pts") == -1024 && integer(ps.first(), "dts") == -1024,
         QStringLiteral("Wrong AAC priming timestamps"));
    need(integer(ps.last(), "pts") == 239616, QStringLiteral("Wrong last AAC timestamp"));
    qint64 skip = 0, discard = 0;
    for (const auto side : ps.first().value("side_data_list").toArray()) skip += side.toObject().value("skip_samples").toInt();
    for (const auto side : ps.last().value("side_data_list").toArray()) discard += side.toObject().value("discard_padding").toInt();
    // MP4 may expose the final trim as packet duration instead of discard side data.
    const auto duration = integer(ps.last(), "duration");
    need(skip == 1024 && (discard == 640 || (discard == 0 && duration == 384)), QStringLiteral("Wrong AAC trim"));
    need(239616 + duration - discard == 240000, QStringLiteral("Wrong AAC endpoint"));
}
void noPartial(const QString& dir) {
    need(QDir(dir).entryList({"*.partial.mp4", "*.partial"}, QDir::Files | QDir::Hidden).isEmpty(),
         QStringLiteral("Partial output remains"));
}
}

class RemuxTest : public QObject {
    Q_OBJECT
    QString dir, evidence;
    void prepare() {
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        dir = dirFor(QString::fromUtf8(REMUX_OUTPUT_PATH), id);
        evidence = dirFor(QString::fromUtf8(REMUX_EVIDENCE_PATH), id);
        qInfo().noquote() << "Materialy:" << dir << "dowody:" << evidence;
    }
    QString generate(const QString& name, const QString& input, const QString& tone) {
        const auto out = dir + '/' + name + ".mp4";
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-f", "lavfi", "-i", input,
            "-f", "lavfi", "-i", "sine=frequency=" + tone + ":sample_rate=48000:duration=5",
            "-c:v", "libx264", "-pix_fmt", "yuv420p", "-bf", "2", "-g", "60", "-vf", "setsar=1",
            "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-color_range", "tv",
            "-x264-params", "colorprim=bt709:transfer=bt709:colormatrix=bt709", "-video_track_timescale", "15360",
            "-c:a", "aac", "-ar", "48000", "-ac", "2", "-n", out}, evidence + '/' + name + "-generation.txt");
        return out;
    }
    RenderResult run(const core::Project& p, const QString& target, RenderSettings settings) {
        int verifications = 0; bool hundredBeforeCommit = false; QList<int> progress;
        const auto result = RenderJob(p, settings).run(path(target), [&](const fs::path& partial, const RenderResult& expected) {
            ++verifications;
            return verifyOutput(partial, p.profile, expected);
        }, {}, {}, {}, [&](int value) {
            progress.push_back(value);
            if (value == 100 && !QFileInfo::exists(target)) hundredBeforeCommit = true;
        });
        need(verifications == 1, QStringLiteral("Weryfikator powinien zostac wywolany dokladnie raz"));
        need(!progress.isEmpty() && progress.last() == 100 && !hundredBeforeCommit, QStringLiteral("Bledny postep lub 100 przed commit"));
        for (qsizetype i = 0; i < progress.size(); ++i) {
            need(progress[i] >= 0 && progress[i] <= 100 && (i == 0 || progress[i] >= progress[i-1]), QStringLiteral("Niemonotoniczny postęp"));
            if (i + 1 < progress.size()) need(progress[i] < 100, QStringLiteral("Przedwczesne 100 procent"));
        }
        qInfo() << "Weryfikacje:" << verifications << "postep:" << progress;
        qInfo() << "Wynik:" << target << "video encoder:" << result.videoEncoderCalls
                << "audio encoder:" << result.audioEncoderCalls << "video copied:" << result.videoCopiedPackets
                << "audio copied:" << result.audioCopiedPackets << "fallback:" << QString::fromStdString(result.fallbackReason);
        for (const auto& attempt : result.attemptPaths) qInfo().noquote() << "Proba:" << QString::fromStdWString(attempt.wstring());
        return result;
    }
    void pairCase(bool motion, bool useFixtures = false) {
        prepare();
        const auto a = useFixtures ? fixture("A.mp4") : generate("a", motion ? "testsrc2=s=640x360:r=30:d=5" : "color=c=red:s=640x360:r=30:d=5", "440");
        const auto b = useFixtures ? fixture("B.mp4") : generate("b", motion ? "testsrc2=s=640x360:r=30:d=5,hflip" : "color=c=blue:s=640x360:r=30:d=5", "880");
        const auto p = append(append(core::Project{}, source(a)), source(b));
        const auto plan = ExportPlanner::plan(p);
        QVERIFY(plan.video.canCopy()); QVERIFY(!plan.audio.canCopy());
        const auto target = dir + "/output.mp4";
        RenderSettings settings; settings.mode = RenderMode::Automatic;
        const auto result = run(p, target, settings);
        QVERIFY(result.plan.video.canCopy()); QVERIFY(!result.plan.audio.canCopy());
        QCOMPARE(result.videoEncoderCalls, std::uint64_t(0)); QVERIFY(result.audioEncoderCalls > 0);
        QCOMPARE(result.videoCopiedPackets, std::uint64_t(300));
        QCOMPARE(result.videoFrames, std::int64_t(300)); QCOMPARE(result.audioSamples, std::int64_t(480000));
        auto expected = frames(a, evidence + "/a-frames.txt");
        const auto second = frames(b, evidence + "/b-frames.txt");
        QCOMPARE(expected.size(), 150); QCOMPARE(second.size(), 150);
        if (motion) {
            QSet<QByteArray> ua, ub; for (const auto& hash : expected) ua.insert(hash); for (const auto& hash : second) ub.insert(hash);
            QVERIFY(ua.size() > 100 && ub.size() > 100); QVERIFY(expected.first() != second.first());
        }
        expected.append(second);
        const auto actual = frames(target, evidence + "/output-frames.txt");
        QCOMPARE(actual.size(), 300); QCOMPARE(actual, expected);
        const auto auditA = probeJson(a, evidence + "/source-a-probe.txt");
        const auto auditB = probeJson(b, evidence + "/source-b-probe.txt");
        const auto auditOut = probeJson(target, evidence + "/output-probe.txt");
        videoAudit(auditOut, 300); pairVideoTimes(auditA, auditB, auditOut, evidence + "/pair-video-timestamps.csv");
        pairTones(pcm(target, dir + "/pair.f32le", evidence + "/pair-pcm.txt"));
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", target,
            "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, evidence + "/output-decode.txt");
        noPartial(dir);
    }
private slots:
    void pairColours() { try { pairCase(false); } catch (const std::exception& e) { QFAIL(e.what()); } }
    void pairMotion() { try { pairCase(true); } catch (const std::exception& e) { QFAIL(e.what()); } }
    void pairFixtures() { try { pairCase(false, true); } catch (const std::exception& e) { QFAIL(e.what()); } }
    void singleFixture() { try {
        prepare(); const auto a = fixture("A.mp4");
        const auto p = append(core::Project{}, source(a)); const auto plan = ExportPlanner::plan(p);
        QVERIFY(plan.video.canCopy()); QVERIFY(plan.audio.canCopy());
        const auto target = dir + "/single.mp4"; RenderSettings settings; settings.mode = RenderMode::Automatic;
        const auto result = run(p, target, settings);
        QVERIFY(result.plan.video.canCopy()); QVERIFY(result.plan.audio.canCopy());
        QCOMPARE(result.videoEncoderCalls, std::uint64_t(0)); QCOMPARE(result.audioEncoderCalls, std::uint64_t(0));
        QCOMPARE(result.videoCopiedPackets, std::uint64_t(150)); QCOMPARE(result.audioCopiedPackets, std::uint64_t(236));
        QCOMPARE(result.videoFrames, std::int64_t(150)); QCOMPARE(result.audioSamples, std::int64_t(240000));
        const auto inputAudit = probeJson(a, evidence + "/source-probe.txt");
        const auto outputAudit = probeJson(target, evidence + "/output-probe.txt");
        audioAudit(inputAudit); audioAudit(outputAudit); videoAudit(outputAudit, 150);
        compareVideoTimes(inputAudit, outputAudit);
        const auto before = frames(a, evidence + "/source-frames.txt");
        const auto after = frames(target, evidence + "/output-frames.txt");
        QCOMPARE(before.size(), 150); QCOMPARE(after, before);
        const auto original = pcm(a, dir + "/source.f32le", evidence + "/source-pcm.txt");
        const auto copied = pcm(target, dir + "/output.f32le", evidence + "/output-pcm.txt");
        QCOMPARE(original.size(), qsizetype(240000 * 8)); QCOMPARE(copied, original);
        noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void encodeVideoCopyAudio() { try {
        prepare(); const auto a = fixture("A.mp4");
        auto p = append(core::Project{}, source(a)); p.profile.width = 320; p.profile.height = 180;
        const auto plan = ExportPlanner::plan(p); QVERIFY(!plan.video.canCopy()); QVERIFY(plan.audio.canCopy());
        const auto target = dir + "/mniejszy-obraz.mp4"; RenderSettings settings; settings.mode = RenderMode::Automatic;
        const auto result = run(p, target, settings);
        QVERIFY(!result.plan.video.canCopy()); QVERIFY(result.plan.audio.canCopy());
        QVERIFY(result.fallbackReason.empty()); QCOMPARE(result.videoEncoderCalls, std::uint64_t(150));
        QCOMPARE(result.audioEncoderCalls, std::uint64_t(0)); QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
        QCOMPARE(result.audioCopiedPackets, std::uint64_t(236));
        QCOMPARE(result.videoFrames, std::int64_t(150)); QCOMPARE(result.audioSamples, std::int64_t(240000));
        const auto audit = probeJson(target, evidence + "/small-output-probe.txt");
        const auto v = stream(audit, "video"); QCOMPARE(v.value("width").toInt(), 320); QCOMPARE(v.value("height").toInt(), 180);
        audioAudit(audit); QCOMPARE(frames(target, evidence + "/small-output-frames.txt").size(), 150);
        const auto original = pcm(a, dir + "/original.f32le", evidence + "/small-source-pcm.txt");
        const auto copied = pcm(target, dir + "/copied.f32le", evidence + "/small-output-pcm.txt");
        QCOMPARE(original.size(), qsizetype(240000 * 8)); QCOMPARE(copied, original);
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", target,
            "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, evidence + "/small-output-decode.txt");
        noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void fallback() { try {
        prepare(); const auto a = fixture("A.mp4"); const auto p = append(core::Project{}, source(a));
        const auto plan = ExportPlanner::plan(p); QVERIFY(plan.video.canCopy()); QVERIFY(plan.audio.canCopy());
        const auto sentinel = dir + "/obcy.txt"; save(sentinel, "untouched");
        RenderSettings settings; settings.mode = RenderMode::Automatic; settings.rejectCopyAfterPackets = 20;
        const auto target = dir + "/fallback.mp4"; const auto result = run(p, target, settings);
        const auto reason = QString::fromStdString(result.fallbackReason);
        QVERIFY2(reason.contains(QStringLiteral("DTS")) && reason.contains(QStringLiteral("PTS")), qPrintable(reason));
        QCOMPARE(result.attemptPaths.size(), std::size_t(2));
        QVERIFY(result.attemptPaths[0] != result.attemptPaths[1]);
        QCOMPARE(result.videoCopiedPackets + result.audioCopiedPackets, std::uint64_t(20));
        QCOMPARE(result.videoFrames, std::int64_t(150)); QCOMPARE(result.audioSamples, std::int64_t(240000));
        QVERIFY(result.videoEncoderCalls > 0); QVERIFY(result.audioEncoderCalls > 0);
        QVERIFY(!result.plan.video.canCopy()); QVERIFY(!result.plan.audio.canCopy());
        for (const auto& attempt : result.attemptPaths) QVERIFY(!fs::exists(attempt));
        QFile foreign(sentinel); QVERIFY(foreign.open(QIODevice::ReadOnly)); QCOMPARE(foreign.readAll(), QByteArray("untouched"));
        const auto decoded = frames(target, evidence + "/fallback-frames.txt"); QCOMPARE(decoded.size(), 150);
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", target,
            "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, evidence + "/fallback-decode.txt");
        const auto fallbackAudit = probeJson(target, evidence + "/fallback-probe.txt");
        need(stream(fallbackAudit, "audio").value("codec_name").toString() == "aac", QStringLiteral("Missing AAC after fallback"));
        const auto audio = pcm(target, dir + "/fallback.f32le", evidence + "/fallback-pcm.txt");
        QCOMPARE(audio.size(), qsizetype(240000 * 8)); noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void diskFailureDoesNotRetry() { try {
        prepare(); const auto p = append(core::Project{}, source(fixture("A.mp4")));
        RenderSettings settings; settings.mode = RenderMode::Automatic;
        exporting::OutputOptions options; options.failAfterBytes = 100;
        bool verified = false, diskFull = false, saw100 = false; QSet<QString> partials;
        const auto target = dir + "/pelny-dysk.mp4";
        try {
            static_cast<void>(RenderJob(p, settings).run(path(target), [&](const fs::path&, const RenderResult&) {
                verified = true; return true;
            }, {}, options, {}, [&](int progress) {
                saw100 |= progress == 100;
                for (const auto& name : QDir(dir).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden)) partials.insert(name);
            }));
        } catch (const exporting::OutputError& e) {
            diskFull = e.windowsCode() == 112; qInfo() << "Awaria dysku, Windows:" << e.windowsCode();
        }
        QVERIFY(diskFull && !verified && !saw100); QVERIFY(!QFileInfo::exists(target));
        QVERIFY(partials.size() <= 1); noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void rejectedVerificationDoesNotRetry() { try {
        prepare(); const auto p = append(core::Project{}, source(fixture("A.mp4")));
        RenderSettings settings; settings.mode = RenderMode::Automatic;
        const auto target = dir + "/odmowa-weryfikacji.mp4";
        int verifications = 0; bool failed = false, saw100 = false; QSet<QString> partials;
        try {
            static_cast<void>(RenderJob(p, settings).run(path(target), [&](const fs::path& partial, const RenderResult& expected) {
                ++verifications; partials.insert(QString::fromStdWString(partial.wstring()));
                need(verifyOutput(partial, p.profile, expected), QStringLiteral("Przed odmowa plik powinien byc poprawny"));
                return false;
            }, {}, {}, {}, [&](int progress) { saw100 |= progress == 100; }));
        } catch (const exporting::OutputError& e) { failed = true; qInfo() << "Odmowa weryfikacji:" << e.what(); }
        QVERIFY(failed && verifications == 1 && partials.size() == 1 && !saw100);
        QVERIFY(!QFileInfo::exists(target)); noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void cancelled() { try {
        prepare(); const auto p = append(core::Project{}, source(fixture("A.mp4")));
        QVERIFY(ExportPlanner::plan(p).video.canCopy());
        RenderSettings settings; settings.mode = RenderMode::Automatic;
        std::stop_source stop; bool requested = false, verified = false, threw = false;
        const auto target = dir + "/cancelled.mp4";
        try {
            static_cast<void>(RenderJob(p, settings).run(path(target), [&](const fs::path&, const RenderResult&) {
                verified = true; return true;
            }, {}, {}, stop.get_token(), [&](int progress) {
                if (progress > 0 && progress < 100) { requested = true; stop.request_stop(); }
            }));
        } catch (const std::exception&) { threw = true; }
        QVERIFY(requested); QVERIFY(threw); QVERIFY(!verified); QVERIFY(!QFile::exists(target)); noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
};
QTEST_GUILESS_MAIN(RemuxTest)
#include "tst_remux.moc"
