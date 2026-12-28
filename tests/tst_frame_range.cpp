#include "app/EditorController.h"
#include "core/Append.h"
#include "media/FrameIndex.h"

#include <QDir>
#include <QElapsedTimer>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <vector>

using namespace montaz;

namespace {
QString fixture(const char* name)
{
    return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name));
}

int number(const QImage& image)
{
    if (image.width() < 64 || image.height() < 36) return -1;
    int result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        const int cx = qRound((36 + bit * 48) * image.width() / 640.0);
        const int cy = qRound(320 * image.height() / 360.0);
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                sum += qGray(image.pixel(cx + dx, cy + dy));
        const int mean = sum / 9;
        if (mean > 180) result |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return result;
}

std::optional<media::FrameIndexResult> await(media::FrameIndex& index, std::uint64_t id)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 30000) {
        auto result = index.takeResult();
        if (result && result->requestId == id) return result;
        QTest::qWait(5);
    }
    return {};
}

std::optional<core::FrameRange> reference(media::FrameIndex& index, int first, int last)
{
    auto a = await(index, index.at(static_cast<std::uint64_t>(first)));
    auto b = await(index, index.at(static_cast<std::uint64_t>(last)));
    auto end = await(index, index.boundaryAfter(static_cast<std::uint64_t>(last)));
    if (!a || !b || !end || a->status != media::VideoReadStatus::Frame
        || b->status != media::VideoReadStatus::Frame || end->status != media::VideoReadStatus::Frame
        || !a->entry || !b->entry || !end->boundary
        || !a->entry->presentationUs || !b->entry->presentationUs) return {};
    const auto point = [](const media::FrameIndexEntry& e) {
        return core::SourceFramePoint{e.presentationIndex, e.pts, e.bestEffortTimestamp, *e.presentationUs};
    };
    return core::FrameRange{a->entry->streamIndex, a->entry->timeBase.num, a->entry->timeBase.den,
                            point(*a->entry), point(*b->entry),
                            {end->boundary->pts, end->boundary->timeUs}};
}

bool waitImports(app::EditorController& c)
{
    QElapsedTimer timer;
    timer.start();
    while (c.importing() && timer.elapsed() < 30000) QTest::qWait(10);
    return !c.importing();
}

QString sourceId(app::EditorController& c, int row)
{
    auto* model = c.sourceModel();
    return model->data(model->index(row, 0), app::SourceModel::SourceIdRole).toString();
}

void seekSource(app::EditorController& c, int index)
{
    QVERIFY(c.requestSourceFrame(index));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex() == index, 30000);
    QCOMPARE(number(c.previewImage()), index + 1);
    QVERIFY(c.canMarkSourceFrame());
}

void checkPair(const core::Project& project, const core::FrameRange& range,
               std::size_t offset, qint64 start, qint64 exactEnd = -1)
{
    QVERIFY(project.clips.size() >= offset + 2);
    const auto& video = project.clips[offset];
    const auto& audio = project.clips[offset + 1];
    QCOMPARE(video.track, core::TrackKind::Video);
    QCOMPARE(audio.track, core::TrackKind::Original);
    QCOMPARE(video.sourceId, audio.sourceId);
    QVERIFY(video.id != audio.id);
    QVERIFY(video.linkId && audio.linkId);
    QVERIFY(*video.linkId == *audio.linkId);
    QVERIFY(video.frameRange && audio.frameRange);
    QVERIFY(*video.frameRange == range);
    QVERIFY(*audio.frameRange == range);
    QCOMPARE(video.streamIndex, range.streamIndex);
    const auto source = std::find_if(project.sources.begin(), project.sources.end(),
        [&](const core::Source& item) { return item.id == video.sourceId; });
    QVERIFY(source != project.sources.end());
    const auto audioStream = core::defaultStreamIndex(*source, core::TrackKind::Original);
    QVERIFY(audioStream);
    QCOMPARE(audio.streamIndex, *audioStream);
    QCOMPARE(video.startUs, start);
    QCOMPARE(audio.startUs, start);
    QCOMPARE(video.inUs, range.in.timeUs);
    QCOMPARE(audio.inUs, range.in.timeUs);
    QCOMPARE(video.outUs, range.end.timeUs);
    QCOMPARE(audio.outUs, range.end.timeUs);
    const auto end = exactEnd < 0 ? start + range.durationUs() : exactEnd;
    QCOMPARE(core::clipEndUs(video), end);
    QCOMPARE(core::clipEndUs(audio), end);
}
}

