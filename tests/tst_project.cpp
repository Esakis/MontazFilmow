#include <QTest>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <regex>
#include <stdexcept>
#include <tuple>

#include "core/Project.h"
#include "core/Validate.h"

using namespace montaz::core;

namespace {
Source source()
{
    Source s;
    s.path = "synthetic.mp4";
    s.durationUs = 10000000;
    s.width = 1920;
    s.height = 1080;
    s.availability = SourceAvailability::Available;
    s.streams = {{0, StreamKind::Video, true}, {1, StreamKind::Audio, true}};
    return s;
}

Clip clip(const Source& s, TrackKind track = TrackKind::Video)
{
    Clip c;
    c.sourceId = s.id;
    c.track = track;
    c.streamIndex = track == TrackKind::Video ? 0 : 1;
    c.outUs = 5000000;
    return c;
}

Project validProject()
{
    Project p;
    p.sources.push_back(source());
    p.clips.push_back(clip(p.sources.front()));
    return p;
}

// Compare every field so a failed validation cannot silently rewrite the input.
bool same(const Project& a, const Project& b)
{
    if (std::tie(a.schemaVersion, a.id, a.profile.width, a.profile.height,
                 a.profile.fpsNum, a.profile.fpsDen, a.profile.fit, a.profile.colorSpace)
        != std::tie(b.schemaVersion, b.id, b.profile.width, b.profile.height,
                    b.profile.fpsNum, b.profile.fpsDen, b.profile.fit, b.profile.colorSpace)
        || a.sources.size() != b.sources.size() || a.clips.size() != b.clips.size()
        || a.cues.size() != b.cues.size() || a.tracks.size() != b.tracks.size()) return false;
    for (std::size_t i = 0; i < a.sources.size(); ++i) {
        const auto& x = a.sources[i]; const auto& y = b.sources[i];
        if (std::tie(x.id, x.path, x.durationUs, x.width, x.height, x.rotationDegrees,
                     x.fpsNum, x.fpsDen, x.availability)
            != std::tie(y.id, y.path, y.durationUs, y.width, y.height, y.rotationDegrees,
                        y.fpsNum, y.fpsDen, y.availability) || x.streams.size() != y.streams.size()) return false;
        for (std::size_t j = 0; j < x.streams.size(); ++j) {
            const auto& u = x.streams[j]; const auto& v = y.streams[j];
            if (std::tie(u.index, u.kind, u.isDefault, u.startUs, u.durationUs)
                != std::tie(v.index, v.kind, v.isDefault, v.startUs, v.durationUs)) return false;
        }
    }
    for (std::size_t i = 0; i < a.clips.size(); ++i) {
        const auto& x = a.clips[i]; const auto& y = b.clips[i];
        if (std::tie(x.id, x.sourceId, x.streamIndex, x.track, x.startUs, x.inUs, x.outUs,
                     x.rateNum, x.rateDen, x.linkId, x.effects.grayscale, x.audio.gainDb,
                     x.audio.fadeInUs, x.audio.fadeOutUs)
            != std::tie(y.id, y.sourceId, y.streamIndex, y.track, y.startUs, y.inUs, y.outUs,
                        y.rateNum, y.rateDen, y.linkId, y.effects.grayscale, y.audio.gainDb,
                        y.audio.fadeInUs, y.audio.fadeOutUs)) return false;
    }
    for (std::size_t i = 0; i < a.cues.size(); ++i) {
        const auto& x = a.cues[i]; const auto& y = b.cues[i];
        if (std::tie(x.id, x.startUs, x.endUs, x.text, x.style.fontFamily)
            != std::tie(y.id, y.startUs, y.endUs, y.text, y.style.fontFamily)) return false;
    }
    for (std::size_t i = 0; i < a.tracks.size(); ++i) {
        const auto& x = a.tracks[i]; const auto& y = b.tracks[i];
        if (std::tie(x.id, x.kind, x.muted) != std::tie(y.id, y.kind, y.muted)) return false;
    }
    return true;
}

void rejectedWithoutChange(Project& p)
{
    const Project before = p;
    const auto first = validateProject(p);
    QVERIFY(!first.ok());
    QVERIFY(!first.error.empty());
    QVERIFY(same(p, before));
    const auto second = validateProject(p);
    QVERIFY(!second.ok());
    QVERIFY(first.error == second.error);
    QVERIFY(same(p, before));
}
}

