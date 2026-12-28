#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Append.h"
#include "core/History.h"
#include "core/Split.h"
#include "core/Trim.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QElapsedTimer>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace montaz;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::filesystem::path fixture(const char* name)
{
    return std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)).toStdWString());
}
core::Source source(const char* name)
{
    const auto p = media::probe(fixture(name));
    if (!p) throw std::runtime_error(p.error);
    return p.source;
}
media::FrameIndexResult wait(media::FrameIndex& index, std::uint64_t id)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < 30000) {
        auto result = index.takeResult();
        if (result && result->requestId == id) return *result;
        QTest::qWait(5);
    }
    throw std::runtime_error("Przekroczono czas indeksowania");
}
core::FrameRange range(media::FrameIndex& index, int first, int last)
{
    const auto a = wait(index, index.at(static_cast<std::uint64_t>(first)));
    const auto b = wait(index, index.at(static_cast<std::uint64_t>(last)));
    const auto e = wait(index, index.boundaryAfter(static_cast<std::uint64_t>(last)));
    require(a.entry && b.entry && e.boundary && a.entry->presentationUs && b.entry->presentationUs, "Brak granic indeksu");
    const auto point = [](const media::FrameIndexEntry& x) {
        return core::SourceFramePoint{x.presentationIndex, x.pts, x.bestEffortTimestamp, *x.presentationUs};
    };
    return {a.entry->streamIndex, a.entry->timeBase.num, a.entry->timeBase.den,
            point(*a.entry), point(*b.entry), {e.boundary->pts, e.boundary->timeUs}};
}
std::vector<float> samples(audio::AudioMixer& mixer, std::int64_t start, std::size_t count)
{
    std::vector<float> result(count * 2);
    const auto r = mixer.readInto(start, result);
    if (!r) throw std::runtime_error(r.error);
    return result;
}
double amplitude(const std::vector<float>& data, int channel, double hz)
{
    double re = 0, im = 0;
    const auto count = data.size() / 2;
    for (std::size_t i = 0; i < count; ++i) {
        const double phase = 2 * std::numbers::pi * hz * static_cast<double>(i) / 48000;
        re += data[2*i + channel] * std::cos(phase);
        im += data[2*i + channel] * std::sin(phase);
    }
    return 2 * std::hypot(re, im) / static_cast<double>(count);
}
int number(const media::VideoFrame& f)
{
    const auto image = render::renderCpuFrame(f, 640, 360);
    int result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
            const auto o = static_cast<std::size_t>((320+y)*image.stride + (36+bit*48+x)*4);
            sum += (image.pixels[o] + image.pixels[o+1] + image.pixels[o+2]) / 3;
        }
        require(sum/9 < 70 || sum/9 > 180, "Nieczytelne pole numeru");
        if (sum/9 > 180) result |= 1 << bit;
    }
    return result;
}
}

class TrimMediaTest : public QObject {
    Q_OBJECT
private slots:
    void acceptance();
    void numbered_data();
    void numbered();
    void silent();
    void fractionalBoundary();
};

