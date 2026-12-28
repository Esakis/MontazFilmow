#include "media/VideoReader.h"
#include "media/FrameIndex.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <set>
#include <stop_token>
#include <thread>
#include <vector>

using namespace montaz::media;

namespace {
// Generator: 640x360, pola 40x40 od (16,300), odstęp osi X 48;
// najmłodszy bit po lewej, wartość 1..150 oznacza pozycję prezentacji.
int encodedNumber(const AVFrame &image)
{
    if (image.format != AV_PIX_FMT_YUV420P || image.width != 640 || image.height != 360
        || !image.data[0]) return -1;
    int number = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = 316; y < 325; ++y) {
            const auto *row = image.data[0] + static_cast<std::ptrdiff_t>(y) * image.linesize[0];
            for (int x = 32 + 48 * bit; x < 41 + 48 * bit; ++x) sum += row[x];
        }
        const int mean = sum / 81;
        if (mean > 180) number |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return number;
}

std::uint64_t checksum(const AVFrame &image)
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (int plane = 0; plane < 3; ++plane) {
        const int width = plane == 0 ? image.width : (image.width + 1) / 2;
        const int height = plane == 0 ? image.height : (image.height + 1) / 2;
        for (int y = 0; y < height; ++y) {
            const auto *row = image.data[plane] + static_cast<std::ptrdiff_t>(y) * image.linesize[plane];
            for (int x = 0; x < width; ++x) { hash ^= row[x]; hash *= 1099511628211ULL; }
        }
    }
    return hash;
}

struct Reference { std::int64_t pts; std::int64_t us; std::uint64_t pixels; };

bool matches(const VideoReadResult &result, const Reference &ref, std::size_t index)
{
    if (result.status != VideoReadStatus::Frame || !result.frame || !result.frame->image
        || !result.frame->presentationPts || !result.frame->presentationUs) return false;
    const auto &f = *result.frame;
    return f.presentationIndex == index && *f.presentationPts == ref.pts
        && *f.presentationUs == ref.us && encodedNumber(*f.image) == static_cast<int>(index + 1)
        && checksum(*f.image) == ref.pixels;
}

std::optional<FrameIndexResult> await(FrameIndex &index, std::uint64_t id)
{
    QElapsedTimer timer; timer.start();
    QElapsedTimer spin; spin.start();
    while (timer.elapsed() < 15000) {
        auto result = index.takeResult();
        if (result && result->requestId == id) return result;
        if (spin.nsecsElapsed() < 200000) std::this_thread::yield();
        else QTest::qWait(2);
    }
    return {};
}
}

