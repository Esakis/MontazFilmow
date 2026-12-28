#include "core/Append.h"
#include "core/Evaluate.h"
#include "core/Split.h"
#include "core/Trim.h"
#include "core/Validate.h"

#include <QTest>

#include <algorithm>
#include <limits>
#include <vector>

using namespace montaz::core;

namespace {
Source source(bool audio = true)
{
    Source s; s.durationUs = 5000000; s.width = 640; s.height = 360; s.fpsNum = 30;
    Stream v; v.index = 0; v.kind = StreamKind::Video; v.width = 640; v.height = 360;
    v.fpsNum = 30; v.durationUs = s.durationUs; v.timeBaseNum = 1; v.timeBaseDen = 30;
    s.streams.push_back(v);
    if (audio) { Stream a; a.index = 1; a.kind = StreamKind::Audio; a.durationUs = s.durationUs; s.streams.push_back(a); }
    return s;
}

FrameRange range(int first, int last)
{
    const auto point = [](int n) {
        return SourceFramePoint{static_cast<std::uint64_t>(n), n, n, static_cast<TimeUs>(n) * 1000000 / 30};
    };
    return {0, 1, 30, point(first), point(last),
            {last + 1, static_cast<TimeUs>(last + 1) * 1000000 / 30}};
}

std::vector<const Clip*> clips(const Project& p, TrackKind track)
{
    std::vector<const Clip*> result;
    for (const auto& clip : p.clips) if (clip.track == track) result.push_back(&clip);
    std::sort(result.begin(), result.end(), [](const Clip* a, const Clip* b) { return a->startUs < b->startUs; });
    return result;
}

TrimSelection selection(int first, int last)
{
    return {range(first, last), true, true};
}
}

class TrimTest : public QObject {
    Q_OBJECT
private slots:
    void acceptance();
    void silent();
    void neighboursAndBounds();
    void sourceRangeAndSplit();
    void variableFrameTimes();
    void singleFrameAndInvalid();
    void oneSidedCoverage();
    void validateIndexedCoverage();
    void signedPreciseOffsets();
};

void TrimTest::acceptance()
{
    Project p; const auto a = source(), b = source(); p.sources = {a, b};
    const auto first = appendSource(p, a.id); QVERIFY2(first.ok(), first.error.c_str());
    const auto second = appendSource(*first.project, b.id); QVERIFY2(second.ok(), second.error.c_str());
    p = *second.project;
    const auto before = p.clips;
    const auto soundId = clips(p, TrackKind::Original).front()->id;
    const auto result = trimClip(p, soundId, selection(30, 119));
    QVERIFY2(result.project.has_value(), result.error.c_str());
    QCOMPARE(result.videoId, first.videoClipId);
    QVERIFY(p.clips == before);
    const auto video = clips(*result.project, TrackKind::Video);
    const auto audio = clips(*result.project, TrackKind::Original);
    QCOMPARE(video.size(), std::size_t(2)); QCOMPARE(audio.size(), std::size_t(2));
    for (const auto* c : {video[0], audio[0]}) {
        QCOMPARE(c->startUs, TimeUs(1000000)); QCOMPARE(c->inUs, TimeUs(1000000));
        QCOMPARE(c->outUs, TimeUs(4000000)); QCOMPARE(clipEndUs(*c), TimeUs(4000000));
        QVERIFY(c->frameRange); QVERIFY(*c->frameRange == range(30, 119));
    }
    QVERIFY(video[0]->linkId && audio[0]->linkId); QCOMPARE(*video[0]->linkId, *audio[0]->linkId);
    QCOMPARE(video[1]->startUs, TimeUs(5000000)); QCOMPARE(audio[1]->startUs, TimeUs(5000000));
    ProjectEvaluator evaluator(*result.project);
    const auto gap = evaluator.evaluate(500000); QVERIFY(gap); QVERIFY(!gap->video); QVERIFY(gap->audio.empty());
    const auto middle = evaluator.evaluate(2000000); QVERIFY(middle); QVERIFY(middle->video);
    QCOMPARE(middle->video->clip.sourceUs, TimeUs(2000000));
    QCOMPARE(middle->audio.size(), std::size_t(1)); QCOMPARE(middle->audio[0].clip.sourceUs, TimeUs(2000000));
    const auto after = evaluator.evaluate(4500000); QVERIFY(after); QVERIFY(!after->video); QVERIFY(after->audio.empty());
}

