#include "media/FrameIndex.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <filesystem>
#include <optional>

using namespace montaz::media;

namespace {
bool run(const QString &program, const QStringList &args, QByteArray &output)
{
    QProcess process;
    process.start(program, args);
    if (!process.waitForStarted(10000)) return false;
    if (!process.waitForFinished(60000)) {
        process.kill(); static_cast<void>(process.waitForFinished(5000)); return false;
    }
    output = process.readAllStandardOutput();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QByteArray checksum(const AVFrame &frame)
{
    if (frame.format != AV_PIX_FMT_YUV420P || frame.width != 128 || frame.height != 72) return {};
    QCryptographicHash hash(QCryptographicHash::Md5);
    for (int plane = 0; plane < 3; ++plane) {
        if (!frame.data[plane]) return {};
        const int width = plane == 0 ? 128 : 64;
        const int height = plane == 0 ? 72 : 36;
        for (int y = 0; y < height; ++y)
            hash.addData(QByteArrayView(reinterpret_cast<const char *>(frame.data[plane] + y * frame.linesize[plane]), width));
    }
    return hash.result().toHex();
}

std::optional<FrameIndexResult> await(FrameIndex &index, std::uint64_t id)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < 15000) {
        auto result = index.takeResult();
        if (result && result->requestId == id) return result;
        QTest::qWait(10);
    }
    return {};
}
}

class FrameDuplicateTest : public QObject {
    Q_OBJECT
private slots:
    void duplicatePts();
};

void FrameDuplicateTest::duplicatePts()
{
    const QString dir = QDir(QString::fromUtf8(FRAME_DUP_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path = QDir(dir).filePath(QStringLiteral("duplicate.mkv"));
    QByteArray ignored;
    QVERIFY2(run(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", "testsrc2=size=128x72:rate=10:duration=1", "-vf", "setpts=if(eq(N\\,2)\\,1\\,N)/(10*TB)", "-fps_mode", "passthrough", "-c:v", "ffv1", "-enc_time_base", "1:1000", path}, ignored), "Nie udało się wygenerować próbki FFV1");
    QByteArray json;
    QVERIFY(run(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-select_streams", "v:0", "-show_frames", "-show_entries", "frame=pts,best_effort_timestamp", "-of", "json", path}, json));
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(json, &error);
    QVERIFY(error.error == QJsonParseError::NoError && doc.isObject());
    const auto frames = doc.object().value("frames").toArray();
    QCOMPARE(frames.size(), 10);
    QCOMPARE(frames[1].toObject().value("pts").toInteger(), qint64(100));
    QCOMPARE(frames[2].toObject().value("pts").toInteger(), qint64(100));
    QCOMPARE(frames[1].toObject().value("best_effort_timestamp").toInteger(), qint64(100));
    QCOMPARE(frames[2].toObject().value("best_effort_timestamp").toInteger(), qint64(100));

    QByteArray md5;
    QVERIFY(run(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-i", path, "-map", "0:v:0", "-fps_mode", "passthrough", "-f", "framemd5", "-"}, md5));
    QList<QByteArray> hashes;
    for (const auto &line : md5.split('\n')) {
        const auto trimmed = line.trimmed();
        if (!trimmed.isEmpty() && !trimmed.startsWith('#')) hashes.push_back(trimmed.split(',').last().trimmed());
    }
    QCOMPARE(hashes.size(), 10);
    QVERIFY(hashes[1] != hashes[2]);
    qInfo().noquote() << "Duplikat PTS=100 przy 1/1000; FFmpeg MD5:" << hashes[1] << hashes[2];

    FrameIndex index(std::filesystem::path(path.toStdWString()), std::nullopt, FrameIndexMode::OnDemand);
    for (std::uint64_t n : {std::uint64_t(1), std::uint64_t(2)}) {
        auto result = await(index, index.at(n));
        QVERIFY(result); QVERIFY2(result->status == VideoReadStatus::Frame, result->error.c_str());
        QVERIFY(result->entry && result->entry->presentationUs && result->entry->bestEffortTimestamp);
        QCOMPARE(result->entry->presentationIndex, n);
        QCOMPARE(*result->entry->presentationUs, qint64(100000));
        QCOMPARE(*result->entry->bestEffortTimestamp, qint64(100));
        result = await(index, index.readFrame(n));
        QVERIFY(result); QVERIFY2(result->status == VideoReadStatus::Frame, result->error.c_str());
        QVERIFY(result->frame && result->frame->image);
        QCOMPARE(result->frame->presentationIndex, n);
        QCOMPARE(checksum(*result->frame->image), hashes[int(n)]);
    }
    auto previous = await(index, index.previous(2));
    QVERIFY(previous && previous->status == VideoReadStatus::Frame && previous->entry);
    QCOMPARE(previous->entry->presentationIndex, std::uint64_t(1));
    auto next = await(index, index.next(1));
    QVERIFY(next && next->status == VideoReadStatus::Frame && next->entry);
    QCOMPARE(next->entry->presentationIndex, std::uint64_t(2));
    auto byTime = await(index, index.frameAt(100000));
    QVERIFY(byTime && byTime->status == VideoReadStatus::Frame && byTime->entry);
    QCOMPARE(byTime->entry->presentationIndex, std::uint64_t(2));
    qInfo().noquote() << "Próbka:" << path << "frameAt(100000)=2; previous(2)=1; next(1)=2";
}

QTEST_APPLESS_MAIN(FrameDuplicateTest)
#include "tst_frame_duplicate.moc"
