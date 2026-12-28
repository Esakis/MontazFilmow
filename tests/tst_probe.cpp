#include "media/Probe.h"
#include "core/Validate.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <cmath>
#include <filesystem>

using namespace montaz;

namespace {
std::filesystem::path pathOf(const QString &path)
{
    return std::filesystem::path(path.toStdWString());
}

const core::Stream *findStream(const core::Source &source, core::StreamKind kind)
{
    for (const auto &stream : source.streams)
        if (stream.kind == kind) return &stream;
    return nullptr;
}

bool run(const QString &program, const QStringList &args, QByteArray *output = nullptr)
{
    QProcess process;
    process.start(program, args);
    if (!process.waitForStarted(10000) || !process.waitForFinished(60000)) {
        process.kill();
        process.waitForFinished(5000);
        QTest::qFail(qPrintable(program + QStringLiteral(": proces nie wystartował lub przekroczył czas")), __FILE__, __LINE__);
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        QTest::qFail(qPrintable(program + QStringLiteral(": błąd procesu: ") + QString::fromUtf8(process.readAllStandardError())), __FILE__, __LINE__);
        return false;
    }
    if (output) *output = process.readAllStandardOutput();
    return true;
}

QJsonObject inspect(const QString &path)
{
    QByteArray bytes;
    if (!run(QStringLiteral(FFPROBE_PATH), {"-v", "error", "-show_streams", "-show_format", "-of", "json", path}, &bytes)) return {};
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        QTest::qFail("Niepoprawny JSON ffprobe", __FILE__, __LINE__);
        return {};
    }
    return doc.object();
}
}