void TrimTest::signedPreciseOffsets()
{
    const auto left = subtractPreciseTime({1, Submicrosecond(1,3)}, {2, Submicrosecond(2,3)});
    QCOMPARE(left.wholeUs, std::int64_t(-2));
    QCOMPARE(left.fraction.numerator(), std::uint32_t(2));
    QCOMPARE(left.fraction.denominator(), std::uint32_t(3));
    const auto crossed = addSignedPreciseTime(left, {2, Submicrosecond(2,3)});
    QCOMPARE(crossed.wholeUs,std::int64_t(1));
    QCOMPARE(crossed.fraction.numerator(),std::uint32_t(1));
    QCOMPARE(crossed.fraction.denominator(),std::uint32_t(3));
    const auto negativeCarry = addSignedPreciseTime({-1, Submicrosecond(2,3)}, {0, Submicrosecond(2,3)});
    QCOMPARE(negativeCarry.wholeUs,std::int64_t(0));
    QCOMPARE(negativeCarry.fraction.numerator(),std::uint32_t(1));
    QCOMPARE(negativeCarry.fraction.denominator(),std::uint32_t(3));
    QVERIFY_EXCEPTION_THROWN(static_cast<void>(addPreciseTime({0,{}},{-1,{}})),std::invalid_argument);
    QVERIFY_EXCEPTION_THROWN(static_cast<void>(addSignedPreciseTime(
        {std::numeric_limits<std::int64_t>::max(),Submicrosecond(2,3)},{0,Submicrosecond(1,3)})),std::overflow_error);
    QVERIFY_EXCEPTION_THROWN(static_cast<void>(addSignedPreciseTime(
        {std::numeric_limits<std::int64_t>::min(),{}},{-1,{}})),std::overflow_error);
    const auto scaled = scalePreciseTime(left, Rate(3,2));
    QCOMPARE(scaled.wholeUs, std::int64_t(-2));
    QCOMPARE(scaled.fraction.numerator(), std::uint32_t(0));
    const auto carry = addPreciseTime({0, Submicrosecond(2,3)}, {0, Submicrosecond(2,3)});
    QCOMPARE(carry.wholeUs, std::int64_t(1));
    QCOMPARE(carry.fraction.numerator(), std::uint32_t(1));
    QCOMPARE(carry.fraction.denominator(), std::uint32_t(3));
    QCOMPARE(sampleIndexAtOrAfter(PreciseTimeUs{-21, Submicrosecond(1,6)}), std::int64_t(-1));
    QCOMPARE(sampleIndexAtOrAfter(PreciseTimeUs{-20, {}}), std::int64_t(0));
    QCOMPARE(sampleIndexAtOrAfter(PreciseTimeUs{-42, Submicrosecond(1,3)}), std::int64_t(-2));
    QCOMPARE(sampleIndexAtOrAfter(PreciseTimeUs{20, Submicrosecond(5,6)}), std::int64_t(1));
    QCOMPARE(sampleIndexAtOrAfter(PreciseTimeUs{41, Submicrosecond(2,3)}), std::int64_t(2));
    Clip clip; clip.startUs=1000000; clip.inUs=2500000; clip.outUs=4000000;
    clip.sourceAnchor=ClipSourceAnchor{1000000,1500000};
    const auto timing=trimTiming(clip,source().streams.front());
    QCOMPARE(timing.audioTimelineOrigin.wholeUs,std::int64_t(-500000));
    QCOMPARE(timing.audioSourceOrigin.wholeUs,std::int64_t(1000000));
    QCOMPARE(timing.sourceIn.wholeUs,std::int64_t(2500000));
}

void TrimTest::silent()
{
    Project p; const auto s = source(false); p.sources = {s};
    const auto a = appendSource(p, s.id); QVERIFY2(a.ok(), a.error.c_str());
    const auto r = trimClip(*a.project, a.videoClipId, selection(30, 119));
    QVERIFY2(r.project.has_value(), r.error.c_str());
    QVERIFY(clips(*r.project, TrackKind::Original).empty());
    const auto v = clips(*r.project, TrackKind::Video); QCOMPARE(v.size(), std::size_t(1));
    QCOMPARE(v[0]->startUs, TimeUs(1000000)); QCOMPARE(clipEndUs(*v[0]), TimeUs(4000000));
}

void TrimTest::neighboursAndBounds()
{
    Project p; const auto a = source(), b = source(); p.sources = {a, b};
    const auto x = appendSource(p, a.id); QVERIFY(x.ok());
    const auto y = appendSource(*x.project, b.id); QVERIFY(y.ok()); p = *y.project;
    const auto cropped = trimClip(p, x.videoClipId, selection(30, 119)); QVERIFY2(cropped.project, cropped.error.c_str());
    const auto restored = trimClip(*cropped.project, x.videoClipId, selection(0, 149));
    QVERIFY2(restored.project, restored.error.c_str());
    const auto v = clips(*restored.project, TrackKind::Video);
    QCOMPARE(v[0]->startUs, TimeUs(0)); QCOMPARE(clipEndUs(*v[0]), TimeUs(5000000));
    QCOMPARE(v[1]->id, y.videoClipId); QCOMPARE(v[1]->startUs, TimeUs(5000000));
    const auto invalid = trimClip(*restored.project, x.videoClipId, selection(0, 150));
    QVERIFY(!invalid.project); QVERIFY(!invalid.error.empty());
    QVERIFY(!trimVideoClip(p, "nieistniejacy"));
    const auto split = splitClip(p, x.videoClipId, 2000000); QVERIFY2(split.project, split.error.c_str());
    const auto snapshot = split.project->clips;
    const auto collision = trimClip(*split.project, split.rightVideoClipId, selection(30, 149));
    QVERIFY(!collision.project); QVERIFY(!collision.error.empty());
    QVERIFY(split.project->clips == snapshot);
}

