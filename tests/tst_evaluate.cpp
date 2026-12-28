#include <QTest>

#include "core/Evaluate.h"
#include "core/Validate.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

using namespace montaz::core;

namespace {
Source makeSource()
{
    Source source;
    source.path = "synthetic.mp4";
    source.durationUs = 20000000;
    source.width = 640;
    source.height = 360;
    source.rotationDegrees = 90;
    source.availability = SourceAvailability::Available;
    source.streams = {{4, StreamKind::Video, true}, {7, StreamKind::Audio, true}};
    return source;
}

Clip makeClip(const Source& source, TrackKind track, TimeUs start, TimeUs in, TimeUs out)
{
    Clip clip;
    clip.sourceId = source.id;
    clip.track = track;
    clip.streamIndex = track == TrackKind::Video ? 4 : 7;
    clip.startUs = start;
    clip.inUs = in;
    clip.outUs = out;
    return clip;
}

Track& track(Project& project, TrackKind kind)
{
    return *std::find_if(project.tracks.begin(), project.tracks.end(),
                         [kind](const Track& item) { return item.kind == kind; });
}
}

class EvaluateTest : public QObject {
    Q_OBJECT
private slots:
    void acceptanceBoundaries()
    {
        Project p;
        const Source a = makeSource();
        const Source b = makeSource();
        p.sources = {a, b};
        const Clip ca = makeClip(a, TrackKind::Video, 0, 0, 5000000);
        const Clip cb = makeClip(b, TrackKind::Video, 5000000, 0, 5000000);
        p.clips = {cb, ca};
        QVERIFY(validateProject(p).ok());
        ProjectEvaluator evaluator(p);
        QCOMPARE(evaluator.endUs(), TimeUs(10000000));
        struct Expected { TimeUs time; const Clip* clip; TimeUs source; };
        for (const auto& expected : {Expected{0, &ca, 0}, Expected{4999999, &ca, 4999999},
                                    Expected{5000000, &cb, 0}, Expected{9999999, &cb, 4999999}}) {
            const auto plan = evaluator.evaluate(expected.time);
            QVERIFY(plan.has_value());
            QCOMPARE(plan->timelineUs, expected.time);
            QVERIFY(plan->video.has_value());
            QVERIFY(plan->video->clip.clipId == expected.clip->id);
            QVERIFY(plan->video->clip.sourceId == expected.clip->sourceId);
            QCOMPARE(plan->video->clip.sourceUs, expected.source);
            const auto oneShot = evaluate(p, expected.time);
            QVERIFY(oneShot.has_value());
            QVERIFY(oneShot->video.has_value());
            QVERIFY(oneShot->video->clip.clipId == expected.clip->id);
            QCOMPARE(oneShot->video->clip.sourceUs, expected.source);
        }
        QVERIFY(!evaluator.evaluate(-1));
        QVERIFY(!evaluator.evaluate(10000000));
        QVERIFY(!evaluate(p, 10000000));
    }

    void gapWithMusic()
    {
        Project p;
        const Source s = makeSource();
        p.sources = {s};
        const auto a = makeClip(s, TrackKind::Video, 0, 0, 5000000);
        const auto b = makeClip(s, TrackKind::Video, 6000000, 0, 5000000);
        const auto music = makeClip(s, TrackKind::Music, 0, 0, 12000000);
        p.clips = {b, music, a};
        QVERIFY(validateProject(p).ok());
        ProjectEvaluator evaluator(p);
        for (TimeUs t : {TimeUs(5000000), TimeUs(5999999)}) {
            const auto plan = evaluator.evaluate(t);
            QVERIFY(plan.has_value());
            QVERIFY(!plan->video);
            QCOMPARE(plan->audio.size(), std::size_t(1));
            QVERIFY(plan->audio[0].clip.clipId == music.id);
            QVERIFY(plan->audio[0].clip.sourceId == s.id);
            QCOMPARE(plan->audio[0].clip.sourceUs, t);
        }
        const auto next = evaluator.evaluate(6000000);
        QVERIFY(next && next->video);
        QVERIFY(next->video->clip.clipId == b.id);
        QCOMPARE(next->video->clip.sourceUs, TimeUs(0));
    }

