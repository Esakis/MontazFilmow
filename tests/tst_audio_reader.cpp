#include "audio/AudioReader.h"
#include "media/Probe.h"

#include <QDir>
#include <QFile>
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
#include <stop_token>
#include <vector>

using namespace montaz;
namespace {
constexpr int rate = 48000;
std::filesystem::path pathOf(const QString &s) { return std::filesystem::path(s.toStdWString()); }

bool run(const QString &program, const QStringList &arguments, QByteArray *out = nullptr)
{
    QProcess p;
    p.start(program, arguments);
    if (!p.waitForStarted(10000) || !p.waitForFinished(60000)) {
        p.kill();
        p.waitForFinished(5000);
        QTest::qFail(qPrintable(program + ": start/timeout"), __FILE__, __LINE__);
        return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        QTest::qFail(qPrintable(program + ": " + QString::fromUtf8(p.readAllStandardError())), __FILE__, __LINE__);
        return false;
    }
    if (out) *out = p.readAllStandardOutput();
    return true;
}

double amplitude(const std::vector<float> &v, double hz)
{
    double re = 0, im = 0;
    const auto n = v.size() / 2;
    for (std::size_t i = 0; i < n; ++i) {
        const double phase = 2 * std::numbers::pi * hz * static_cast<double>(i) / rate;
        re += v[2 * i] * std::cos(phase);
        im -= v[2 * i] * std::sin(phase);
    }
    return n ? 2 * std::hypot(re, im) / static_cast<double>(n) : 0;
}

double peak(const std::vector<float> &v)
{
    double result = 0;
    for (float x : v) result = std::max(result, std::abs(static_cast<double>(x)));
    return result;
}

double maxDiff(const std::vector<float> &a, const std::vector<float> &b)
{
    if (a.size() != b.size()) return std::numeric_limits<double>::infinity();
    double result = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!std::isfinite(a[i]) || !std::isfinite(b[i])) return std::numeric_limits<double>::infinity();
        result = std::max(result, std::abs(static_cast<double>(a[i]) - b[i]));
    }
    return result;
}
}

class AudioReaderTest : public QObject {
    Q_OBJECT
    QString dir;
    QString fixture(const QString &s) const { return QStringLiteral(FIXTURES_PATH) + "/" + s; }
    QString output(const QString &s) const { return dir + "/" + s; }

    QJsonObject inspect(const QString &file)
    {
        QByteArray data;
        if (!run(QStringLiteral(FFPROBE_PATH), {"-v", "error", "-show_streams", "-show_format", "-of", "json", file}, &data)) return {};
        QJsonParseError error;
        auto document = QJsonDocument::fromJson(data, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            QTest::qFail("ffprobe JSON", __FILE__, __LINE__);
            return {};
        }
        return document.object();
    }