void TrimTest::sourceRangeAndSplit()
{
    Project p; const auto s = source(); p.sources = {s};
    const auto a = appendFrameRange(p, s.id, range(30, 119)); QVERIFY2(a.ok(), a.error.c_str());
    const auto r = trimClip(*a.project, a.videoClipId, selection(60, 89));
    QVERIFY2(r.project, r.error.c_str());
    const auto v = clips(*r.project, TrackKind::Video);
    QCOMPARE(v[0]->startUs, TimeUs(1000000)); QCOMPARE(v[0]->inUs, TimeUs(2000000));
    QCOMPARE(v[0]->outUs, TimeUs(3000000)); QCOMPARE(clipEndUs(*v[0]), TimeUs(2000000));
    const auto split = splitClip(*a.project, a.videoClipId, 1000000); QVERIFY2(split.project, split.error.c_str());
    const auto cut = trimClip(*split.project, split.rightVideoClipId, selection(75, 104));
    QVERIFY2(cut.project, cut.error.c_str());
    const auto parts = clips(*cut.project, TrackKind::Video);
    QCOMPARE(parts.size(), std::size_t(2)); QCOMPARE(clipEndUs(*parts[0]), TimeUs(1000000));
    QCOMPARE(parts[1]->startUs, TimeUs(1500000)); QCOMPARE(parts[1]->inUs, TimeUs(2500000));
    QCOMPARE(parts[1]->outUs, TimeUs(3500000));
}

void TrimTest::variableFrameTimes()
{
    Project p; auto s = source(); s.streams[0].timeBaseDen = 1000; p.sources = {s};
    const auto a = appendSource(p, s.id); QVERIFY(a.ok());
    FrameRange vfr{0, 1, 1000, {3, 100, 100, 100000}, {5, 245, 245, 245000}, {310, 310000}};
    const auto r = trimClip(*a.project, a.videoClipId, {vfr, true, true});
    QVERIFY2(r.project, r.error.c_str());
    const auto v = clips(*r.project, TrackKind::Video), audio = clips(*r.project, TrackKind::Original);
    QCOMPARE(v[0]->startUs, TimeUs(100000)); QCOMPARE(v[0]->inUs, TimeUs(100000));
    QCOMPARE(v[0]->outUs, TimeUs(310000)); QCOMPARE(clipEndUs(*v[0]), TimeUs(310000));
    QVERIFY(v[0]->frameRange && *v[0]->frameRange == vfr);
    QCOMPARE(audio[0]->inUs, v[0]->inUs); QCOMPARE(audio[0]->outUs, v[0]->outUs);
}

void TrimTest::singleFrameAndInvalid()
{
    Project p; const auto s = source(); p.sources = {s};
    const auto a = appendSource(p, s.id); QVERIFY(a.ok());
    for (int n : {0, 30, 149}) {
        const auto r = trimClip(*a.project, a.videoClipId, selection(n, n));
        QVERIFY2(r.project, r.error.c_str());
        const auto v = clips(*r.project, TrackKind::Video);
        QCOMPARE(v[0]->inUs, range(n, n).in.timeUs); QCOMPARE(v[0]->outUs, range(n, n).end.timeUs);
        QVERIFY(v[0]->outUs > v[0]->inUs);
    }
    auto invalid = selection(30, 30); invalid.frames.end = {30, 1000000};
    const auto before = a.project->clips;
    const auto r = trimClip(*a.project, a.videoClipId, invalid);
    QVERIFY(!r.project); QVERIFY(!r.error.empty()); QVERIFY(a.project->clips == before);
}