    void emptyAndInvalid()
    {
        Project p;
        ProjectEvaluator evaluator(p);
        QCOMPARE(evaluator.endUs(), TimeUs(0));
        QVERIFY(!evaluator.evaluate(-1));
        QVERIFY(!evaluator.evaluate(0));
        QVERIFY(!evaluate(p, 0));
        p.profile.width = 0;
        QVERIFY(!validateProject(p).ok());
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(ProjectEvaluator(p)), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(evaluate(p, 0)), std::invalid_argument);
    }

    void rateAndHalfOpen()
    {
        Project p;
        const Source s = makeSource();
        p.sources = {s};
        auto c = makeClip(s, TrackKind::Video, 100, 7, 12);
        c.rateNum = 2; c.rateDen = 3;
        p.clips = {c};
        ProjectEvaluator evaluator(p);
        QCOMPARE(evaluator.endUs(), TimeUs(108));
        const auto before = evaluator.evaluate(99);
        QVERIFY(before.has_value());
        QVERIFY(!before->video);
        for (const auto& pair : {std::pair<TimeUs, TimeUs>{100, 7}, {101, 7}, {102, 8}, {107, 11}}) {
            const auto plan = evaluator.evaluate(pair.first);
            QVERIFY(plan && plan->video);
            const auto& result = plan->video->clip;
            QVERIFY(result.clipId == c.id);
            QVERIFY(result.sourceId == s.id);
            QCOMPARE(result.sourceUs, pair.second);
            QCOMPARE(result.startUs, TimeUs(100));
            QCOMPARE(result.endUs, TimeUs(108));
            QCOMPARE(result.inUs, TimeUs(7));
            QCOMPARE(result.outUs, TimeUs(12));
        }
        QVERIFY(!evaluator.evaluate(108));
    }

    void layersEffectsAndMute()
    {
        Project p;
        const Source s = makeSource();
        p.sources = {s};
        auto video = makeClip(s, TrackKind::Video, 10, 100, 200);
        video.effects.grayscale = true;
        auto original = makeClip(s, TrackKind::Original, 10, 200, 300);
        auto music = makeClip(s, TrackKind::Music, 10, 300, 400);
        auto voice = makeClip(s, TrackKind::Voice, 10, 400, 500);
        original.audio = {-2.0, 3, 4}; music.audio = {-5.0, 5, 6}; voice.audio = {1.0, 7, 8};
        p.clips = {voice, video, music, original};
        Cue cue; cue.startUs = 10; cue.endUs = 110; cue.text = "Zażółć";
        p.cues = {cue};
        QVERIFY(validateProject(p).ok());
        const auto plan = evaluate(p, 15);
        QVERIFY(plan && plan->video);
        QVERIFY(plan->video->clip.clipId == video.id);
        QVERIFY(plan->video->clip.trackId == track(p, TrackKind::Video).id);
        QCOMPARE(plan->video->clip.sourceUs, TimeUs(105));
        QVERIFY(plan->video->effects.grayscale);
        QCOMPARE(plan->video->geometry.sourceWidth, 640);
        QCOMPARE(plan->video->geometry.sourceHeight, 360);
        QCOMPARE(plan->video->geometry.rotationDegrees, 90);
        QCOMPARE(plan->audio.size(), std::size_t(3));
        const Clip expected[] = {original, music, voice};
        for (std::size_t i = 0; i < 3; ++i) {
            QVERIFY(plan->audio[i].clip.clipId == expected[i].id);
            QVERIFY(plan->audio[i].clip.sourceId == s.id);
            QVERIFY(plan->audio[i].clip.trackId == track(p, expected[i].track).id);
            QVERIFY(plan->audio[i].clip.track == expected[i].track);
            QCOMPARE(plan->audio[i].clip.sourceUs, expected[i].inUs + 5);
            QCOMPARE(plan->audio[i].parameters.gainDb, expected[i].audio.gainDb);
            QCOMPARE(plan->audio[i].parameters.fadeInUs, expected[i].audio.fadeInUs);
            QCOMPARE(plan->audio[i].parameters.fadeOutUs, expected[i].audio.fadeOutUs);
        }
        QCOMPARE(plan->captions.size(), std::size_t(1));
        QVERIFY(plan->captions[0].id == cue.id);
        for (auto kind : {TrackKind::Video, TrackKind::Original, TrackKind::Music, TrackKind::Voice, TrackKind::Captions}) {
            Project muted = p;
            track(muted, kind).muted = true;
            const auto result = evaluate(muted, 15);
            QVERIFY(result.has_value());
            if (kind == TrackKind::Video) QVERIFY(!result->video);
            else QVERIFY(result->video.has_value());
            QCOMPARE(result->audio.size(), kind == TrackKind::Original || kind == TrackKind::Music || kind == TrackKind::Voice
                     ? std::size_t(2) : std::size_t(3));
            for (const auto& audio : result->audio) QVERIFY(audio.clip.track != kind);
            QCOMPARE(result->captions.size(), kind == TrackKind::Captions ? std::size_t(0) : std::size_t(1));
        }
    }

    void audioAndCaptionEnd()
    {
        Project p;
        const Source s = makeSource(); p.sources = {s};
        p.clips = {makeClip(s, TrackKind::Video, 0, 0, 10), makeClip(s, TrackKind::Music, 0, 0, 20)};
        ProjectEvaluator audioEnd(p);
        QCOMPARE(audioEnd.endUs(), TimeUs(20));
        const auto lastAudio = audioEnd.evaluate(19);
        QVERIFY(lastAudio && !lastAudio->video);
        QCOMPARE(lastAudio->audio.size(), std::size_t(1));
        QVERIFY(!audioEnd.evaluate(20));
        Project mutedAudio = p;
        track(mutedAudio, TrackKind::Music).muted = true;
        ProjectEvaluator mutedAudioEnd(mutedAudio);
        QCOMPARE(mutedAudioEnd.endUs(), TimeUs(20));
        const auto silentLast = mutedAudioEnd.evaluate(19);
        QVERIFY(silentLast && silentLast->audio.empty());
        Cue later; later.startUs = 15; later.endUs = 30; later.text = "później";
        Cue first; first.startUs = 12; first.endUs = 20; first.text = "pierwszy";
        Cue tie; tie.startUs = 12; tie.endUs = 25; tie.text = "drugi";
        p.cues = {later, first, tie};
        ProjectEvaluator captionEnd(p);
        QCOMPARE(captionEnd.endUs(), TimeUs(30));
        const auto beforeCaptions = captionEnd.evaluate(11);
        QVERIFY(beforeCaptions && beforeCaptions->captions.empty());
        const auto atCaptionStart = captionEnd.evaluate(12);
        QVERIFY(atCaptionStart);
        QCOMPARE(atCaptionStart->captions.size(), std::size_t(2));
        const auto active = captionEnd.evaluate(15);
        QVERIFY(active);
        QCOMPARE(active->captions.size(), std::size_t(3));
        QVERIFY(active->captions[0].id == first.id);
        QVERIFY(active->captions[1].id == tie.id);
        QVERIFY(active->captions[2].id == later.id);
        const auto boundary = captionEnd.evaluate(20);
        QVERIFY(boundary);
        QCOMPARE(boundary->captions.size(), std::size_t(2));
        QVERIFY(boundary->captions[0].id == tie.id);
        QVERIFY(boundary->captions[1].id == later.id);
        QVERIFY(boundary->audio.empty());
        QVERIFY(!captionEnd.evaluate(30));
        track(p, TrackKind::Captions).muted = true;
        ProjectEvaluator muted(p);
        QCOMPARE(muted.endUs(), TimeUs(30));
        const auto last = muted.evaluate(29);
        QVERIFY(last && last->captions.empty());
    }

    void identityAndOwnedPlan()
    {
        std::optional<FramePlan> saved;
        Id expectedClip, expectedTrack;
        {
            Project p;
            Source s = makeSource();
            s.id = "abcdefab-cdef-abcd-efab-cdefabcdefab";
            s.path = std::filesystem::path(L"żółty.mp4");
            p.sources = {s};
            auto c = makeClip(s, TrackKind::Video, 0, 0, 100);
            c.sourceId = "ABCDEFAB-CDEF-ABCD-EFAB-CDEFABCDEFAB";
            c.effects.grayscale = true;
            p.clips = {c};
            Cue cue; cue.startUs = 0; cue.endUs = 100; cue.text = "Zażółć";
            p.cues = {cue};
            expectedClip = c.id; expectedTrack = track(p, TrackKind::Video).id;
            QVERIFY(validateProject(p).ok());
            ProjectEvaluator evaluator(p);
            p.sources.clear(); p.clips.clear(); p.cues.clear();
            saved = evaluator.evaluate(10);
        }
        QVERIFY(saved && saved->video);
        QVERIFY(saved->video->clip.clipId == expectedClip);
        QVERIFY(saved->video->clip.trackId == expectedTrack);
        QVERIFY(saved->video->clip.sourceId == "abcdefab-cdef-abcd-efab-cdefabcdefab");
        QVERIFY(saved->video->clip.sourcePath == std::filesystem::path(L"żółty.mp4"));
        QCOMPARE(saved->video->clip.sourceUs, TimeUs(10));
        QVERIFY(saved->video->effects.grayscale);
        QCOMPARE(saved->captions.size(), std::size_t(1));
        QVERIFY(saved->captions[0].text == "Zażółć");
    }

    void reusedLargeIndex()
    {
        constexpr int count = 3000;
        Project p;
        const Source s = makeSource(); p.sources = {s};
        std::vector<Id> ids;
        ids.reserve(count);
        for (int i = 0; i < count; ++i) {
            auto c = makeClip(s, TrackKind::Video, TimeUs(i) * 1000, 100, 900);
            ids.push_back(c.id);
            p.clips.push_back(std::move(c));
        }
        std::reverse(p.clips.begin(), p.clips.end());
        QVERIFY(validateProject(p).ok());
        ProjectEvaluator evaluator(p);
        QCOMPARE(evaluator.endUs(), TimeUs(count - 1) * 1000 + 800);
        for (int j = 0; j < count; ++j) {
            const int i = (j * 1703) % count;
            for (TimeUs offset : {TimeUs(0), TimeUs(399), TimeUs(799)}) {
                const auto plan = evaluator.evaluate(TimeUs(i) * 1000 + offset);
                QVERIFY(plan && plan->video);
                QVERIFY(plan->video->clip.clipId == ids[static_cast<std::size_t>(i)]);
                QVERIFY(plan->video->clip.sourceId == s.id);
                QCOMPARE(plan->video->clip.sourceUs, TimeUs(100) + offset);
            }
            if (i < count - 1) {
                const auto gap = evaluator.evaluate(TimeUs(i) * 1000 + 800);
                QVERIFY(gap && !gap->video);
            }
        }
    }
};

QTEST_APPLESS_MAIN(EvaluateTest)
#include "tst_evaluate.moc"
