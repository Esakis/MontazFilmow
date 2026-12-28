#include "media/VideoReader.h"

#include <QTest>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <set>
#include <vector>

using namespace montaz::media;

namespace {
struct Reference {
    std::int64_t us;
    std::int64_t pts;
    std::uint64_t checksum;
    bool key;
};

// Hash only active YUV pixels, never the padding at the end of each row.
std::uint64_t pixels(const AVFrame &image)
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (int plane = 0; plane < 3; ++plane) {
        const int width = plane == 0 ? image.width : (image.width + 1) / 2;
        const int height = plane == 0 ? image.height : (image.height + 1) / 2;
        for (int y = 0; y < height; ++y) {
            const auto *row = image.data[plane] + static_cast<std::ptrdiff_t>(y) * image.linesize[plane];
            for (int x = 0; x < width; ++x) {
                hash ^= row[x];
                hash *= 1099511628211ULL;
            }
        }
    }
    return hash;
}

bool valid(const VideoReadResult &result)
{
    if (result.status != VideoReadStatus::Frame || !result.frame || !result.frame->image
        || !result.frame->presentationPts || !result.frame->presentationUs) return false;
    const auto &image = *result.frame->image;
    return image.format == AV_PIX_FMT_YUV420P && image.width == 320 && image.height == 180
        && image.data[0] && image.data[1] && image.data[2];
}

bool matches(const VideoReadResult &result, const Reference &expected)
{
    return valid(result) && *result.frame->presentationUs == expected.us
        && *result.frame->presentationPts == expected.pts
        && pixels(*result.frame->image) == expected.checksum;
}
}