void TrimTest::oneSidedCoverage()
{
    Project p; const auto s = source(); p.sources = {s};
    const auto added = appendSource(p, s.id); QVERIFY2(added.ok(), added.error.c_str());
    p = *added.project;
    const auto before = p.clips;

    // Both selections omit one second at the edge that must stay unchanged.
    for (const auto& request : {TrimSelection{range(30, 119), false, true},
                                TrimSelection{range(30, 119), true, false}}) {
        const auto result = trimClip(p, added.videoClipId, request);
        QVERIFY(p.clips == before);
        if (!result.project) {
            QVERIFY2(!result.error.empty(), "Niespójny zakres nie może zostać uznany za brak zmiany");
            continue;
        }
        const auto video = clips(*result.project, TrackKind::Video);
        const auto audio = clips(*result.project, TrackKind::Original);
        QCOMPARE(video.size(), std::size_t(1)); QCOMPARE(audio.size(), std::size_t(1));
        for (const auto* c : {video[0], audio[0]}) {
            QCOMPARE(c->startUs, request.snapStart ? TimeUs(1000000) : TimeUs(0));
            QCOMPARE(c->inUs, request.snapStart ? TimeUs(1000000) : TimeUs(0));
            QCOMPARE(c->outUs, request.snapEnd ? TimeUs(4000000) : TimeUs(5000000));
            if (c->frameRange) {
                QVERIFY(c->frameRange->in.timeUs <= c->inUs);
                QVERIFY(c->frameRange->end.timeUs >= c->outUs);
            }
        }
        ProjectEvaluator evaluator(*result.project);
        const auto t = request.snapStart ? TimeUs(4999999) : TimeUs(0);
        const auto sample = evaluator.evaluate(t); QVERIFY(sample); QVERIFY(sample->video);
        QCOMPARE(sample->video->clip.sourceUs, t);
        if (sample->video->clip.exactFrameRangeOffset) {
            QVERIFY(!(*sample->video->clip.exactFrameRangeOffset < PreciseTimeUs{0, {}}));
        }
    }

    for (const auto& request : {TrimSelection{range(0, 119), false, true},
                                TrimSelection{range(30, 149), true, false}}) {
        const auto result = trimClip(p, added.videoClipId, request);
        QVERIFY2(result.project, result.error.c_str());
        const auto video = clips(*result.project, TrackKind::Video);
        const auto audio = clips(*result.project, TrackKind::Original);
        for (const auto* c : {video[0], audio[0]}) {
            QCOMPARE(c->startUs, request.snapStart ? TimeUs(1000000) : TimeUs(0));
            QCOMPARE(c->inUs, request.snapStart ? TimeUs(1000000) : TimeUs(0));
            QCOMPARE(c->outUs, request.snapEnd ? TimeUs(4000000) : TimeUs(5000000));
            QVERIFY(c->frameRange && *c->frameRange == request.frames);
        }
        const auto unchanged = trimClip(*result.project, added.videoClipId, request);
        QVERIFY(!unchanged.project); QVERIFY(unchanged.error.empty());
        QVERIFY(p.clips == before);
    }
    const auto unchanged = trimClip(p, added.videoClipId, selection(0, 149));
    QVERIFY(!unchanged.project); QVERIFY(unchanged.error.empty());
    QVERIFY(p.clips == before);
}

void TrimTest::validateIndexedCoverage()
{
    Project p; const auto s = source(); p.sources = {s};
    const auto added = appendSource(p, s.id); QVERIFY2(added.ok(), added.error.c_str());
    const auto trimmed = trimClip(*added.project, added.videoClipId, selection(0, 119));
    QVERIFY2(trimmed.project, trimmed.error.c_str());
    QVERIFY(validateProject(*trimmed.project));

    // Mutate both linked clips consistently so pair validation cannot mask the defect.
    for (const auto& incomplete : {range(30, 119), range(0, 89)}) {
        Project broken = *trimmed.project;
        for (auto& clip : broken.clips) {
            QVERIFY(clip.trimTiming);
            clip.frameRange = incomplete;
            clip.trimTiming->frameIn = trimFrameTime(s.streams[0], incomplete.in.timeUs,
                                                      *incomplete.in.presentationPts);
        }
        const auto validation = validateProject(broken);
        QVERIFY2(!validation, "Walidacja dopuściła klip poza zakresem indeksu o jedną sekundę");
    }

    // A real split inside a frame retains the wider indexed range for both halves.
    const auto split = splitClip(*trimmed.project, added.videoClipId, 1010000);
    QVERIFY2(split.project, split.error.c_str());
    const auto validation = validateProject(*split.project);
    QVERIFY2(validation, validation.error.c_str());
    const auto video = clips(*split.project, TrackKind::Video);
    QCOMPARE(video.size(), std::size_t(2));
    QCOMPARE(video[0]->outUs, TimeUs(1010000));
    QCOMPARE(video[1]->inUs, TimeUs(1010000));
    QVERIFY(video[0]->frameRange && video[1]->frameRange);
    QVERIFY(*video[0]->frameRange == range(0, 119));
    QVERIFY(*video[1]->frameRange == range(0, 119));
}

QTEST_APPLESS_MAIN(TrimTest)
#include "tst_trim.moc"