class FrameIndexTest : public QObject {
    Q_OBJECT
private slots:
    void numbered_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("vfr");
        QTest::newRow("30fps") << QStringLiteral("t17-numbered-30.mp4") << false;
        QTest::newRow("60fps") << QStringLiteral("t17-numbered-60.mp4") << false;
        QTest::newRow("VFR") << QStringLiteral("t17-numbered-vfr.mp4") << true;
    }

    void numbered()
    {
        QFETCH(QString, file);
        QFETCH(bool, vfr);
        const QString path = QStringLiteral(FIXTURES_PATH) + QLatin1Char('/') + file;
        QProcess probe;
        probe.start(QStringLiteral(FFPROBE_PATH), {QStringLiteral("-v"), QStringLiteral("error"),
            QStringLiteral("-select_streams"), QStringLiteral("v:0"), QStringLiteral("-show_frames"),
            QStringLiteral("-show_entries"), QStringLiteral("frame=pts,best_effort_timestamp,duration,key_frame,pict_type,pkt_pos"),
            QStringLiteral("-of"), QStringLiteral("json"), path});
        QVERIFY2(probe.waitForStarted(10000), qPrintable(probe.errorString()));
        QVERIFY2(probe.waitForFinished(30000), qPrintable(probe.errorString()));
        QCOMPARE(probe.exitStatus(), QProcess::NormalExit);
        QCOMPARE(probe.exitCode(), 0);
        QJsonParseError error;
        const auto json = QJsonDocument::fromJson(probe.readAllStandardOutput(), &error);
        QVERIFY2(error.error == QJsonParseError::NoError, qPrintable(error.errorString()));
        const auto frames = json.object().value(QStringLiteral("frames")).toArray();
        QCOMPARE(frames.size(), 150);

        VideoReader sequential;
        const auto opened = sequential.open(std::filesystem::path(path.toStdWString()));
        QVERIFY2(bool(opened), opened.error.c_str());
        std::vector<Reference> refs;
        std::set<std::int64_t> steps;
        int bFrames = 0;
        for (int i = 0; i < frames.size(); ++i) {
            const auto object = frames[i].toObject();
            QVERIFY(object.contains(QStringLiteral("best_effort_timestamp")));
            const auto pts = static_cast<std::int64_t>(object.value(QStringLiteral("best_effort_timestamp")).toDouble());
            if (i > 0) { QVERIFY(pts > refs.back().pts); steps.insert(pts - refs.back().pts); }
            QCOMPARE(object.value(QStringLiteral("key_frame")).toInt(), i % 60 == 0 ? 1 : 0);
            if (object.value(QStringLiteral("pict_type")).toString() == QLatin1String("B")) ++bFrames;
            const auto got = sequential.next();
            QVERIFY2(got.status == VideoReadStatus::Frame && got.frame && got.frame->image, got.error.c_str());
            QVERIFY(got.frame->presentationPts.has_value());
            QVERIFY(got.frame->presentationUs.has_value());
            QCOMPARE(*got.frame->presentationPts, pts);
            QCOMPARE(got.frame->presentationIndex, static_cast<std::uint64_t>(i));
            QCOMPARE(encodedNumber(*got.frame->image), i + 1);
            QCOMPARE(got.frame->timeBase.num, 1);
            QCOMPARE(got.frame->timeBase.den, 15360);
            QCOMPARE(*got.frame->presentationUs, pts * 1000000 / 15360);
            refs.push_back({pts, *got.frame->presentationUs, checksum(*got.frame->image)});
        }
        QVERIFY(bFrames > 0);
        if (vfr) QVERIFY(steps.size() > 1); else QCOMPARE(steps.size(), std::size_t(1));
        QCOMPARE(sequential.next().status, VideoReadStatus::EndOfStream);
        QCOMPARE(sequential.next().status, VideoReadStatus::EndOfStream);

        const auto inputPath = std::filesystem::path(path.toStdWString());
        FrameIndex background(inputPath, std::nullopt, FrameIndexMode::Background);
        QElapsedTimer scan; scan.start();
        while (scan.elapsed() < 30000) {
            const auto state = background.progress().status;
            if (state == VideoReadStatus::EndOfStream || state == VideoReadStatus::Error) break;
            QTest::qWait(5);
        }
        const auto progress = background.progress();
        QVERIFY2(progress.status == VideoReadStatus::EndOfStream, progress.error.c_str());
        QVERIFY(progress.totalFrames); QCOMPARE(*progress.totalFrames, std::uint64_t(150));
        QCOMPARE(progress.indexedFrames, std::uint64_t(150));
        QElapsedTimer requestsTimer; requestsTimer.start();
        for (std::size_t i = 0; i < refs.size(); ++i) {
            const auto object = frames[int(i)].toObject();
            const FrameIndexTag tag{77, static_cast<std::uint64_t>(i + 1)};
            auto result = await(background, background.at(i, tag));
            QVERIFY(result); QVERIFY2(result->status == VideoReadStatus::Frame, result->error.c_str());
            QCOMPARE(result->tag.revision, tag.revision); QCOMPARE(result->tag.generation, tag.generation);
            QVERIFY(result->entry && result->entry->pts && result->entry->bestEffortTimestamp && result->entry->presentationUs);
            const auto &entry = *result->entry;
            QCOMPARE(entry.presentationIndex, static_cast<std::uint64_t>(i));
            QCOMPARE(entry.streamIndex, 0); QCOMPARE(entry.timeBase.num, 1); QCOMPARE(entry.timeBase.den, 15360);
            QCOMPARE(*entry.pts, object.value("pts").toInteger());
            QCOMPARE(*entry.bestEffortTimestamp, refs[i].pts);
            QCOMPARE(*entry.presentationUs, refs[i].us);
            QCOMPARE(entry.keyFrame, object.value("key_frame").toInt() == 1);
            const auto anchorIndex = (i / 60) * 60;
            const auto anchor = frames[int(anchorIndex)].toObject();
            QVERIFY(anchor.contains("pkt_pos"));
            QVERIFY2(entry.seekPoint, "Brak kotwicy dla potwierdzonego pakietu kluczowego H.264");
            QCOMPARE(entry.seekPoint->presentationIndex, static_cast<std::uint64_t>(anchorIndex));
            QCOMPARE(entry.seekPoint->bytePosition, anchor.value("pkt_pos").toString().toLongLong());
            QCOMPARE(anchor.value("key_frame").toInt(), 1);
            result = await(background, background.frameAt(refs[i].us, tag));
            QVERIFY(result && result->status == VideoReadStatus::Frame && result->entry);
            QCOMPARE(result->entry->presentationIndex, static_cast<std::uint64_t>(i));
            result = await(background, background.boundaryAfter(i, tag));
            QVERIFY(result && result->status == VideoReadStatus::Frame && result->boundary);
            if (i + 1 < refs.size()) {
                QCOMPARE(result->boundary->pts, refs[i + 1].pts);
                QCOMPARE(result->boundary->timeUs, refs[i + 1].us);
                QVERIFY(result->boundary->nextFrame);
                QCOMPARE(result->boundary->nextFrame->presentationIndex, static_cast<std::uint64_t>(i + 1));
            } else {
                const auto duration = object.value("duration").toInteger(); QVERIFY(duration > 0);
                QCOMPARE(result->boundary->pts, refs.back().pts + duration);
                QCOMPARE(result->boundary->timeUs, (refs.back().pts + duration) * 1000000 / 15360);
                QVERIFY(!result->boundary->nextFrame);
            }
        }
        auto beyond = await(background, background.at(150));
        QVERIFY(beyond); QCOMPARE(beyond->status, VideoReadStatus::EndOfStream);
        auto beforeFirst = await(background, background.previous(0));
        QVERIFY(beforeFirst); QCOMPARE(beforeFirst->status, VideoReadStatus::BeforeFirstFrame);
        auto afterLast = await(background, background.next(149));
        QVERIFY(afterLast); QCOMPARE(afterLast->status, VideoReadStatus::EndOfStream);
        auto beforeTime = await(background, background.frameAt(-1));
        QVERIFY(beforeTime); QCOMPARE(beforeTime->status, VideoReadStatus::BeforeFirstFrame);
        for (const std::size_t i : {std::size_t(60), std::size_t(59), std::size_t(149)}) {
            auto result = await(background, background.readFrame(i));
            QVERIFY(result && result->status == VideoReadStatus::Frame && result->frame && result->frame->image);
            QCOMPARE(result->frame->presentationIndex, static_cast<std::uint64_t>(i));
            QCOMPARE(encodedNumber(*result->frame->image), static_cast<int>(i + 1));
            QCOMPARE(checksum(*result->frame->image), refs[i].pixels);
        }
        auto previous = await(background, background.previous(60));
        QVERIFY(previous && previous->status == VideoReadStatus::Frame && previous->entry);
        QCOMPARE(previous->entry->presentationIndex, std::uint64_t(59));
        auto next = await(background, background.next(59));
        QVERIFY(next && next->status == VideoReadStatus::Frame && next->entry);
        QCOMPARE(next->entry->presentationIndex, std::uint64_t(60));

        FrameIndex demand(inputPath, std::nullopt, FrameIndexMode::OnDemand);
        QCOMPARE(demand.progress().status, VideoReadStatus::NoData);
        static_cast<void>(demand.at(140, {2, 1}));
        const auto newestId = demand.at(60, {3, 2});
        auto newest = await(demand, newestId);
        QVERIFY(newest && newest->status == VideoReadStatus::Frame && newest->entry);
        QCOMPARE(newest->entry->presentationIndex, std::uint64_t(60));
        QCOMPARE(newest->tag.revision, std::uint64_t(3)); QCOMPARE(newest->tag.generation, std::uint64_t(2));
        QTest::qWait(100);
        const auto stale = demand.takeResult();
        QVERIFY(!stale || stale->requestId == newestId);
        demand.cancel();
        auto cancelledResult = await(demand, demand.at(0));
        QVERIFY(cancelledResult); QCOMPARE(cancelledResult->status, VideoReadStatus::Cancelled);
        FrameIndex missing(inputPath.parent_path() / L"missing-t17-file.mp4", std::nullopt, FrameIndexMode::OnDemand);
        auto failed = await(missing, missing.at(0));
        QVERIFY(failed); QCOMPARE(failed->status, VideoReadStatus::Error); QVERIFY(!failed->error.empty());
        qInfo() << file << "FrameIndex: 150 wpisów, 150 frameAt i 150 granic; EOF, obrazy, tryby, anulowanie, błąd i tagi; czas ms" << requestsTimer.elapsed();

        VideoReader reader;
        const auto secondOpen = reader.open(std::filesystem::path(path.toStdWString()));
        QVERIFY2(bool(secondOpen), secondOpen.error.c_str());
        std::stop_source cancelled;
        cancelled.request_stop();
        QCOMPARE(reader.seekForPreview(refs[100].us, cancelled.get_token()).status, VideoReadStatus::Cancelled);
        // Każdy początek oraz ostatnia mikrosekunda przed następną granicą.
        for (std::size_t i = 0; i < refs.size(); ++i) {
            // Pełna próba zachowana do osobnego uruchomienia; T11 pokrywa wszystkie
            // granice seek, a stały CTest zachowuje granice i sąsiedztwo GOP.
            const bool exhaustive = qEnvironmentVariableIsSet("MONTAZ_T17_EXHAUSTIVE_SEEK");
            if (!exhaustive && i % 15 != 0 && i != 1 && i != 59 && i != 61
                && i != 119 && i != 121 && i != refs.size() - 2 && i != refs.size() - 1) continue;
            const auto got = reader.seek(refs[i].us);
            QVERIFY2(matches(got, refs[i], i), qPrintable(QStringLiteral("początek %1: %2").arg(i + 1).arg(QString::fromStdString(got.error))));
            if (i + 1 < refs.size()) {
                const auto before = reader.seek(refs[i + 1].us - 1);
                QVERIFY2(matches(before, refs[i], i), qPrintable(QStringLiteral("granica po %1").arg(i + 1)));
                const auto next = reader.next();
                QVERIFY2(matches(next, refs[i + 1], i + 1), qPrintable(QStringLiteral("następna po %1").arg(i + 1)));
            }
        }
        // Cofanie przez GOP, 20 kroków w obie strony i 60 kolejnych dla 60 fps/VFR.
        for (int i = 59; i <= 120; ++i) {
            const auto got = reader.seek(refs[static_cast<std::size_t>(i)].us);
            QVERIFY(matches(got, refs[static_cast<std::size_t>(i)], static_cast<std::size_t>(i)));
        }
        for (int i = 120; i >= 39; --i) {
            const auto got = reader.seek(refs[static_cast<std::size_t>(i)].us);
            QVERIFY(matches(got, refs[static_cast<std::size_t>(i)], static_cast<std::size_t>(i)));
        }
        const auto lastDuration = static_cast<std::int64_t>(frames.last().toObject().value(QStringLiteral("duration")).toDouble());
        QVERIFY(lastDuration > 0);
        const auto endUs = (refs.back().pts + lastDuration) * 1000000 / 15360;
        QVERIFY(matches(reader.seek(refs.back().us), refs.back(), refs.size() - 1));
        QCOMPARE(reader.next().status, VideoReadStatus::EndOfStream);
        QCOMPARE(reader.seek(endUs).status, VideoReadStatus::EndOfStream);
        qInfo() << file << "150 frames; B frames" << bFrames << "PTS step variants" << steps.size()
                << "exhaustive seek" << qEnvironmentVariableIsSet("MONTAZ_T17_EXHAUSTIVE_SEEK");
    }
};

QTEST_GUILESS_MAIN(FrameIndexTest)
#include "tst_frame_index.moc"