    std::vector<float> reference(const QString &file, const QString &name, bool duplicateMono = false)
    {
        const QString raw = output(name + ".f32");
        QStringList args{"-v", "error", "-nostdin", "-n", "-i", file, "-map", "0:a:0", "-vn"};
        if (duplicateMono) args << "-af" << "pan=stereo|c0=c0|c1=c0";
        args << "-ac" << "2" << "-ar" << "48000" << "-c:a" << "pcm_f32le" << "-f" << "f32le" << raw;
        if (!run(QStringLiteral(FFMPEG_PATH), args)) return {};
        QFile f(raw);
        if (!f.open(QIODevice::ReadOnly)) { QTest::qFail("reference open", __FILE__, __LINE__); return {}; }
        const QByteArray bytes = f.readAll();
        if (bytes.isEmpty() || bytes.size() % 8 != 0) { QTest::qFail("reference size", __FILE__, __LINE__); return {}; }
        std::vector<float> result(static_cast<std::size_t>(bytes.size()) / sizeof(float));
        std::memcpy(result.data(), bytes.constData(), static_cast<std::size_t>(bytes.size()));
        qInfo("CLI %s: %zu stereo frames", qPrintable(name), result.size() / 2);
        return result;
    }

private slots:
    void initTestCase()
    {
        QCOMPARE(audio::AudioReader::sampleRate, rate);
        QCOMPARE(audio::AudioReader::channelCount, 2);
        dir = QStringLiteral(AUDIO_READER_OUTPUT_PATH) + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QDir().mkpath(dir));
        qInfo("T21 output: %s", qPrintable(dir));
        // The frequency changes every half second, so incorrect seeks cannot match a periodic tone.
        const QString signal = "aevalsrc=0.2*sin(2*PI*(220*t+115*t*t)):s=44100:d=4";
        QVERIFY(run(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", signal,
                    "-ac", "1", "-ar", "44100", "-c:a", "libmp3lame", output("sweep.mp3")}));
        QVERIFY(run(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "color=c=black:s=64x64:r=25:d=4",
                    "-itsoffset", "0.5", "-f", "lavfi", "-i", signal, "-map", "0:v", "-map", "1:a", "-c:v", "mpeg4", "-c:a", "aac", "-t", "4", output("delayed.mp4")}));
        QVERIFY(run(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "color=c=black:s=64x64:r=25:d=4",
                    "-f", "lavfi", "-i", signal, "-map", "0:v", "-map", "1:a", "-c:v", "mpeg4", "-c:a", "aac", "-output_ts_offset", "2", "-avoid_negative_ts", "disabled", output("offset.mp4")}));
    }

    void tones_data()
    {
        QTest::addColumn<QString>("file"); QTest::addColumn<int>("hz");
        QTest::newRow("AAC A") << QStringLiteral("A.mp4") << 440;
        QTest::newRow("AAC B") << QStringLiteral("B.mp4") << 880;
        QTest::newRow("WAV") << QStringLiteral("music.wav") << 220;
    }
    void tones()
    {
        QFETCH(QString, file); QFETCH(int, hz);
        audio::AudioReader reader;
        const auto opened = reader.open(pathOf(fixture(file)));
        QVERIFY2(bool(opened), opened.error.c_str()); QVERIFY(reader.hasAudio());
        auto block = reader.read(2 * rate, rate);
        QVERIFY2(bool(block), block.error.c_str()); QCOMPARE(block.samples.size(), std::size_t(rate * 2));
        const double signal = amplitude(block.samples, hz), off = amplitude(block.samples, hz + 37);
        qInfo("%s Hz=%d magnitude=%.8f off=%.8f frames=%zu", qPrintable(file), hz, signal, off, block.samples.size()/2);
        QVERIFY(signal > 0.02); QVERIFY(signal > 20 * off);
        auto ref = reference(fixture(file), file);
        QVERIFY(ref.size() >= std::size_t(6 * rate));
        const std::vector<float> slice(ref.begin() + 4 * rate, ref.begin() + 6 * rate);
        const double diff = maxDiff(block.samples, slice);
        qInfo("CLI max difference %.9g", diff); QVERIFY(diff < 0.003);
    }

    void seekAndResample()
    {
        const auto metadata = inspect(output("sweep.mp3"));
        const auto streams = metadata.value("streams").toArray(); QVERIFY(!streams.isEmpty());
        QCOMPARE(streams.first().toObject().value("sample_rate").toString(), QStringLiteral("44100"));
        QCOMPARE(streams.first().toObject().value("channels").toInt(), 1);
        const auto ref = reference(output("sweep.mp3"), "mp3-reference", true);
        const auto defaultMix = reference(output("sweep.mp3"), "mp3-default-stereo");
        QVERIFY(ref.size() >= std::size_t(4 * rate * 2));
        QCOMPARE(defaultMix.size(), ref.size());
        double policyDiff = 0;
        for (std::size_t i = 0; i < ref.size(); i += 2) {
            policyDiff = std::max(policyDiff, std::abs(double(ref[i] - ref[i+1])));
            policyDiff = std::max(policyDiff, std::abs(double(defaultMix[i]) - double(ref[i]) / std::sqrt(2.0)));
        }
        qInfo("Mono policy: CLI default versus duplicate/sqrt(2) max=%.9g", policyDiff);
        QVERIFY(policyDiff < 0.00005);
        audio::AudioReader r; QVERIFY(bool(r.open(pathOf(output("sweep.mp3")))));
        const auto full = r.read(0, 4 * rate); QVERIFY2(bool(full), full.error.c_str());
        QCOMPARE(full.samples.size(), std::size_t(8 * rate));
        const std::vector<float> cli(ref.begin(), ref.begin() + full.samples.size());
        const double wholeDiff = maxDiff(full.samples, cli);
        qInfo("MP3 continuous vs CLI max=%.9g", wholeDiff); QVERIFY(wholeDiff < 0.003);
        struct Range { int start; int count; };
        for (const auto range : {Range{120000, 701}, Range{2000, 31}, Range{170000, 1024}, Range{0, 257}, Range{191900, 200}, Range{47999, 2}, Range{72000, 13}}) {
            const auto part = r.read(range.start, range.count); QVERIFY2(bool(part), part.error.c_str());
            QCOMPARE(part.samples.size(), std::size_t(range.count * 2));
            std::vector<float> expected(range.count * 2, 0.0f);
            for (int i = 0; i < range.count && range.start + i < 4 * rate; ++i) {
                expected[2*i] = full.samples[2*(range.start+i)]; expected[2*i+1] = full.samples[2*(range.start+i)+1];
            }
            const double diff = maxDiff(part.samples, expected);
            qInfo("seek %d + %d max=%.9g", range.start, range.count, diff); QVERIFY(diff < 0.003);
        }
    }

    void boundariesAndCancellation()
    {
        audio::AudioReader r;
        QVERIFY(bool(r.open(pathOf(fixture("A.mp4"))))); QVERIFY(r.hasAudio());
        const auto probe = media::probe(pathOf(fixture("A.mp4"))); QVERIFY(bool(probe));
        int audioIndex = -1;
        for (const auto &s : probe.source.streams) if (s.kind == core::StreamKind::Audio) { audioIndex = s.index; break; }
        QVERIFY(audioIndex >= 0);
        auto implicit = r.read(0, 256); QVERIFY(bool(implicit));
        QVERIFY(bool(r.open(pathOf(fixture("A.mp4")), audioIndex)));
        auto explicitRead = r.read(0, 256); QVERIFY(bool(explicitRead)); QVERIFY(maxDiff(implicit.samples, explicitRead.samples) < 0.00001);
        std::vector<float> odd(3, 5); QCOMPARE(r.readInto(0, odd).status, audio::AudioReadStatus::Error);
        std::vector<float> buffer(32, 5); const auto into = r.readInto(100, buffer); QVERIFY2(bool(into), into.error.c_str());
        const auto normal = r.read(100, 16); QVERIFY(bool(normal)); QVERIFY(maxDiff(buffer, normal.samples) < 0.00001);
        const auto neg = r.read(-16, 32); QVERIFY(bool(neg)); QCOMPARE(neg.samples.size(), std::size_t(64));
        const auto start = r.read(0, 16); QVERIFY(bool(start));
        for (int i = 0; i < 32; ++i) QCOMPARE(neg.samples[i], 0.0f);
        QVERIFY(maxDiff(std::vector<float>(neg.samples.begin()+32, neg.samples.end()), start.samples) < 0.00001);
        const auto empty = r.read(0, 0); QVERIFY(bool(empty)); QVERIFY(empty.samples.empty());
        const auto before = r.read(std::numeric_limits<std::int64_t>::min(), 4); QVERIFY(bool(before)); QCOMPARE(peak(before.samples), 0.0);
        const auto after = r.read(std::numeric_limits<std::int64_t>::max()-4, 4); QVERIFY(bool(after)); QCOMPARE(peak(after.samples), 0.0);
        const auto overflow = r.read(std::numeric_limits<std::int64_t>::max()-1, 4);
        QVERIFY(overflow.status == audio::AudioReadStatus::Error || (bool(overflow) && overflow.samples.size() == 8 && peak(overflow.samples) == 0.0));
        std::stop_source request; request.request_stop();
        QCOMPARE(r.read(0, 100, request.get_token()).status, audio::AudioReadStatus::Cancelled);
        QCOMPARE(r.readInto(0, buffer, request.get_token()).status, audio::AudioReadStatus::Cancelled);
        QVERIFY(!bool(r.open(pathOf(fixture("A.mp4")), -1))); QVERIFY(!r.hasAudio());
        QVERIFY(!bool(r.open(pathOf(output("missing.mp4"))))); QVERIFY(!r.hasAudio());
        QVERIFY(bool(r.open(pathOf(fixture("silent.mp4"))))); QVERIFY(!r.hasAudio());
        const auto silence = r.read(0, 512); QVERIFY(bool(silence)); QCOMPARE(silence.samples.size(), std::size_t(1024)); QCOMPARE(peak(silence.samples), 0.0);
        std::stop_source shutdown; shutdown.request_stop();
        QVERIFY(!bool(r.openInterruptibly(pathOf(fixture("A.mp4")), std::nullopt, shutdown.get_token()))); QVERIFY(!r.hasAudio());
        QVERIFY(!bool(r.openInterruptibly(pathOf(fixture("A.mp4")), std::nullopt, {}, request.get_token()))); QVERIFY(!r.hasAudio());
        std::stop_source liveShutdown;
        QVERIFY(bool(r.openInterruptibly(pathOf(fixture("A.mp4")), std::nullopt, liveShutdown.get_token())));
        liveShutdown.request_stop();
        QCOMPARE(r.read(0, 100).status, audio::AudioReadStatus::Cancelled);
        r.close();
    }

    void timestamps()
    {
        for (const QString &name : {QStringLiteral("delayed.mp4"), QStringLiteral("offset.mp4")}) {
            const QString file = output(name);
            const auto meta = inspect(file);
            double audioStart = -100, videoStart = -100;
            for (const auto &item : meta.value("streams").toArray()) {
                const auto s = item.toObject();
                if (s.value("codec_type").toString() == "audio") audioStart = s.value("start_time").toString().toDouble();
                if (s.value("codec_type").toString() == "video") videoStart = s.value("start_time").toString().toDouble();
            }
            qInfo("%s ffprobe video start=%.6f audio start=%.6f", qPrintable(name), videoStart, audioStart);
            QVERIFY(videoStart > -1); QVERIFY(audioStart > -1);
            if (name == "delayed.mp4") QVERIFY(audioStart - videoStart > 0.4);
            else { QVERIFY(videoStart > 1.5); QVERIFY(audioStart > 1.5); }
            const auto source = media::probe(pathOf(file)); QVERIFY2(bool(source), source.error.c_str());
            qInfo("Probe origin=%lld us", static_cast<long long>(source.source.ptsOriginUs));
            if (name == "offset.mp4") QVERIFY(source.source.ptsOriginUs > 1500000);
            const auto ref = reference(file, name, true);
            QVERIFY(ref.size() > std::size_t(2 * rate * 2));
            audio::AudioReader r; QVERIFY(bool(r.open(pathOf(file))));
            if (name == "delayed.mp4") {
                const auto gap = r.read(0, rate / 4); QVERIFY(bool(gap));
                qInfo("delayed leading peak=%.9g", peak(gap.samples)); QCOMPARE(peak(gap.samples), 0.0);
            }
            const double formatStart = meta.value("format").toObject().value("start_time").toString().toDouble();
            QVERIFY(std::abs(formatStart - std::min(audioStart, videoStart)) < 0.000002);
            const auto relative = static_cast<std::int64_t>(std::ceil((audioStart-formatStart)*rate - 1e-9));
            if (name == "delayed.mp4") QCOMPARE(relative, std::int64_t(22886));
            else QCOMPARE(relative, std::int64_t(0));
            QVERIFY(relative >= 0);
            const auto block = r.read(relative + rate, rate / 2); QVERIFY2(bool(block), block.error.c_str());
            const std::vector<float> expected(ref.begin()+2*rate, ref.begin()+3*rate);
            const double diff = maxDiff(block.samples, expected);
            qInfo("%s reference offset frames=%lld max difference=%.9g", qPrintable(name), static_cast<long long>(relative), diff);
            QVERIFY(diff < 0.006);
            const auto continuous = r.read(0, 3 * rate); QVERIFY(bool(continuous));
            const auto part = r.read(relative + rate, rate / 2); QVERIFY(bool(part));
            const auto first = continuous.samples.begin() + 2 * (relative + rate);
            const std::vector<float> slice(first, first + rate);
            QVERIFY(maxDiff(part.samples, slice) < 0.003);
        }
    }

    void shorterAudioAtVideoEnd()
    {
        const QString file = fixture("t17-numbered-vfr.mp4");
        const auto meta = inspect(file);
        double audioEnd = -1, videoEnd = -1;
        for (const auto &item : meta.value("streams").toArray()) {
            const auto s = item.toObject();
            const double end = s.value("start_time").toString().toDouble() + s.value("duration").toString().toDouble();
            if (s.value("codec_type").toString() == "audio") audioEnd = end;
            if (s.value("codec_type").toString() == "video") videoEnd = end;
        }
        qInfo("T17 ffprobe audio end=%.6f video end=%.6f", audioEnd, videoEnd);
        QVERIFY(std::abs(audioEnd - 6.229333) < 0.000002);
        QVERIFY(std::abs(videoEnd - 6.233333) < 0.000002);
        const auto end = static_cast<std::int64_t>(std::ceil(audioEnd * rate));
        const auto video = static_cast<std::int64_t>(std::ceil(videoEnd * rate));
        QVERIFY(video > end);
        audio::AudioReader r; QVERIFY(bool(r.open(pathOf(file))));
        const auto ref = reference(file, "t17-reference");
        QVERIFY(ref.size() >= static_cast<std::size_t>(end * 2));
        const auto crossing = r.read(end - 256, static_cast<std::size_t>(video - end + 512));
        QVERIFY2(bool(crossing), crossing.error.c_str());
        QCOMPARE(crossing.samples.size(), static_cast<std::size_t>((video - end + 512) * 2));
        const std::vector<float> prior(crossing.samples.begin(), crossing.samples.begin()+512);
        const std::vector<float> expected(ref.begin()+2*(end-256), ref.begin()+2*end);
        const double diff = maxDiff(prior, expected);
        qInfo("T17 last 256 frames vs CLI max=%.9g, peak=%.9g", diff, peak(prior));
        QVERIFY(diff < 0.003); QVERIFY(peak(prior) > 0.001);
        const std::vector<float> tail(crossing.samples.begin()+512, crossing.samples.end());
        qInfo("T17 end frame=%lld video frame=%lld trailing peak=%.9g", static_cast<long long>(end), static_cast<long long>(video), peak(tail));
        QCOMPARE(peak(tail), 0.0);
        const auto beyond = r.read(video + rate, 100); QVERIFY(bool(beyond)); QCOMPARE(peak(beyond.samples), 0.0);
    }
};

QTEST_GUILESS_MAIN(AudioReaderTest)
#include "tst_audio_reader.moc"