class ProjectTest : public QObject {
    Q_OBJECT
private slots:
    void emptyAndIdentity()
    {
        Project p;
        QVERIFY(validateProject(p).ok());
        QVERIFY(!validateForExport(p).ok());
        QCOMPARE(projectEndUs(p), TimeUs(0));
        p = validProject();
        const Project copy = p;
        const std::regex uuid("[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}");
        QVERIFY(std::regex_match(p.id, uuid));
        QVERIFY(std::regex_match(p.sources[0].id, uuid));
        QVERIFY(std::regex_match(p.clips[0].id, uuid));
        QVERIFY(validateProject(p).ok());
        QVERIFY(validateForExport(p).ok());
        QVERIFY(same(p, copy));
        QVERIFY(validateProject(p).ok());
        QVERIFY(same(p, copy));
    }

    void touchingAndOverlaps()
    {
        for (auto track : {TrackKind::Video, TrackKind::Original, TrackKind::Music, TrackKind::Voice}) {
            Project p = validProject();
            p.clips[0] = clip(p.sources[0], track);
            auto next = clip(p.sources[0], track);
            next.startUs = 5000000;
            p.clips.push_back(next);
            QVERIFY(validateProject(p).ok());
            p.clips[1].startUs--;
            rejectedWithoutChange(p);
            std::swap(p.clips[0], p.clips[1]);
            rejectedWithoutChange(p);
            p.clips[0].startUs = 1;
            p.clips[0].outUs = 2;
            rejectedWithoutChange(p);
        }
        Project parallel = validProject();
        for (auto track : {TrackKind::Original, TrackKind::Music, TrackKind::Voice})
            parallel.clips.push_back(clip(parallel.sources[0], track));
        QVERIFY(validateProject(parallel).ok());
    }