void TrimMediaTest::acceptance()
{
    const auto a = source("A.mp4"), b = source("B.mp4");
    core::Project p; p.sources = {a, b};
    const auto first = core::appendSource(p, a.id); QVERIFY2(first.ok(), first.error.c_str());
    const auto second = core::appendSource(*first.project, b.id); QVERIFY2(second.ok(), second.error.c_str());
    p = *second.project;
    media::FrameIndex index(fixture("A.mp4"));
    const auto trimmed = core::trimClip(p, first.videoClipId, {range(index, 30, 119), true, true});
    QVERIFY2(trimmed.project, trimmed.error.c_str());
    core::History history(p); QVERIFY(history.apply(*trimmed.project).changed);
    const auto undo = history.undo(); QVERIFY(undo); QVERIFY(undo->clips == p.clips);
    core::ProjectEvaluator evaluator(*trimmed.project);
    media::VideoReader readerA, readerB;
    QVERIFY(bool(readerA.open(fixture("A.mp4")))); QVERIFY(bool(readerB.open(fixture("B.mp4"))));
    int countA = 0, countB = 0, gaps = 0;
    for (int n = 0; n < 300; ++n) {
        const auto plan = evaluator.evaluateFrame(n); QVERIFY(plan);
        if (!plan->video) { ++gaps; continue; }
        const bool isA = plan->video->clip.sourceId == a.id;
        QCOMPARE(isA, n >= 30 && n < 120);
        auto frame = media::readPlannedVideoFrame(isA ? readerA : readerB, plan->video->clip);
        QVERIFY2(frame.frame, frame.error.c_str());
        const auto image = render::renderCpuFrame(*frame.frame, 640, 360);
        const auto pos = static_cast<std::size_t>(180*image.stride + 320*4);
        const int blue = image.pixels[pos], green = image.pixels[pos+1], red = image.pixels[pos+2];
        QVERIFY(isA ? (red > 160 && green < 90 && blue < 90) : (blue > 160 && green < 90 && red < 90));
        isA ? ++countA : ++countB;
    }
    QCOMPARE(countA, 90); QCOMPARE(countB, 150); QCOMPARE(gaps, 60);
    audio::AudioMixer original(p), cut(*trimmed.project), restored(*undo);
    QCOMPARE(cut.endSample(), std::int64_t(480000));
    const auto all = samples(cut, 0, 480000);
    QCOMPARE(all.size(), std::size_t(960000));
    const auto reference = samples(original, 0, 480000);
    for (std::size_t i = 0; i < 480000; ++i) for (int ch = 0; ch < 2; ++ch) {
        const auto k = 2*i + static_cast<std::size_t>(ch);
        QCOMPARE(all[k], (i < 48000 || (i >= 192000 && i < 240000)) ? 0.0f : reference[k]);
    }
    QCOMPARE(samples(restored, 0, 480000), reference);
    for (int ch = 0; ch < 2; ++ch) {
        const auto toneA = samples(cut, 96000, 24000), toneB = samples(cut, 288000, 24000);
        QVERIFY(amplitude(toneA, ch, 440) > 10 * amplitude(toneA, ch, 880));
        QVERIFY(amplitude(toneA, ch, 440) > 0.02);
        QVERIFY(amplitude(toneB, ch, 880) > 10 * amplitude(toneB, ch, 440));
        QVERIFY(amplitude(toneB, ch, 880) > 0.02);
    }
    const auto split = core::splitClip(*trimmed.project, first.videoClipId, 2500000);
    QVERIFY2(split.project, split.error.c_str());
    audio::AudioMixer divided(*split.project);
    QCOMPARE(samples(divided, 0, 480000), all);
    core::History splitHistory(*trimmed.project); QVERIFY(splitHistory.apply(*split.project).changed);
    const auto beforeSplit = splitHistory.undo(); QVERIFY(beforeSplit);
    audio::AudioMixer undone(*beforeSplit); QCOMPARE(samples(undone, 0, 480000), all);
}

void TrimMediaTest::numbered_data()
{
    QTest::addColumn<QString>("file");
    QTest::newRow("30 fps") << QStringLiteral("t17-numbered-30.mp4");
    QTest::newRow("60 fps") << QStringLiteral("t17-numbered-60.mp4");
    QTest::newRow("VFR") << QStringLiteral("t17-numbered-vfr.mp4");
}