class FrameRangeTest : public QObject {
    Q_OBJECT
private slots:
    void k3_data();
    void k3();
    void defaultAndCorrections();
    void vfrAndTwoRanges();
    void silentAndWarning();
    void consecutiveSingleFrames();
    void fractionalRateCore();
};

void FrameRangeTest::k3_data()
{
    QTest::addColumn<int>("first");
    QTest::addColumn<int>("last");
    QTest::newRow("31-90") << 30 << 89;
    QTest::newRow("31-31") << 30 << 30;
    QTest::newRow("33-33") << 32 << 32;
    QTest::newRow("149-150") << 148 << 149;
}

void FrameRangeTest::k3()
{
    QFETCH(int, first);
    QFETCH(int, last);
    const QString path = fixture("t17-numbered-30.mp4");
    media::FrameIndex index(std::filesystem::path(path.toStdWString()));
    const auto expected = reference(index, first, last);
    QVERIFY2(expected, "Nie udało się odczytać granic z indeksu T17");
    QCOMPARE(expected->frameCount(), static_cast<std::uint64_t>(last - first + 1));
    if (first == 30 && last == 89) {
        QCOMPARE(expected->in.timeUs, std::int64_t(1000000));
        QCOMPARE(expected->end.timeUs, std::int64_t(3000000));
        QCOMPARE(expected->durationUs(), std::int64_t(2000000));
    }
    app::EditorController c;
    c.importUrls({QUrl::fromLocalFile(path)});
    QVERIFY(waitImports(c));
    QCOMPARE(c.sourceModel()->rowCount(), 1);
    QVERIFY(c.openSource(sourceId(c, 0)));
    seekSource(c, first);
    QVERIFY(c.markSourceIn());
    seekSource(c, last);
    QVERIFY(c.markSourceOut());
    QTRY_COMPARE_WITH_TIMEOUT(number(c.sourceInThumbnail()), first + 1, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(c.sourceOutThumbnail()), last + 1, 30000);
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QCOMPARE(c.sourceRange().value(QStringLiteral("frameCount")).toULongLong(), quint64(last - first + 1));
    QCOMPARE(c.sourceRange().value(QStringLiteral("inTimeUs")).toLongLong(), qint64(expected->in.timeUs));
    QCOMPARE(c.sourceRange().value(QStringLiteral("outTimeUs")).toLongLong(), qint64(expected->out.timeUs));
    QCOMPARE(c.sourceRange().value(QStringLiteral("endTimeUs")).toLongLong(), qint64(expected->end.timeUs));
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    QCOMPARE(c.project().clips.size(), std::size_t(2));
    checkPair(c.project(), *expected, 0, 0);
    QCOMPARE(c.timelineDurationUs(), expected->durationUs());
    QCOMPARE(c.sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(first));
    QCOMPARE(c.sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(last));
    QCOMPARE(number(c.sourceInThumbnail()), first + 1);
    QCOMPARE(number(c.sourceOutThumbnail()), last + 1);
    const qint64 count = last - first + 1;
    c.showFilm();
    for (int n = first; n <= last; ++n) {
        const qint64 frame = n - first;
        QVERIFY(c.requestPreview(frame * 1000000 / 30));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex() == frame, 30000);
        QCOMPARE(c.sourceFrameIndex(), qint64(n));
        QCOMPARE(number(c.previewImage()), n + 1);
    }
    const qint64 finalProject = count - 1;
    static_cast<void>(c.stepFrame(1));
    QTest::qWait(500);
    QCOMPARE(c.projectFrameIndex(), finalProject);
    QCOMPARE(c.sourceFrameIndex(), qint64(last));
    QCOMPARE(number(c.previewImage()), last + 1);
    // Pierwszy punkt siatki po wybranych klatkach nie może leżeć w klipie.
    QVERIFY2(c.timelineDurationUs() <= count * 1000000 / 30,
             "Zaokrąglony czas klipu zawiera nadmiarową klatkę projektu");
}