class ProbeTest : public QObject {
    Q_OBJECT
    QString outputDir;
    QString fixture(const QString &name) const { return QStringLiteral(FIXTURES_PATH) + "/" + name; }
    QString output(const QString &name) const { return outputDir + "/" + name; }

private slots:
    void initTestCase()
    {
        outputDir = QStringLiteral(PROBE_OUTPUT_PATH) + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QDir().mkpath(outputDir));
    }

    void fixtures()
    {
        const auto a = media::probe(pathOf(fixture("A.mp4")));
        QVERIFY2(bool(a), a.error.c_str());
        QCOMPARE(a.source.availability, core::SourceAvailability::Available);
        QVERIFY(a.source.durationUs >= 4900000 && a.source.durationUs <= 5100000);
        QCOMPARE(a.source.width, 640); QCOMPARE(a.source.height, 360);
        QCOMPARE(a.source.fpsNum, 30); QCOMPARE(a.source.fpsDen, 1);
        const auto *v = findStream(a.source, core::StreamKind::Video);
        const auto *audio = findStream(a.source, core::StreamKind::Audio);
        QVERIFY(v); QVERIFY(audio);
        QCOMPARE(core::defaultStreamIndex(a.source, core::TrackKind::Video).value_or(-1), v->index);
        QCOMPARE(core::defaultStreamIndex(a.source, core::TrackKind::Original).value_or(-1), audio->index);
        QCOMPARE(audio->sampleRate, 48000); QCOMPARE(audio->channels, 2);
        QVERIFY(a.warnings.empty());

        const auto silent = media::probe(pathOf(fixture("silent.mp4")));
        QVERIFY2(bool(silent), silent.error.c_str());
        QVERIFY(findStream(silent.source, core::StreamKind::Video));
        QVERIFY(!findStream(silent.source, core::StreamKind::Audio));
        QVERIFY(!core::defaultStreamIndex(silent.source, core::TrackKind::Original));
        const auto music = media::probe(pathOf(fixture("music.wav")));
        QVERIFY2(bool(music), music.error.c_str());
        QVERIFY(!findStream(music.source, core::StreamKind::Video));
        const auto *m = findStream(music.source, core::StreamKind::Audio);
        QVERIFY(m); QCOMPARE(m->sampleRate, 48000); QCOMPARE(m->channels, 2);
        QVERIFY(std::abs(music.source.durationUs - 20000000) < 10000);

        const QString polish = fixture(QString::fromUtf8("żółty klip.mp4"));
        QVERIFY(QFile::exists(polish));
        const auto copy = media::probe(pathOf(polish));
        QVERIFY2(bool(copy), copy.error.c_str());
        QVERIFY(copy.source.path == pathOf(polish));
        QCOMPARE(copy.source.width, a.source.width);
        QCOMPARE(copy.source.durationUs, a.source.durationUs);
    }

    void invalidFiles()
    {
        for (const auto &name : {QStringLiteral("empty.mp4"), QStringLiteral("text.mp4")}) {
            QFile file(output(name));
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
            if (name.startsWith("text")) QCOMPARE(file.write("To nie jest film.\n"), qint64(18));
            file.close();
            const auto result = media::probe(pathOf(file.fileName()));
            QVERIFY(!result); QVERIFY(!result.error.empty());
            QVERIFY(result.source.path == pathOf(file.fileName()));
            QVERIFY(result.source.availability != core::SourceAvailability::Available);
        }
    }

    void networkUrl()
    {
        // Brak hosta i portu uniemożliwia połączenie z rzeczywistym zasobem.
        QElapsedTimer timer; timer.start();
        const auto result = media::probe(pathOf(QStringLiteral("http://")));
        QVERIFY(!result); QVERIFY(!result.error.empty());
        QVERIFY(QString::fromUtf8(result.error.c_str()).contains(QStringLiteral("wymagana jest ścieżka lokalnego pliku")));
        QVERIFY2(timer.elapsed() < 1000, "Odmowa adresu sieciowego nie była natychmiastowa");
        for (const auto &url : {QStringLiteral("https://example.invalid/a.mp4"), QStringLiteral("tcp://127.0.0.1:9"), QStringLiteral("file:///tmp/no.mp4")}) {
            timer.restart();
            const auto rejected = media::probe(pathOf(url));
            QVERIFY(!rejected); QVERIFY(!rejected.error.empty());
            QVERIFY(QString::fromUtf8(rejected.error.c_str()).contains(QStringLiteral("wymagana jest ścieżka lokalnego pliku")));
            QVERIFY2(timer.elapsed() < 1000, "Odmowa adresu sieciowego nie była natychmiastowa");
        }
    }

    void missingAndUnreadableExport()
    {
        const auto missing = media::probe(pathOf(output("not-existing.mp4")));
        QVERIFY(!missing);
        QCOMPARE(missing.source.availability, core::SourceAvailability::Missing);
        QVERIFY(!missing.error.empty());

        const auto original = media::probe(pathOf(fixture("A.mp4")));
        QVERIFY2(bool(original), original.error.c_str());
        core::Project p;
        p.sources.push_back(original.source);
        core::Clip c;
        c.sourceId = p.sources[0].id;
        c.streamIndex = core::defaultStreamIndex(p.sources[0], core::TrackKind::Video).value_or(-1);
        c.outUs = 1000000;
        p.clips.push_back(c);
        QVERIFY(core::validateForExport(p).ok());
        p.sources[0].availability = core::SourceAvailability::Unreadable;
        QVERIFY(core::validateProject(p).ok());
        const auto unreadable = core::validateForExport(p);
        QVERIFY2(!unreadable.ok(), "Eksport przy nieczytelnym użytym źródle powinien być odrzucony");
        QVERIFY(QString::fromUtf8(unreadable.error.c_str()).contains(QStringLiteral("nie można odczytać")));
        p.sources[0].availability = core::SourceAvailability::Missing;
        QVERIFY(core::validateProject(p).ok());
        const auto missingExport = core::validateForExport(p);
        QVERIFY(!missingExport.ok());
        QVERIFY(QString::fromUtf8(missingExport.error.c_str()).contains(QStringLiteral("brakuje pliku")));
        QVERIFY(unreadable.error != missingExport.error);
        p.sources[0].availability = core::SourceAvailability::Available;
        auto unused = original.source;
        unused.id = core::newId();
        unused.availability = core::SourceAvailability::Unreadable;
        p.sources.push_back(unused);
        QVERIFY(core::validateProject(p).ok());
        QVERIFY(core::validateForExport(p).ok());
    }

    void delayedAudioAndDefaultSelection()
    {
        const auto path = output("delayed-audio.mp4");
        QVERIFY(run(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-i", fixture("A.mp4"), "-itsoffset", "1", "-i", fixture("music.wav"), "-map", "0:v:0", "-map", "0:a:0", "-map", "1:a:0", "-c:v", "copy", "-c:a", "aac", "-disposition:a:0", "0", "-disposition:a:1", "default", "-t", "4", path}));
        const auto json = inspect(path);
        const auto streams = json.value("streams").toArray();
        QCOMPARE(streams.size(), 3);
        const auto result = media::probe(pathOf(path));
        QVERIFY2(bool(result), result.error.c_str());
        QCOMPARE(result.source.streams.size(), std::size_t(3));
        const auto &delayed = result.source.streams[2];
        QCOMPARE(delayed.kind, core::StreamKind::Audio);
        QVERIFY(delayed.startUs.has_value());
        const auto expected = qRound64(streams[2].toObject().value("start_time").toString().toDouble() * 1000000.0);
        QCOMPARE(*delayed.startUs, expected - result.source.ptsOriginUs);
        QVERIFY(*delayed.startUs > 900000);
        QVERIFY(delayed.isDefault);
        QCOMPARE(core::defaultStreamIndex(result.source, core::TrackKind::Original).value_or(-1), delayed.index);
        qInfo().noquote() << "ffprobe delayed start:" << expected << "origin:" << result.source.ptsOriginUs << "relative:" << *delayed.startUs << "default audio index:" << delayed.index;
    }

    void metadata_data()
    {
        QTest::addColumn<QString>("transfer");
        QTest::addColumn<int>("hdr");
        QTest::newRow("PQ") << QStringLiteral("smpte2084") << int(core::HdrTransfer::Pq);
        QTest::newRow("HLG") << QStringLiteral("arib-std-b67") << int(core::HdrTransfer::Hlg);
        QTest::newRow("SDR") << QStringLiteral("bt709") << int(core::HdrTransfer::None);
    }

    void metadata()
    {
        QFETCH(QString, transfer); QFETCH(int, hdr);
        const QString base = output(transfer + "-base.mp4");
        const QString rotated = output(transfer + "-rotated.mp4");
        const QString x264 = QStringLiteral("colorprim=bt2020:transfer=%1:colormatrix=bt2020nc").arg(transfer);
        QVERIFY(run(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "testsrc2=size=160x90:rate=25:duration=1", "-vf", "setsar=4/3", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-x264-params", x264, "-video_track_timescale", "10000", base}));
        QVERIFY(run(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-display_rotation", "90", "-i", base, "-c", "copy", rotated}));
        const auto json = inspect(rotated);
        const auto streams = json.value("streams").toArray();
        QCOMPARE(streams.size(), 1);
        const auto expected = streams.at(0).toObject();
        QCOMPARE(expected.value("color_transfer").toString(), transfer);
        QCOMPARE(expected.value("width").toInt(), 160);
        QCOMPARE(expected.value("height").toInt(), 90);
        QCOMPARE(expected.value("sample_aspect_ratio").toString(), QStringLiteral("4:3"));
        QCOMPARE(expected.value("time_base").toString(), QStringLiteral("1/10000"));
        qInfo().noquote() << "ffprobe" << transfer << "SAR" << expected.value("sample_aspect_ratio").toString() << "time_base" << expected.value("time_base").toString() << "color_transfer" << expected.value("color_transfer").toString();
        QVERIFY(expected.contains("start_time")); QVERIFY(expected.contains("duration"));
        const auto side = expected.value("side_data_list").toArray();
        bool hasRotation = false;
        for (const auto &item : side) if (item.toObject().contains("rotation")) {
            QCOMPARE(std::abs(item.toObject().value("rotation").toInt()), 90);
            hasRotation = true;
        }
        QVERIFY(hasRotation);
        const auto result = media::probe(pathOf(rotated));
        QVERIFY2(bool(result), result.error.c_str());
        const auto *v = findStream(result.source, core::StreamKind::Video);
        QVERIFY(v);
        QCOMPARE(v->width, 160); QCOMPARE(v->height, 90);
        QCOMPARE(v->sarNum, 4); QCOMPARE(v->sarDen, 3);
        QCOMPARE(v->timeBaseNum, 1); QCOMPARE(v->timeBaseDen, 10000);
        QCOMPARE(v->fpsNum, 25); QCOMPARE(v->fpsDen, 1);
        QVERIFY(v->startUs.has_value()); QVERIFY(v->durationUs.has_value());
        const auto start = qRound64(expected.value("start_time").toString().toDouble() * 1000000.0);
        const auto duration = qRound64(expected.value("duration").toString().toDouble() * 1000000.0);
        QCOMPARE(*v->startUs, start - result.source.ptsOriginUs);
        QCOMPARE(*v->durationUs, duration);
        // ffprobe rotation is counterclockwise; the model uses clockwise degrees.
        int angle = 0;
        for (const auto &item : side) if (item.toObject().contains("rotation")) angle = item.toObject().value("rotation").toInt();
        qInfo() << "ffprobe rotation:" << angle << "model clockwise:" << v->rotationDegrees;
        QCOMPARE(v->rotationDegrees, ((-angle % 360) + 360) % 360);
        QCOMPARE(result.source.rotationDegrees, v->rotationDegrees);
        QCOMPARE(result.source.sarNum, v->sarNum); QCOMPARE(result.source.sarDen, v->sarDen);
        QCOMPARE(int(v->color.hdr), hdr);
        QCOMPARE(int(result.source.color.hdr), hdr);
        QCOMPARE(result.warnings.empty(), hdr == int(core::HdrTransfer::None));
        QCOMPARE(media::hdrWarning(v->color).empty(), hdr == int(core::HdrTransfer::None));
    }
};

QTEST_GUILESS_MAIN(ProbeTest)
#include "tst_probe.moc"