    void identifiersAndReferences()
    {
        Project p = validProject(); p.id.clear(); rejectedWithoutChange(p);
        p = validProject(); p.sources[0].id.clear(); rejectedWithoutChange(p);
        p = validProject(); p.clips[0].id.clear(); rejectedWithoutChange(p);
        p = validProject(); p.sources.push_back(p.sources[0]); rejectedWithoutChange(p);
        p = validProject(); p.clips.push_back(p.clips[0]); p.clips[1].startUs = 5000000; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].sourceId = newId(); rejectedWithoutChange(p);
        p = validProject(); p.clips[0].streamIndex = 99; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].streamIndex = 1; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].linkId = Id{}; rejectedWithoutChange(p);
    }

    void rangesAndProfile()
    {
        Project p = validProject(); p.clips[0].outUs = p.sources[0].durationUs;
        QVERIFY(validateProject(p).ok());
        p.clips[0].outUs++; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].startUs = -1; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].inUs = -1; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].inUs = p.clips[0].outUs; rejectedWithoutChange(p);
        p = validProject(); p.clips[0].inUs = p.clips[0].outUs + 1; rejectedWithoutChange(p);
        for (int n : {0, -1}) {
            p = validProject(); p.profile.width = n; rejectedWithoutChange(p);
            p = validProject(); p.profile.height = n; rejectedWithoutChange(p);
            p = validProject(); p.clips[0].rateNum = n; rejectedWithoutChange(p);
            p = validProject(); p.clips[0].rateDen = n; rejectedWithoutChange(p);
        }
    }

    void ratesAndOverflow()
    {
        Project p = validProject();
        p.clips[0].outUs = 5; p.clips[0].rateNum = 2; p.clips[0].rateDen = 3;
        QCOMPARE(clipEndUs(p.clips[0]), TimeUs(8));
        auto next = clip(p.sources[0]); next.startUs = 8; p.clips.push_back(next);
        QVERIFY(validateProject(p).ok());
        p.clips[1].startUs = 7; rejectedWithoutChange(p);
        const auto max = std::numeric_limits<TimeUs>::max();
        p = validProject(); p.clips[0].outUs = 1; p.clips[0].startUs = max - 1;
        QCOMPARE(clipEndUs(p.clips[0]), max);
        QVERIFY(validateProject(p).ok());
        p.clips[0].startUs = max;
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(clipEndUs(p.clips[0])), std::overflow_error);
        rejectedWithoutChange(p);
        p = validProject(); p.sources[0].durationUs = max; p.clips[0].outUs = max;
        p.clips[0].rateNum = 1; p.clips[0].rateDen = 2;
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(clipEndUs(p.clips[0])), std::overflow_error);
        rejectedWithoutChange(p);
    }

    void availabilityAndShortAudio()
    {
        Project p = validProject();
        p.sources[0].streams[1].startUs = 0;
        p.sources[0].streams[1].durationUs = 1;
        auto audio = clip(p.sources[0], TrackKind::Original);
        const Id link = newId();
        p.clips[0].linkId = link; audio.linkId = link;
        p.clips.push_back(audio);
        QVERIFY(validateProject(p).ok());
        QVERIFY(validateForExport(p).ok());
        Source unused = source(); unused.availability = SourceAvailability::Missing;
        p.sources.push_back(unused);
        QVERIFY(validateProject(p).ok());
        QVERIFY(validateForExport(p).ok());
        p.sources[0].availability = SourceAvailability::Missing;
        const Project before = p;
        QVERIFY(validateProject(p).ok());
        QVERIFY(!validateForExport(p).ok());
        QVERIFY(same(p, before));
    }

    void projectEnd()
    {
        Project p = validProject();
        QCOMPARE(projectEndUs(p), TimeUs(5000000));
        auto music = clip(p.sources[0], TrackKind::Music);
        music.outUs = 9000000; p.clips.push_back(music);
        QVERIFY(validateProject(p).ok());
        QCOMPARE(projectEndUs(p), TimeUs(9000000));
        Cue cue; cue.startUs = 1; cue.endUs = 12000000; cue.text = "napis";
        p.cues.push_back(cue);
        QVERIFY(validateProject(p).ok());
        QCOMPARE(projectEndUs(p), TimeUs(12000000));
        p.cues[0].endUs = 1;
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(projectEndUs(p)), std::invalid_argument);
        rejectedWithoutChange(p);
    }

    void invalidLinksProfilesTracksAndEmptyRanges()
    {
        Project p = validProject();
        p.clips[0].linkId = newId();
        rejectedWithoutChange(p);

        p = validProject();
        auto audio = clip(p.sources[0], TrackKind::Original);
        const Id link = newId();
        p.clips[0].linkId = link;
        audio.linkId = link;
        p.clips.push_back(audio);
        QVERIFY(validateProject(p).ok());
        p.clips[1].inUs = 1;
        rejectedWithoutChange(p);

        for (int value : {0, -1}) {
            p = validProject(); p.profile.fpsNum = value; rejectedWithoutChange(p);
            p = validProject(); p.profile.fpsDen = value; rejectedWithoutChange(p);
        }
        p = validProject(); p.profile.fpsNum = 1000001; rejectedWithoutChange(p);
        p = validProject(); p.tracks.push_back(Track{TrackKind::Video}); rejectedWithoutChange(p);
        p = validProject(); p.tracks.pop_back(); rejectedWithoutChange(p);
        p = validProject(); p.clips[0].outUs = p.clips[0].inUs; rejectedWithoutChange(p);
        p = validProject(); Cue cue; cue.startUs = 3; cue.endUs = 3; p.cues.push_back(cue); rejectedWithoutChange(p);
    }
};

QTEST_APPLESS_MAIN(ProjectTest)
#include "tst_project.moc"