void FrameRangeTest::defaultAndCorrections()
{
    const QString path = fixture("t17-numbered-30.mp4");
    media::FrameIndex index(std::filesystem::path(path.toStdWString()));
    const auto full = reference(index, 0, 149);
    QVERIFY(full);
    app::EditorController c;
    c.importUrls({QUrl::fromLocalFile(path), QUrl::fromLocalFile(fixture("t17-numbered-60.mp4"))});
    QVERIFY(waitImports(c));
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    const auto firstId = sourceId(c, 0);
    const auto secondId = sourceId(c, 1);
    QVERIFY(c.openSource(firstId));
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceFrameCount(), qint64(150), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().contains(QStringLiteral("inIndex")), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().contains(QStringLiteral("outIndex")), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(c.sourceInThumbnail()), 1, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(c.sourceOutThumbnail()), 150, 30000);
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    QCOMPARE(c.project().clips.size(), std::size_t(2));
    checkPair(c.project(), *full, 0, 0);
    seekSource(c, 89);
    QVERIFY(c.markSourceIn());
    seekSource(c, 30);
    QVERIFY(c.markSourceOut());
    const auto revision = c.documentRevision();
    const auto duration = c.timelineDurationUs();
    QVERIFY(!c.appendSourceRange());
    QVERIFY(!c.appendError().trimmed().isEmpty());
    QCOMPARE(c.documentRevision(), revision);
    QCOMPARE(c.timelineDurationUs(), duration);
    QCOMPARE(c.project().clips.size(), std::size_t(2));
    QVERIFY(c.goToSourceIn());
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceFrameIndex(), qint64(89), 30000);
    QCOMPARE(number(c.previewImage()), 90);
    QVERIFY(c.goToSourceOut());
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceFrameIndex(), qint64(30), 30000);
    QCOMPARE(number(c.previewImage()), 31);
    QVERIFY(c.markSourceIn());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    QCOMPARE(c.project().clips.size(), std::size_t(4));
    c.clearSourceRange();
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149), 30000);
    QVERIFY(c.requestSourceFrame(100));
    QVERIFY(!c.canMarkSourceFrame());
    QVERIFY(!c.markSourceIn());
    QVERIFY(!c.markSourceOut());
    QVERIFY(c.openSource(secondId));
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceFrameCount(), qint64(150), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().contains(QStringLiteral("inIndex")), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().contains(QStringLiteral("outIndex")), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149), 30000);
    seekSource(c, 20);
    QCOMPARE(number(c.previewImage()), 21);
    QVERIFY(c.openSource(firstId));
    QTRY_COMPARE_WITH_TIMEOUT(c.sourceFrameCount(), qint64(150), 30000);
    QCOMPARE(c.sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0));
    QCOMPARE(c.sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149));
}