class SeekTest : public QObject {
    Q_OBJECT
private slots:
    void seek_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("count");
        QTest::newRow("CFR") << QStringLiteral("seek-cfr.mp4") << 150;
        QTest::newRow("VFR") << QStringLiteral("seek-vfr.mp4") << 120;
    }

    void seek()
    {
        QFETCH(QString, name);
        QFETCH(int, count);
        const QString file = QStringLiteral(FIXTURES_PATH) + QLatin1Char('/') + name;
        const auto path = std::filesystem::path(file.toStdWString());
        VideoReader reader;
        const auto opened = reader.open(path);
        QVERIFY2(bool(opened), opened.error.c_str());
        std::vector<Reference> ref;
        std::set<std::uint64_t> images;
        std::set<std::int64_t> ptsSteps;
        while (true) {
            const auto result = reader.next();
            if (result.status == VideoReadStatus::EndOfStream) break;
            QVERIFY2(valid(result), result.error.c_str());
            const auto &frame = *result.frame;
            const Reference entry{*frame.presentationUs, *frame.presentationPts,
                                  pixels(*frame.image), frame.keyFrame};
            if (!ref.empty()) {
                QVERIFY(entry.us > ref.back().us);
                ptsSteps.insert(entry.pts - ref.back().pts);
            }
            images.insert(entry.checksum);
            ref.push_back(entry);
            QVERIFY(ref.size() <= static_cast<std::size_t>(count));
        }
        QCOMPARE(ref.size(), static_cast<std::size_t>(count));
        QCOMPARE(ref.front().us, std::int64_t(0));
        QVERIFY(images.size() > ref.size() / 2);
        const auto keys = std::count_if(ref.begin(), ref.end(), [](const Reference &r) { return r.key; });
        QVERIFY(keys >= 3);
        if (name.contains(QStringLiteral("vfr"))) QVERIFY(ptsSteps.size() > 1);
        else QCOMPARE(ptsSteps.size(), std::size_t(1));
        qInfo() << name << "frames" << ref.size() << "distinct images" << images.size()
                << "GOP keys" << keys << "PTS steps" << ptsSteps.size()
                << "range us" << ref.front().us << ref.back().us;

        // A separate reader is not warmed by the sequential reference pass.
        VideoReader cold;
        const auto coldOpen = cold.open(path);
        QVERIFY2(bool(coldOpen), coldOpen.error.c_str());
        const auto firstSeek = cold.seek(ref[60].us);
        QVERIFY2(matches(firstSeek, ref[60]), firstSeek.error.c_str());
        QCOMPARE(firstSeek.frame->presentationIndex, std::uint64_t(60));
        const auto afterFirstSeek = cold.next();
        QVERIFY2(matches(afterFirstSeek, ref[61]), afterFirstSeek.error.c_str());
        QCOMPARE(afterFirstSeek.frame->presentationIndex, std::uint64_t(61));
        const auto reopenedCold = cold.open(path);
        QVERIFY2(bool(reopenedCold), reopenedCold.error.c_str());
        QVERIFY(cold.seek(ref.front().us - 1).status == VideoReadStatus::Error);
        const auto firstAfterRejected = cold.next();
        QVERIFY(matches(firstAfterRejected, ref.front()));
        QCOMPARE(firstAfterRejected.frame->presentationIndex, std::uint64_t(0));
        const std::array<std::size_t, 9> jumps{0, 29, 30, 59, 60, 90, 60, 30, 0};
        for (const auto i : jumps) {
            const auto result = cold.seek(ref[i].us);
            QVERIFY2(matches(result, ref[i]), result.error.c_str());
            QCOMPARE(result.frame->presentationIndex, static_cast<std::uint64_t>(i));
            const auto following = cold.next();
            QVERIFY2(matches(following, ref[i + 1]), following.error.c_str());
            QCOMPARE(following.frame->presentationIndex, static_cast<std::uint64_t>(i + 1));
        }
        qInfo() << name << "cold reader: rejected pre-first preserves next; forward/backward GOP seeks and presentation indices verified";

        // The fixtures have a 5 s end; check EOF then resume from EOF.
        QVERIFY(reader.next().status == VideoReadStatus::EndOfStream);
        std::size_t checks = 0;
        auto check = [&](std::int64_t t, std::size_t index) {
            const auto result = reader.seek(t);
            if (!matches(result, ref[index])) {
                qWarning() << "seek mismatch at" << t << "expected frame" << index
                           << "status" << static_cast<int>(result.status)
                           << "error" << result.error.c_str();
                return false;
            }
            const auto next = reader.next();
            if (index + 1 == ref.size()) {
                if (next.status != VideoReadStatus::EndOfStream) return false;
            } else if (!matches(next, ref[index + 1])) {
                qWarning() << "next after seek mismatch at" << t << "expected frame" << index + 1;
                return false;
            }
            ++checks;
            return true;
        };
        QVERIFY(check(ref.front().us, 0));
        // Every start and last microsecond covers VFR gaps and all GOP boundaries.
        for (std::size_t i = 0; i + 1 < ref.size(); ++i) {
            QVERIFY(check(ref[i].us, i));
            QVERIFY(check(ref[i + 1].us - 1, i));
        }
        QVERIFY(check(ref.back().us, ref.size() - 1));
        QVERIFY(check(4999999, ref.size() - 1));
        QVERIFY(reader.seek(5000000).status == VideoReadStatus::EndOfStream);
        QVERIFY(check(ref.front().us, 0));
        QVERIFY(check(ref.front().us, 0));
        // A rejected seek before the first timestamp must preserve the read position.
        QVERIFY(matches(reader.seek(ref.front().us), ref.front()));
        QVERIFY(reader.seek(ref.front().us - 1).status == VideoReadStatus::Error);
        QVERIFY(matches(reader.next(), ref[1]));

        // 100 deterministic forward and 100 backward jumps per fixture.
        for (std::size_t n = 0; n < 100; ++n) {
            const std::size_t low = (n * 37) % (ref.size() / 2);
            const std::size_t high = ref.size() - 1 - ((n * 53) % (ref.size() / 2));
            QVERIFY(check(ref[low].us, low));
            QVERIFY(check(ref[high].us, high));
            QVERIFY(check(ref[low].us, low));
        }
        qInfo() << name << "verified seeks" << checks << "forward/backward pairs" << 100
                << "all interval boundaries, EOF, repeated seek, next";
    }
};

QTEST_GUILESS_MAIN(SeekTest)
#include "tst_seek.moc"
