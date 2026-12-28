#include "core/Time.h"
#include "media/Probe.h"
#include "media/VideoReader.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <array>
#include <filesystem>
#include <optional>

using namespace montaz;

namespace {
std::filesystem::path pathOf(const QString &path)
{
    return std::filesystem::path(path.toStdWString());
}

QString fixture(const QString &name)
{
    return QStringLiteral(FIXTURES_PATH) + QLatin1Char('/') + name;
}

// Próba kilku punktów każdej płaszczyzny obejmuje luminancję i obie chrominancje.
std::array<int, 12> samples(const AVFrame &frame)
{
    std::array<int, 12> values{};
    for (int plane = 0; plane < 3; ++plane) {
        const int width = plane == 0 ? frame.width : (frame.width + 1) / 2;
        const int height = plane == 0 ? frame.height : (frame.height + 1) / 2;
        for (int point = 0; point < 4; ++point) {
            const int x = (point + 1) * width / 5;
            const int y = (point + 1) * height / 5;
            values[plane * 4 + point] = frame.data[plane][y * frame.linesize[plane] + x];
        }
    }
    return values;
}
}

class VideoReaderTest : public QObject {
    Q_OBJECT
    QJsonArray referenceFrames;
    int timeBaseNum = 0;
    int timeBaseDen = 0;
    int streamIndex = -1;
    QString outputDir;

private slots:
    void initTestCase()
    {
        outputDir = QStringLiteral(VIDEO_READER_OUTPUT_PATH) + QLatin1Char('/')
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QDir().mkpath(outputDir));
        QProcess process;
        process.start(QStringLiteral(FFPROBE_PATH), {
            QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"), QStringLiteral("v:0"),
            QStringLiteral("-show_frames"), QStringLiteral("-show_streams"),
            QStringLiteral("-show_entries"), QStringLiteral("frame=pts,best_effort_timestamp,pict_type:stream=index,time_base"),
            QStringLiteral("-of"), QStringLiteral("json"), fixture(QStringLiteral("A.mp4"))});
        QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));
        if (!process.waitForFinished(60000)) {
            process.kill();
            static_cast<void>(process.waitForFinished(5000));
            QFAIL("ffprobe przekroczył limit czasu");
        }
        QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
                 process.readAllStandardError().constData());
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(process.readAllStandardOutput(), &error);
        QVERIFY2(error.error == QJsonParseError::NoError && doc.isObject(), qPrintable(error.errorString()));
        const auto object = doc.object();
        referenceFrames = object.value(QStringLiteral("frames")).toArray();
        QCOMPARE(referenceFrames.size(), 150);
        const auto streams = object.value(QStringLiteral("streams")).toArray();
        QCOMPARE(streams.size(), 1);
        QVERIFY(streams.at(0).toObject().value(QStringLiteral("index")).isDouble());
        streamIndex = streams.at(0).toObject().value(QStringLiteral("index")).toInt(-1);
        QVERIFY(streamIndex >= 0);
        const auto parts = streams.at(0).toObject().value(QStringLiteral("time_base")).toString().split(QLatin1Char('/'));
        QCOMPARE(parts.size(), 2);
        bool okNum = false;
        bool okDen = false;
        timeBaseNum = parts.at(0).toInt(&okNum);
        timeBaseDen = parts.at(1).toInt(&okDen);
        QVERIFY(okNum && okDen && timeBaseNum > 0 && timeBaseDen > 0);
        int bFrames = 0;
        for (const auto &entry : referenceFrames)
            bFrames += entry.toObject().value(QStringLiteral("pict_type")).toString() == QStringLiteral("B");
        QVERIFY2(bFrames > 0, "Próbka A musi zawierać klatki B");
        qInfo() << "ffprobe frames:" << referenceFrames.size() << "B-frames:" << bFrames << "time base:" << timeBaseNum << "/" << timeBaseDen;
    }

    void allFramesAndLifetime()
    {
        media::VideoReader reader;
        const auto opened = reader.open(pathOf(fixture(QStringLiteral("A.mp4"))));
        QVERIFY2(bool(opened), opened.error.c_str());
        std::optional<media::VideoFrame> first;
        std::array<int, 12> original{};
        qint64 previousPts = -1;
        for (int n = 0; n < 150; ++n) {
            const auto result = reader.next();
            QVERIFY2(result.status == media::VideoReadStatus::Frame, result.error.c_str());
            QVERIFY(result.frame.has_value());
            const auto &frame = *result.frame;
            QVERIFY(frame.image);
            QCOMPARE(frame.image->width, 640);
            QCOMPARE(frame.image->height, 360);
            QCOMPARE(frame.image->format, static_cast<int>(AV_PIX_FMT_YUV420P));
            for (int plane = 0; plane < 3; ++plane) QVERIFY(frame.image->data[plane]);
            QCOMPARE(frame.presentationIndex, static_cast<std::uint64_t>(n));
            QCOMPARE(frame.streamIndex, streamIndex);
            QCOMPARE(frame.timeBase.num, timeBaseNum);
            QCOMPARE(frame.timeBase.den, timeBaseDen);
            const auto expected = referenceFrames.at(n).toObject();
            QVERIFY(expected.value(QStringLiteral("pts")).isDouble());
            QVERIFY(expected.value(QStringLiteral("best_effort_timestamp")).isDouble());
            QVERIFY(frame.pts.has_value());
            QVERIFY(frame.presentationPts.has_value());
            QCOMPARE(*frame.pts, expected.value(QStringLiteral("pts")).toInteger());
            QCOMPARE(*frame.presentationPts, expected.value(QStringLiteral("best_effort_timestamp")).toInteger());
            QVERIFY(*frame.presentationPts > previousPts);
            previousPts = *frame.presentationPts;
            QCOMPARE(frame.ptsOriginUs, 0);
            QVERIFY(frame.presentationUs.has_value());
            QCOMPARE(*frame.presentationUs, core::frameStartUs(n, core::Rate(30, 1)));
            if (n == 0 || n == 149) qInfo() << "decoded frame:" << n << "PTS:" << *frame.presentationPts << "presentationUs:" << *frame.presentationUs;
            if (n == 2) QCOMPARE(*frame.presentationUs, 66666);
            if (n == 0) {
                first = frame;
                original = samples(*frame.image);
                // Czerwona próbka: Y około 81, U około 90, V około 240.
                QVERIFY(original[0] > 50 && original[0] < 110);
                QVERIFY(original[4] > 60 && original[4] < 120);
                QVERIFY(original[8] > 200 && original[8] <= 255);
            } else {
                QVERIFY(samples(*first->image) == original);
            }
        }
        for (int i = 0; i < 3; ++i) {
            const auto end = reader.next();
            QVERIFY(end.status == media::VideoReadStatus::EndOfStream);
            QVERIFY(!end.frame.has_value());
        }
        reader.close();
        QVERIFY(samples(*first->image) == original);
        qInfo() << "A decoded: 150; all PTS match ffprobe and presentationUs match rational reference; EOF repeated 3 times; first buffer preserved after close";

        const auto reopened = reader.open(pathOf(fixture(QStringLiteral("B.mp4"))));
        QVERIFY2(bool(reopened), reopened.error.c_str());
        for (int n = 0; n < 150; ++n) {
            const auto result = reader.next();
            QVERIFY2(result.status == media::VideoReadStatus::Frame, result.error.c_str());
            QVERIFY(result.frame && result.frame->image);
            QCOMPARE(result.frame->presentationIndex, static_cast<std::uint64_t>(n));
            QVERIFY(result.frame->presentationUs.has_value());
            QCOMPARE(*result.frame->presentationUs, core::frameStartUs(n, core::Rate(30, 1)));
            const auto &image = *result.frame->image;
            QCOMPARE(image.format, static_cast<int>(AV_PIX_FMT_YUV420P));
            for (int plane = 0; plane < 3; ++plane) QVERIFY(image.data[plane]);
            const auto blue = samples(image);
            QVERIFY(blue[4] > 200 && blue[8] < 150);
            QVERIFY(samples(*first->image) == original);
        }
        QVERIFY(reader.next().status == media::VideoReadStatus::EndOfStream);
        reader.close();
        QVERIFY(samples(*first->image) == original);
    }

    void explicitStreamSelection()
    {
        const auto path = pathOf(fixture(QStringLiteral("A.mp4")));
        const auto probed = media::probe(path);
        QVERIFY2(bool(probed), probed.error.c_str());
        const int video = core::defaultStreamIndex(probed.source, core::TrackKind::Video).value_or(-1);
        const int audio = core::defaultStreamIndex(probed.source, core::TrackKind::Original).value_or(-1);
        QVERIFY(video >= 0); QVERIFY(audio >= 0); QVERIFY(video != audio);
        media::VideoReader reader;
        const auto correct = reader.open(path, video);
        QVERIFY2(bool(correct), correct.error.c_str());
        const auto frame = reader.next();
        QVERIFY(frame.status == media::VideoReadStatus::Frame);
        QVERIFY(frame.frame); QCOMPARE(frame.frame->streamIndex, video);
        const auto wrong = reader.open(path, audio);
        QVERIFY(!wrong); QVERIFY(!wrong.error.empty());
        QVERIFY(reader.next().status == media::VideoReadStatus::Error);
        qInfo() << "explicit video index accepted:" << video << "audio index rejected:" << audio;
    }

    void shiftedVideoOrigin()
    {
        const QString path = outputDir + QStringLiteral("/shifted.mp4");
        QString ffmpeg = QStringLiteral(FFPROBE_PATH);
        ffmpeg.replace(QStringLiteral("ffprobe.exe"), QStringLiteral("ffmpeg.exe"));
        QProcess process;
        process.start(ffmpeg, {"-v", "error", "-nostdin", "-n", "-i", fixture(QStringLiteral("A.mp4")), "-map", "0:v:0", "-c", "copy", "-output_ts_offset", "0.066667", "-movie_timescale", "15360", "-video_track_timescale", "15360", "-use_editlist", "1", path});
        QVERIFY(process.waitForStarted(10000));
        QVERIFY(process.waitForFinished(60000));
        QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, process.readAllStandardError().constData());
        const auto probed = media::probe(pathOf(path));
        QVERIFY2(bool(probed), probed.error.c_str());
        media::VideoReader reader;
        const auto opened = reader.open(pathOf(path));
        QVERIFY2(bool(opened), opened.error.c_str());
        std::optional<qint64> firstPts;
        for (int n = 0; n < 150; ++n) {
            const auto result = reader.next();
            QVERIFY2(result.status == media::VideoReadStatus::Frame, result.error.c_str());
            QVERIFY(result.frame && result.frame->presentationPts && result.frame->presentationUs);
            const auto &frame = *result.frame;
            if (!firstPts) {
                firstPts = *frame.presentationPts;
                qInfo() << "shifted stream first PTS:" << *firstPts << "timeBase:" << frame.timeBase.num << "/" << frame.timeBase.den << "originUs:" << frame.ptsOriginUs << "presentationUs:" << *frame.presentationUs;
                QVERIFY(*firstPts > 0);
            }
            const auto expected = core::frameStartUs(n, core::Rate(30, 1));
            if (*frame.presentationUs != expected) qInfo() << "first mismatch frame:" << n << "PTS:" << *frame.presentationPts << "actualUs:" << *frame.presentationUs << "expectedUs:" << expected;
            QCOMPARE(*frame.presentationUs, expected);
        }
        QVERIFY(reader.next().status == media::VideoReadStatus::EndOfStream);
        media::VideoReader coldSeek;
        const auto coldOpen = coldSeek.open(pathOf(path));
        QVERIFY2(bool(coldOpen), coldOpen.error.c_str());
        for (int n : {60, 120, 30, 0}) {
            const auto time = core::frameStartUs(n, core::Rate(30, 1));
            const auto selected = coldSeek.seek(time);
            QVERIFY2(selected.status == media::VideoReadStatus::Frame, selected.error.c_str());
            QVERIFY(selected.frame && selected.frame->presentationPts && selected.frame->presentationUs);
            QCOMPARE(selected.frame->presentationIndex, static_cast<std::uint64_t>(n));
            QCOMPARE(*selected.frame->presentationPts, qint64(1024 + n * 512));
            QCOMPARE(*selected.frame->presentationUs, time);
            const auto following = coldSeek.next();
            QVERIFY(following.status == media::VideoReadStatus::Frame && following.frame);
            QCOMPARE(following.frame->presentationIndex, static_cast<std::uint64_t>(n + 1));
        }
    }

    void delayedVideoKeepsSharedAudioOrigin()
    {
        const QString path = outputDir + QStringLiteral("/video-delayed.mp4");
        QString ffmpeg = QStringLiteral(FFPROBE_PATH);
        ffmpeg.replace(QStringLiteral("ffprobe.exe"), QStringLiteral("ffmpeg.exe"));
        QProcess generate;
        generate.start(ffmpeg, {"-v", "error", "-nostdin", "-n", "-itsoffset", "1", "-i", fixture(QStringLiteral("A.mp4")), "-i", fixture(QStringLiteral("music.wav")), "-map", "0:v:0", "-map", "1:a:0", "-c:v", "copy", "-c:a", "aac", "-t", "5", "-movie_timescale", "15360", "-video_track_timescale", "15360", "-use_editlist", "1", path});
        QVERIFY(generate.waitForStarted(10000));
        QVERIFY(generate.waitForFinished(60000));
        QVERIFY2(generate.exitStatus() == QProcess::NormalExit && generate.exitCode() == 0, generate.readAllStandardError().constData());

        QProcess inspect;
        inspect.start(QStringLiteral(FFPROBE_PATH), {"-v", "error", "-show_entries", "stream=codec_type,start_pts,start_time,time_base:format=start_time", "-of", "json", path});
        QVERIFY(inspect.waitForStarted(10000));
        QVERIFY(inspect.waitForFinished(60000));
        QVERIFY2(inspect.exitStatus() == QProcess::NormalExit && inspect.exitCode() == 0, inspect.readAllStandardError().constData());
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(inspect.readAllStandardOutput(), &error);
        QVERIFY(error.error == QJsonParseError::NoError && doc.isObject());
        const auto streams = doc.object().value("streams").toArray();
        QCOMPARE(streams.size(), 2);
        const auto video = streams[0].toObject();
        const auto audio = streams[1].toObject();
        QCOMPARE(video.value("codec_type").toString(), QStringLiteral("video"));
        QCOMPARE(video.value("time_base").toString(), QStringLiteral("1/15360"));
        QCOMPARE(video.value("start_pts").toInteger(), qint64(15360));
        QCOMPARE(audio.value("codec_type").toString(), QStringLiteral("audio"));
        QCOMPARE(audio.value("start_pts").toInteger(), qint64(0));
        QCOMPARE(doc.object().value("format").toObject().value("start_time").toString(), QStringLiteral("0.000000"));

        const auto probed = media::probe(pathOf(path));
        QVERIFY2(bool(probed), probed.error.c_str());
        QCOMPARE(probed.source.ptsOriginUs, core::TimeUs(0));
        media::VideoReader reader;
        const auto opened = reader.open(pathOf(path));
        QVERIFY2(bool(opened), opened.error.c_str());
        media::VideoReader coldSeek;
        const auto coldOpen = coldSeek.open(pathOf(path));
        QVERIFY2(bool(coldOpen), coldOpen.error.c_str());
        QVERIFY(coldSeek.seek(999999).status == media::VideoReadStatus::Error);
        const auto firstAfterRejected = coldSeek.next();
        QVERIFY(firstAfterRejected.status == media::VideoReadStatus::Frame && firstAfterRejected.frame);
        QCOMPARE(firstAfterRejected.frame->presentationIndex, std::uint64_t(0));
        QVERIFY(firstAfterRejected.frame->presentationUs);
        QCOMPARE(*firstAfterRejected.frame->presentationUs, qint64(1000000));
        const auto reopen = coldSeek.open(pathOf(path));
        QVERIFY2(bool(reopen), reopen.error.c_str());
        for (int n : {60, 90, 30, 0}) {
            const auto time = qint64(1000000) + core::frameStartUs(n, core::Rate(30, 1));
            const auto selected = coldSeek.seek(time);
            QVERIFY2(selected.status == media::VideoReadStatus::Frame, selected.error.c_str());
            QVERIFY(selected.frame && selected.frame->presentationPts && selected.frame->presentationUs);
            QCOMPARE(selected.frame->presentationIndex, static_cast<std::uint64_t>(n));
            QCOMPARE(*selected.frame->presentationPts, qint64(15360 + n * 512));
            QCOMPARE(*selected.frame->presentationUs, time);
            const auto following = coldSeek.next();
            QVERIFY(following.status == media::VideoReadStatus::Frame && following.frame);
            QCOMPARE(following.frame->presentationIndex, static_cast<std::uint64_t>(n + 1));
        }
        for (int n = 0; n < 4; ++n) {
            const auto result = reader.next();
            QVERIFY2(result.status == media::VideoReadStatus::Frame, result.error.c_str());
            QVERIFY(result.frame && result.frame->presentationPts && result.frame->presentationUs);
            QCOMPARE(*result.frame->presentationPts, qint64(15360 + n * 512));
            QCOMPARE(result.frame->ptsOriginUs, qint64(0));
            QCOMPARE(*result.frame->presentationUs, qint64(1000000) + core::frameStartUs(n, core::Rate(30, 1)));
        }
        qInfo() << "ffprobe audio starts at 0; video starts at PTS 15360 (1 s); first four frames preserve shared origin";
    }

    void silentAndPolishPath()
    {
        const auto silentPath = pathOf(fixture(QStringLiteral("silent.mp4")));
        const auto probed = media::probe(silentPath);
        QVERIFY2(bool(probed), probed.error.c_str());
        for (const auto &stream : probed.source.streams)
            QVERIFY(stream.kind != core::StreamKind::Audio);
        media::VideoReader reader;
        const auto opened = reader.open(silentPath);
        QVERIFY2(bool(opened), opened.error.c_str());
        for (int n = 0; n < 150; ++n) {
            const auto result = reader.next();
            QVERIFY2(result.status == media::VideoReadStatus::Frame, result.error.c_str());
            QVERIFY(result.frame && result.frame->image);
            QCOMPARE(result.frame->presentationIndex, static_cast<std::uint64_t>(n));
            QVERIFY(result.frame->presentationUs.has_value());
            QCOMPARE(*result.frame->presentationUs, core::frameStartUs(n, core::Rate(30, 1)));
        }
        QVERIFY(reader.next().status == media::VideoReadStatus::EndOfStream);
        const auto polish = reader.open(pathOf(fixture(QString::fromUtf8("żółty klip.mp4"))));
        QVERIFY2(bool(polish), polish.error.c_str());
        const auto frame = reader.next();
        QVERIFY2(frame.status == media::VideoReadStatus::Frame, frame.error.c_str());
        QVERIFY(frame.frame && frame.frame->image);
        QCOMPARE(frame.frame->presentationIndex, std::uint64_t(0));
        QVERIFY(frame.frame->pts.has_value());
        QCOMPARE(*frame.frame->pts, referenceFrames.at(0).toObject().value(QStringLiteral("pts")).toInteger());
    }

    void failedOpenClosesPreviousInput()
    {
        const QString invalidPath = outputDir + QStringLiteral("/invalid.mp4");
        QFile invalid(invalidPath);
        QVERIFY(invalid.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(invalid.write("not a video\n"), qint64(12));
        invalid.close();
        media::VideoReader reader;
        for (const QString &name : {outputDir + QStringLiteral("/missing.mp4"), invalidPath,
                                    fixture(QStringLiteral("music.wav"))}) {
            const auto opened = reader.open(pathOf(fixture(QStringLiteral("A.mp4"))));
            QVERIFY2(bool(opened), opened.error.c_str());
            QVERIFY(reader.next().status == media::VideoReadStatus::Frame);
            const auto failed = reader.open(pathOf(name));
            QVERIFY(!failed);
            QVERIFY(!failed.error.empty());
            const auto after = reader.next();
            QVERIFY(after.status != media::VideoReadStatus::Frame);
            QVERIFY(!after.frame.has_value());
        }
    }
};

QTEST_GUILESS_MAIN(VideoReaderTest)
#include "tst_video_reader.moc"