void FrameRangeTest::vfrAndTwoRanges()
{
    const QString path = fixture("t17-numbered-vfr.mp4");
    media::FrameIndex index(std::filesystem::path(path.toStdWString()));
    const auto a = reference(index, 30, 45);
    const auto b = reference(index, 70, 90);
    QVERIFY(a && b);
    const qint64 aTicks = a->end.pts - *a->in.presentationPts;
    const qint64 bTicks = b->end.pts - *b->in.presentationPts;
    QCOMPARE(a->timeBaseNum, b->timeBaseNum);
    QCOMPARE(a->timeBaseDen, b->timeBaseDen);
    const auto fromTicks = [&](qint64 ticks) { return ticks * a->timeBaseNum * 1000000LL / a->timeBaseDen; };
    const qint64 aUs = fromTicks(aTicks);
    const qint64 sumUs = fromTicks(aTicks + bTicks);
    QCOMPARE(aTicks, qint64(10240));
    QCOMPARE(bTicks, qint64(13312));
    QCOMPARE(aUs, qint64(666666));
    QCOMPARE(sumUs, qint64(1533333));
    std::vector<media::FrameIndexEntry> entries;
    for (int i = 0; i < 150; ++i) {
        const auto result = await(index, index.at(static_cast<std::uint64_t>(i)));
        QVERIFY(result && result->status == media::VideoReadStatus::Frame && result->entry);
        QVERIFY(result->entry->bestEffortTimestamp && result->entry->presentationUs);
        entries.push_back(*result->entry);
    }
    QVERIFY(core::validateFrameRange(*a).empty());
    QCOMPARE(a->frameCount(), std::uint64_t(16));
    QVERIFY(a->durationUs() > 16 * 1000000 / 30);
    app::EditorController c;
    c.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(path)});
    QVERIFY(waitImports(c));
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    QVERIFY(c.appendSource(sourceId(c, 0)));
    auto inverted = *a;
    std::swap(inverted.in, inverted.out);
    QVERIFY(!core::validateFrameRange(inverted).empty());
    const auto rejected = core::appendFrameRange(c.project(), sourceId(c, 1).toStdString(), inverted);
    QVERIFY(!rejected.ok());
    QVERIFY(!rejected.error.empty());
    QCOMPARE(c.project().clips.size(), std::size_t(2));
    auto invalidBase = *a;
    invalidBase.timeBaseDen += 1;
    const auto rejectedBase = core::appendFrameRange(c.project(), sourceId(c, 1).toStdString(), invalidBase);
    QVERIFY(!rejectedBase.ok());
    QVERIFY(!rejectedBase.error.empty());
    auto invalidStream = *a;
    invalidStream.streamIndex += 100;
    QVERIFY(!core::appendFrameRange(c.project(), sourceId(c, 1).toStdString(), invalidStream).ok());
    auto invalidEnd = *a;
    invalidEnd.end.timeUs = invalidEnd.in.timeUs;
    QVERIFY(!core::validateFrameRange(invalidEnd).empty());
    QVERIFY(!core::appendFrameRange(c.project(), sourceId(c, 1).toStdString(), invalidEnd).ok());
    invalidEnd = *a;
    invalidEnd.end.pts = *invalidEnd.in.presentationPts;
    QVERIFY(!core::validateFrameRange(invalidEnd).empty());
    auto missingPts = *a;
    missingPts.in.presentationPts.reset();
    QVERIFY(!core::validateFrameRange(missingPts).empty());
    QCOMPARE(c.project().clips.size(), std::size_t(2));
    const qint64 start = c.timelineDurationUs();
    QVERIFY(c.openSource(sourceId(c, 1)));
    seekSource(c, 30); QVERIFY(c.markSourceIn());
    seekSource(c, 45); QVERIFY(c.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    seekSource(c, 70); QVERIFY(c.markSourceIn());
    seekSource(c, 90); QVERIFY(c.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    QCOMPARE(c.project().clips.size(), std::size_t(6));
    checkPair(c.project(), *a, 2, start, start + aUs);
    checkPair(c.project(), *b, 4, start + aUs, start + sumUs);
    QVERIFY(c.project().clips[2].id != c.project().clips[4].id);
    QVERIFY(c.project().clips[2].linkId != c.project().clips[4].linkId);
    QCOMPARE(c.timelineDurationUs(), start + sumUs);
    c.showFilm();
    for (qint64 frame = start * 30 / 1000000; frame * 1000000 / 30 < c.timelineDurationUs(); ++frame) {
        const qint64 time = frame * 1000000 / 30;
        const bool second = time >= start + aUs;
        const auto& range = second ? *b : *a;
        const qint64 elapsed = time - (second ? start + aUs : start);
        const auto firstIndex = static_cast<std::size_t>(range.in.presentationIndex);
        const auto lastIndex = static_cast<std::size_t>(range.out.presentationIndex);
        const auto basePts = *entries.at(firstIndex).bestEffortTimestamp;
        std::size_t expected = firstIndex;
        for (std::size_t i = firstIndex + 1; i <= lastIndex; ++i) {
            const auto deltaPts = *entries.at(i).bestEffortTimestamp - basePts;
            const qint64 carryPts = second ? aTicks : 0;
            const qint64 relativeUs = fromTicks(carryPts + deltaPts) - fromTicks(carryPts);
            if (relativeUs > elapsed) break;
            expected = i;
        }
        QVERIFY(expected >= range.in.presentationIndex && expected <= range.out.presentationIndex);
        QVERIFY(c.requestPreview(time));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex() == frame, 30000);
        QCOMPARE(c.sourceFrameIndex(), static_cast<qint64>(expected));
        QCOMPARE(number(c.previewImage()), static_cast<int>(expected + 1));
        QVERIFY(c.sourceTimeUs().isValid());
        QCOMPARE(c.sourceTimeUs().toLongLong(), *entries.at(expected).presentationUs);
        QCOMPARE(c.sourcePresentationPts().toLongLong(), *entries.at(expected).bestEffortTimestamp);
    }
}