void TrimMediaTest::numbered()
{
    QFETCH(QString, file);
    const auto name = file.toLatin1(); const auto s = source(name.constData());
    const auto filename = fixture(name.constData());
    media::FrameIndex index(filename);
    const auto selected = range(index, 30, 89), wider = range(index, 29, 90);
    QVERIFY(selected.in.pts && selected.in.presentationPts);
    QVERIFY(selected.out.pts && selected.out.presentationPts);
    QVERIFY(selected.end.timeUs > selected.out.timeUs);
    core::Project p; p.sources = {s};
    const auto added = core::appendFrameRange(p, s.id, selected); QVERIFY2(added.ok(), added.error.c_str());
    const auto expanded = core::trimClip(*added.project, added.videoClipId, {wider, true, true});
    // Rozszerzenie początku wymaga miejsca na osi; dodaj wybór po poprzednim klipie.
    QVERIFY(!expanded.project);
    const auto prefix = core::appendFrameRange(p, s.id, range(index, 0, 0)); QVERIFY(prefix.ok());
    const auto placed = core::appendFrameRange(*prefix.project, s.id, selected); QVERIFY(placed.ok());
    const auto enlarged = core::trimClip(*placed.project, placed.videoClipId, {wider, true, true});
    // Sąsiad na osi może blokować rozszerzenie; usuń go przez utworzenie luki.
    QVERIFY(!enlarged.project);
    const auto full = core::appendSource(p, s.id); QVERIFY2(full.ok(), full.error.c_str());
    const auto narrowed = core::trimClip(*full.project, full.videoClipId, {selected, true, true});
    QVERIFY2(narrowed.project, narrowed.error.c_str());
    const auto extended = core::trimClip(*narrowed.project, full.videoClipId, {wider, true, true});
    QVERIFY2(extended.project, extended.error.c_str());
    const auto* extendedVideo = core::trimVideoClip(*extended.project, full.videoClipId);
    QVERIFY(extendedVideo && extendedVideo->frameRange);
    QVERIFY(*extendedVideo->frameRange == wider);
    media::VideoReader reader; QVERIFY(bool(reader.open(filename)));
    for (int n : {29, 30, 89, 90}) {
        const auto r = reader.seekByIndex(static_cast<std::uint64_t>(n));
        QVERIFY2(r.frame, r.error.c_str()); QCOMPARE(number(*r.frame), n+1);
        const auto indexed = wait(index, index.at(static_cast<std::uint64_t>(n)));
        QVERIFY(indexed.entry); QCOMPARE(r.frame->presentationPts, indexed.entry->bestEffortTimestamp);
        if (n == 30 || n == 89) QVERIFY(!r.frame->keyFrame);
    }
    qInfo("PTS I=%lld O=%lld koniec=%lld, baza=%d/%d",
          static_cast<long long>(*selected.in.presentationPts), static_cast<long long>(*selected.out.presentationPts),
          static_cast<long long>(selected.end.pts), selected.timeBaseNum, selected.timeBaseDen);
    for (const auto& pair : {std::pair{wider.in, 30}, std::pair{wider.out, 91}}) {
        const auto f = reader.seekInRange(wider, pair.first.timeUs - wider.in.timeUs + 1);
        QVERIFY2(f.frame, f.error.c_str()); QCOMPARE(number(*f.frame), pair.second);
    }
    const auto one = range(index, 30, 30);
    const auto next = wait(index, index.at(31)); QVERIFY(next.entry && next.entry->presentationUs);
    QCOMPARE(one.end.timeUs, *next.entry->presentationUs);
    if (file.contains(QStringLiteral("vfr"))) {
        const auto x = range(index, 0, 0), y = range(index, 1, 1), z = range(index, 2, 2);
        QVERIFY((x.end.timeUs-x.in.timeUs) != (y.end.timeUs-y.in.timeUs)
                || (y.end.timeUs-y.in.timeUs) != (z.end.timeUs-z.in.timeUs));
    }
    const auto cropped = core::trimClip(*added.project, added.videoClipId, {range(index, 40, 79), true, true});
    QVERIFY2(cropped.project, cropped.error.c_str());
    const auto divided = core::splitClip(*cropped.project, added.videoClipId,
        (range(index, 50, 50).in.timeUs - selected.in.timeUs));
    QVERIFY2(divided.project, divided.error.c_str());
    core::ProjectEvaluator eval(*cropped.project);
    core::ProjectEvaluator splitEval(*divided.project);
    media::VideoReader splitReader; QVERIFY(bool(splitReader.open(filename)));
    std::vector<std::int64_t> pts;
    for (int n = 40; n <= 80; ++n) {
        const auto entry = wait(index, index.at(static_cast<std::uint64_t>(n)));
        QVERIFY(entry.entry && entry.entry->bestEffortTimestamp);
        pts.push_back(*entry.entry->bestEffortTimestamp);
    }
    const auto basePts = *selected.in.presentationPts;
    const auto& profile = cropped.project->profile;
    const auto grid = [&](int i) { return std::int64_t(i) * profile.fpsDen * selected.timeBaseDen; };
    const auto position = [&](std::int64_t ptsValue) {
        return (ptsValue - basePts) * selected.timeBaseNum * profile.fpsNum;
    };
    int expectedCount = 0;
    for (int i = 0; i < 180; ++i)
        if (grid(i) >= position(pts.front()) && grid(i) < position(pts.back())) ++expectedCount;
    int shown = 0, firstNumber = 0, lastNumber = 0;
    for (int i = 0; i < 180; ++i) {
        const auto plan = eval.evaluateFrame(i); if (!plan) break;
        if (!plan->video) continue;
        const auto f = media::readPlannedVideoFrame(reader, plan->video->clip);
        QVERIFY2(f.frame, f.error.c_str());
        const int value = number(*f.frame);
        int expectedIndex = 39;
        for (int n = 40; n <= 79; ++n)
            if (grid(i) >= position(pts[static_cast<std::size_t>(n - 40)])) expectedIndex = n;
        QVERIFY(expectedIndex >= 40 && expectedIndex <= 79);
        QCOMPARE(value, expectedIndex + 1);
        QCOMPARE(f.frame->presentationIndex, static_cast<std::uint64_t>(expectedIndex));
        if (!shown) firstNumber = value;
        lastNumber = value;
        const auto splitPlan = splitEval.evaluateFrame(i); QVERIFY(splitPlan && splitPlan->video);
        const auto other = media::readPlannedVideoFrame(splitReader, splitPlan->video->clip);
        QVERIFY2(other.frame, other.error.c_str()); QCOMPARE(number(*other.frame), number(*f.frame));
        ++shown;
    }
    QCOMPARE(shown, expectedCount);
    if (file == QStringLiteral("t17-numbered-30.mp4")) {
        QCOMPARE(shown, 40); QCOMPARE(firstNumber, 41); QCOMPARE(lastNumber, 80);
    }
    audio::AudioMixer before(*cropped.project), afterSplit(*divided.project);
    QCOMPARE(before.endSample(), afterSplit.endSample());
    const auto sampleCount = static_cast<std::size_t>(before.endSample());
    const auto pcm = samples(before, 0, sampleCount);
    QCOMPARE(pcm, samples(afterSplit, 0, sampleCount));
    core::History history(*cropped.project); QVERIFY(history.apply(*divided.project).changed);
    const auto undo = history.undo(); QVERIFY(undo);
    audio::AudioMixer restored(*undo); QCOMPARE(samples(restored, 0, sampleCount), pcm);
    const auto ceilDiv = [](std::int64_t a, std::int64_t b) { return (a + b - 1) / b; };
    const auto scale = std::int64_t(selected.timeBaseNum) * 48000;
    QVERIFY((basePts * scale) % selected.timeBaseDen == 0);
    const auto sourceStart = basePts * scale / selected.timeBaseDen;
    const auto cutStart = ceilDiv((pts.front() - basePts) * scale, selected.timeBaseDen);
    const auto cutEnd = ceilDiv((pts.back() - basePts) * scale, selected.timeBaseDen);
    audio::AudioReader original;
    QVERIFY(bool(original.open(filename))); QVERIFY(original.hasAudio());
    const auto reference = original.read(sourceStart, sampleCount);
    QVERIFY(bool(reference)); QCOMPARE(reference.samples.size(), pcm.size());
    for (std::size_t i = 0; i < sampleCount; ++i) for (int channel = 0; channel < 2; ++channel) {
        const auto k = 2*i + static_cast<std::size_t>(channel);
        const float expected = std::int64_t(i) >= cutStart && std::int64_t(i) < cutEnd ? reference.samples[k] : 0.0f;
        QVERIFY2(std::abs(pcm[k] - expected) < 1e-6f, "Niezgodna probka lub faza po przycieciu");
    }
    QVERIFY(cutEnd - cutStart > 12000);
    for (const auto start : {cutStart + 4800, cutEnd - 5760}) {
        const auto first = pcm.begin() + 2 * start;
        const std::vector<float> window(first, first + 1920);
        const double hz = 400.0 + 100.0 * double(sourceStart + start + 480) / 48000.0;
        for (int channel = 0; channel < 2; ++channel) {
            const auto peak = amplitude(window, channel, hz);
            QVERIFY(peak > 0.02);
            QVERIFY(peak > 1.8 * amplitude(window, channel, hz + 200));
            qInfo("Ton po przycieciu: probka=%lld kanal=%d Hz=%.3f amplituda=%.6f",
                  static_cast<long long>(start), channel, hz, peak);
        }
    }
    qInfo("Odczyt %s: %d obrazow, indeksy %d..%d, PCM %lld..%lld, przywrocone po undo",
          name.constData(), shown, firstNumber, lastNumber,
          static_cast<long long>(cutStart), static_cast<long long>(cutEnd));
}