void FrameRangeTest::silentAndWarning()
{
    const QString path = fixture("t17-numbered-60.mp4");
    media::FrameIndex index(std::filesystem::path(path.toStdWString()));
    const auto first = reference(index, 0, 0);
    const auto second = reference(index, 1, 1);
    QVERIFY(first && second);
    app::EditorController c;
    c.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(path)});
    QVERIFY(waitImports(c));
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    QVERIFY(c.appendSource(sourceId(c, 0)));
    auto project = c.project();
    auto& source = project.sources[1];
    const auto video = core::defaultStreamIndex(source, core::TrackKind::Video);
    QVERIFY(video);
    for (auto& stream : source.streams) if (stream.kind == core::StreamKind::Audio) stream.kind = core::StreamKind::Other;
    const auto result = core::appendFrameRange(project, source.id, *first);
    QVERIFY2(result.ok(), result.error.c_str());
    QCOMPARE(result.project->clips.size(), project.clips.size() + 1);
    const auto& clip = result.project->clips.back();
    QCOMPARE(clip.track, core::TrackKind::Video);
    QCOMPARE(clip.streamIndex, *video);
    QVERIFY(!clip.linkId);
    QVERIFY(clip.frameRange && *clip.frameRange == *first);
    QCOMPARE(clip.startUs, qint64(5000000));
    QVERIFY2(result.warning.empty(), "Pierwsza klatka 60 fps trafia w punkt siatki 5 s");
    const auto next = core::appendFrameRange(*result.project, source.id, *second);
    QVERIFY2(next.ok(), next.error.c_str());
    QCOMPARE(next.project->clips.back().startUs, qint64(5016666));
    const qint64 secondEnd = core::clipEndUs(next.project->clips.back());
    QVERIFY2(!next.warning.empty(), "Drugi zakres nie trafia w żadną klatkę projektu");
    QVERIFY(c.openSource(sourceId(c, 1)));
    seekSource(c, 0); QVERIFY(c.markSourceIn()); QVERIFY(c.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    QVERIFY2(c.appendWarning().trimmed().isEmpty(), qPrintable(c.appendWarning()));
    seekSource(c, 1); QVERIFY(c.markSourceIn()); QVERIFY(c.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
    QVERIFY(!c.appendWarning().trimmed().isEmpty());

    app::EditorController silent;
    silent.importUrls({QUrl::fromLocalFile(fixture("silent.mp4"))});
    QVERIFY(waitImports(silent));
    QCOMPARE(silent.sourceModel()->rowCount(), 1);
    QVERIFY(silent.openSource(sourceId(silent, 0)));
    QTRY_VERIFY_WITH_TIMEOUT(!silent.previewLoading() && silent.sourceFrameIndex() == 0, 30000);
    QVERIFY(silent.markSourceIn()); QVERIFY(silent.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(silent.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY2(silent.appendSourceRange(), qPrintable(silent.appendError()));
    QCOMPARE(silent.project().clips.size(), std::size_t(1));
    const auto& silentClip = silent.project().clips.front();
    QCOMPARE(silentClip.track, core::TrackKind::Video);
    QVERIFY(!silentClip.linkId);
    QVERIFY(silentClip.frameRange);
    QCOMPARE(secondEnd, qint64(5033333));
}

void FrameRangeTest::consecutiveSingleFrames()
{
    app::EditorController c;
    c.importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4"))});
    QVERIFY(waitImports(c));
    QCOMPARE(c.sourceModel()->rowCount(), 1);
    QVERIFY(c.openSource(sourceId(c, 0)));
    QList<qint64> ends;
    for (int i = 0; i < 6; ++i) {
        seekSource(c, i);
        QVERIFY(c.markSourceIn()); QVERIFY(c.markSourceOut());
        QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
        QVERIFY2(c.appendSourceRange(), qPrintable(c.appendError()));
        QCOMPARE(c.project().clips.size(), std::size_t((i + 1) * 2));
        ends.push_back(c.timelineDurationUs());
    }
    qInfo() << "Sześć kolejnych końców osi [us]:" << ends;
    c.showFilm();
    for (int i = 0; i < 6; ++i) {
        QVERIFY(c.requestPreview(i * 1000000LL / 30));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex() == i, 30000);
        QCOMPARE(c.sourceFrameIndex(), qint64(i));
        QCOMPARE(number(c.previewImage()), i + 1);
    }
    static_cast<void>(c.stepFrame(1)); QTest::qWait(500);
    QCOMPARE(c.projectFrameIndex(), qint64(5));
    QCOMPARE(c.sourceFrameIndex(), qint64(5));
    QCOMPARE(number(c.previewImage()), 6);
    const QList<qint64> expectedEnds{33333, 66666, 100000, 133333, 166666, 200000};
    QCOMPARE(ends, expectedEnds);
}

void FrameRangeTest::fractionalRateCore()
{
    core::Project project;
    core::Source source;
    source.path = "synthetic-30000-1001.mp4";
    source.durationUs = 10000000;
    source.width = 1920; source.height = 1080;
    source.availability = core::SourceAvailability::Available;
    core::Stream video;
    video.index = 0; video.kind = core::StreamKind::Video; video.isDefault = true;
    video.width = 1920; video.height = 1080;
    video.timeBaseNum = 1; video.timeBaseDen = 30000;
    video.fpsNum = 30000; video.fpsDen = 1001;
    source.streams.push_back(video);
    project.sources.push_back(source);
    const core::SourceFramePoint point{0, 0, 0, 0};
    const core::FrameRange range{0, 1, 30000, point, point, {1001, 33366}};
    QVERIFY(core::validateFrameRange(range).empty());
    QList<qint64> ends;
    for (int i = 1; i <= 30; ++i) {
        auto result = core::appendFrameRange(project, source.id, range);
        QVERIFY2(result.ok(), result.error.c_str());
        project = std::move(*result.project);
        const qint64 expected = qint64(i) * 1001LL * 1000000LL / 30000LL;
        ends.push_back(core::projectEndUs(project));
        QCOMPARE(ends.back(), expected);
        if (i == 3) QCOMPARE(ends.back(), qint64(100100));
        if (i == 30) QCOMPARE(ends.back(), qint64(1001000));
    }
    qInfo() << "30000/1001, sumy z surowych PTS:" << ends;
}

QTEST_MAIN(FrameRangeTest)
#include "tst_frame_range.moc"