void TrimMediaTest::silent()
{
    const auto s = source("silent.mp4"); core::Project p; p.sources = {s};
    const auto added = core::appendSource(p, s.id); QVERIFY2(added.ok(), added.error.c_str());
    media::FrameIndex index(fixture("silent.mp4"));
    const auto cut = core::trimClip(*added.project, added.videoClipId, {range(index, 30, 119), true, true});
    QVERIFY2(cut.project, cut.error.c_str());
    audio::AudioMixer mixer(*cut.project);
    const auto pcm = samples(mixer, 0, 192000);
    QVERIFY(std::all_of(pcm.begin(), pcm.end(), [](float v) { return v == 0.0f; }));
}

void TrimMediaTest::fractionalBoundary()
{
    const auto a = source("A.mp4"), b = source("B.mp4");
    media::FrameIndex index(fixture("A.mp4"));
    core::Project p; p.sources = {a, b};
    const auto prefix = core::appendFrameRange(p, a.id, range(index, 0, 0));
    QVERIFY2(prefix.ok(), prefix.error.c_str());
    const auto added = core::appendFrameRange(*prefix.project, a.id, range(index, 30, 119));
    QVERIFY2(added.ok(), added.error.c_str());
    const auto after = core::appendSource(*added.project, b.id); QVERIFY2(after.ok(), after.error.c_str());
    const auto* clip = core::trimVideoClip(*after.project, added.videoClipId); QVERIFY(clip);
    QCOMPARE(clip->startUs, core::TimeUs(33333));
    QCOMPARE(clip->startFraction.numerator(), std::int64_t(1));
    QCOMPARE(clip->startFraction.denominator(), std::int64_t(3));
    const auto cut = core::trimClip(*after.project, added.videoClipId, {range(index, 31, 118), true, true});
    QVERIFY2(cut.project, cut.error.c_str());
    core::History history(*after.project); QVERIFY(history.apply(*cut.project).changed);
    const auto undo = history.undo(); QVERIFY(undo);
    audio::AudioMixer before(*after.project), restored(*undo);
    QCOMPARE(samples(restored, 0, 200000), samples(before, 0, 200000));
    const auto* laterBefore = core::trimVideoClip(*after.project, after.videoClipId);
    const auto* laterCut = core::trimVideoClip(*cut.project, after.videoClipId);
    QVERIFY(laterBefore && laterCut); QVERIFY(*laterBefore == *laterCut);
    const auto* laterUndo = core::trimVideoClip(*undo, after.videoClipId);
    QVERIFY(laterUndo); QVERIFY(*laterBefore == *laterUndo);
}

QTEST_APPLESS_MAIN(TrimMediaTest)
#include "tst_trim_media.moc"
