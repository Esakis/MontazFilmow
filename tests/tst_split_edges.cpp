#include "app/EditorController.h"
#include "core/Append.h"
#include "core/Evaluate.h"
#include "core/Split.h"
#include "core/Validate.h"

#include <QDir>
#include <QElapsedTimer>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <array>
#include <vector>

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;

namespace {
TimeUs ceilDiv(TimeUs n, TimeUs d) { return (n + d - 1) / d; }

std::vector<const Clip *> sortedClips(const Project &p, TrackKind kind)
{
    std::vector<const Clip *> clips;
    for (const auto &clip : p.clips) if (clip.track == kind) clips.push_back(&clip);
    std::sort(clips.begin(), clips.end(), [](const Clip *a, const Clip *b) { return a->startUs < b->startUs; });
    return clips;
}

Project makeProject(TimeUs span, int numerator, int denominator)
{
    Project project;
    Source source; source.path = "synthetic-split.mp4"; source.durationUs = 10000000;
    source.width = 640; source.height = 360; source.availability = SourceAvailability::Available;
    Stream video; video.index = 0; video.kind = StreamKind::Video; video.isDefault = true;
    video.width = 640; video.height = 360; video.fpsNum = 30; video.durationUs = source.durationUs;
    Stream audio; audio.index = 1; audio.kind = StreamKind::Audio; audio.isDefault = true;
    audio.durationUs = source.durationUs; source.streams = {video, audio};
    project.sources.push_back(source);
    const auto added = appendSource(project, source.id);
    if (!added.ok() || !added.project) return {};
    project = *added.project;
    for (auto &clip : project.clips) {
        clip.inUs = 3; clip.outUs = 3 + span;
        clip.rateNum = numerator; clip.rateDen = denominator;
    }
    return project;
}

// Niezależnie enumerujemy całkowite granice źródła, których oba czasy
// zaokrąglone w górę dają dokładnie położenie cięcia i koniec oryginału.
std::vector<TimeUs> possibleBoundaries(const Clip &clip, TimeUs cut)
{
    std::vector<TimeUs> result;
    const TimeUs duration = ceilDiv((clip.outUs - clip.inUs) * clip.rateDen, clip.rateNum);
    const TimeUs leftDuration = cut - clip.startUs;
    for (TimeUs source = clip.inUs + 1; source < clip.outUs; ++source) {
        const TimeUs left = ceilDiv((source - clip.inUs) * clip.rateDen, clip.rateNum);
        const TimeUs right = ceilDiv((clip.outUs - source) * clip.rateDen, clip.rateNum);
        const TimeUs previousSource = 3 + (cut - 1) * clip.rateNum / clip.rateDen;
        const TimeUs currentSource = 3 + cut * clip.rateNum / clip.rateDen;
        if (left == leftDuration && right == duration - leftDuration
            && previousSource < source && source <= currentSource) result.push_back(source);
    }
    return result;
}

bool unchanged(const Project &a, const Project &b)
{
    if (a.id != b.id || a.clips.size() != b.clips.size() || a.sources.size() != b.sources.size()) return false;
    for (std::size_t i = 0; i < a.clips.size(); ++i) {
        const auto &x = a.clips[i], &y = b.clips[i];
        if (x.id != y.id || x.sourceId != y.sourceId || x.linkId != y.linkId || x.track != y.track
            || x.startUs != y.startUs || x.inUs != y.inUs || x.outUs != y.outUs
            || x.rateNum != y.rateNum || x.rateDen != y.rateDen || x.sourceAnchor != y.sourceAnchor) return false;
    }
    return true;
}

QString id(EditorController &c, int row)
{
    auto *model = c.sourceModel();
    return model->data(model->index(row, 0), SourceModel::SourceIdRole).toString();
}
}

class SplitEdgesTest : public QObject {
    Q_OBJECT
private slots:
    void rationalBoundaries();
    void controllerRejectsUnconfirmedOrWrongClip();
};

void SplitEdgesTest::rationalBoundaries()
{
    constexpr std::array<std::array<int, 2>, 7> rates{{{{1,4}}, {{2,3}}, {{3,2}}, {{4,3}}, {{5,4}}, {{4,1}}, {{1,1}}}};
    int successes = 0, rejected = 0, repeated = 0, evaluations = 0;
    for (const auto &rate : rates) for (TimeUs span = 2; span <= 18; ++span) {
        const Project original = makeProject(span, rate[0], rate[1]);
        QVERIFY2(validateProject(original).ok(), "Niezależny model wejściowy jest niepoprawny");
        const auto originalVideo = sortedClips(original, TrackKind::Video);
        QCOMPARE(originalVideo.size(), std::size_t(1));
        const Clip clip = *originalVideo.front();
        const TimeUs duration = ceilDiv(span * rate[1], rate[0]);
        QCOMPARE(clipEndUs(clip), duration);
        for (TimeUs cut = 1; cut < duration; ++cut) {
            const auto possible = possibleBoundaries(clip, cut);
            const Project snapshot = original;
            const auto result = splitClip(original, clip.id, cut);
            QVERIFY(unchanged(original, snapshot));
            if (!result.ok()) {
                const QString detail = QStringLiteral("Odrzucono wykonalna granice: tempo %1/%2, span %3, ciecie %4, mozliwosci %5, blad %6")
                    .arg(rate[0]).arg(rate[1]).arg(span).arg(cut).arg(possible.size()).arg(QString::fromStdString(result.error));
                QVERIFY2(possible.empty(), qPrintable(detail));
                QVERIFY(!result.error.empty()); QVERIFY(!result.project); ++rejected; continue;
            }
            QVERIFY2(result.project.has_value(), "Cięcie wewnątrz nie może być cichym brakiem operacji");
            QVERIFY2(!possible.empty(), "Wybrano granicę, której nie ma w niezależnej enumeracji");
            const auto video = sortedClips(*result.project, TrackKind::Video);
            const auto audio = sortedClips(*result.project, TrackKind::Original);
            QCOMPARE(video.size(), std::size_t(2)); QCOMPARE(audio.size(), std::size_t(2));
            QCOMPARE(video[0]->id, clip.id);
            QCOMPARE(video[0]->startUs, TimeUs(0)); QCOMPARE(clipEndUs(*video[0]), cut);
            QCOMPARE(video[1]->startUs, cut); QCOMPARE(clipEndUs(*video[1]), duration);
            QCOMPARE(video[0]->outUs, video[1]->inUs);
            QVERIFY(std::find(possible.begin(), possible.end(), video[1]->inUs) != possible.end());
            QCOMPARE(result.rightVideoClipId, video[1]->id);
            for (std::size_t i = 0; i < 2; ++i) {
                QVERIFY(video[i]->linkId && audio[i]->linkId);
                QCOMPARE(*video[i]->linkId, *audio[i]->linkId);
                QCOMPARE(audio[i]->startUs, video[i]->startUs);
                QCOMPARE(audio[i]->inUs, video[i]->inUs); QCOMPARE(audio[i]->outUs, video[i]->outUs);
                QCOMPARE(clipEndUs(*audio[i]), clipEndUs(*video[i]));
            }
            QVERIFY(video[0]->linkId != video[1]->linkId);
            ++successes;

            // Dla pełnych małych przebiegów porównujemy rezultat evaluate,
            // nie tylko deklarowane granice klipów.
            if ((span == 7 || span == 11 || span == 17) && cut <= 8) {
                ProjectEvaluator before(original), after(*result.project);
                for (TimeUs t = 0; t < duration; ++t) {
                    const auto a = before.evaluate(t), b = after.evaluate(t);
                    QVERIFY(a && b && a->video && b->video);
                    QCOMPARE(a->video->clip.sourceUs, TimeUs(3 + t * rate[0] / rate[1]));
                    QCOMPARE(b->video->clip.sourceUs, a->video->clip.sourceUs);
                    QCOMPARE(a->audio.size(), std::size_t(1)); QCOMPARE(b->audio.size(), std::size_t(1));
                    QCOMPARE(b->audio[0].clip.sourceUs, a->audio[0].clip.sourceUs);
                    ++evaluations;
                }
            }

            const Clip right = *video[1];
            const TimeUs secondCut = cut + (duration - cut) / 2;
            if (secondCut <= cut || secondCut >= duration) continue;
            const auto secondPossible = possibleBoundaries(right, secondCut);
            const Project first = *result.project;
            const auto second = splitClip(first, right.id, secondCut);
            QVERIFY(unchanged(first, *result.project));
            if (!second.ok()) {
                const QString detail = QStringLiteral("Odrzucono drugie wykonalne ciecie: tempo %1/%2, span %3, ciecia %4,%5, mozliwosci %6, blad %7")
                    .arg(rate[0]).arg(rate[1]).arg(span).arg(cut).arg(secondCut).arg(secondPossible.size()).arg(QString::fromStdString(second.error));
                QVERIFY2(secondPossible.empty(), qPrintable(detail));
                QVERIFY(!second.error.empty()); QVERIFY(!second.project); continue;
            }
            QVERIFY(second.project);
            QVERIFY(!secondPossible.empty());
            const auto pieces = sortedClips(*second.project, TrackKind::Video);
            QCOMPARE(pieces.size(), std::size_t(3));
            QCOMPARE(clipEndUs(*pieces[0]), cut);
            QCOMPARE(clipEndUs(*pieces[1]), secondCut);
            QCOMPARE(pieces[2]->startUs, secondCut);
            QCOMPARE(clipEndUs(*pieces[2]), duration);
            QVERIFY(std::find(secondPossible.begin(), secondPossible.end(), pieces[2]->inUs) != secondPossible.end());
            if ((span == 7 || span == 11 || span == 17) && cut <= 8) {
                ProjectEvaluator before(original), after(*second.project);
                for (TimeUs t = 0; t < duration; ++t) {
                    const auto a = before.evaluate(t), b = after.evaluate(t);
                    QVERIFY(a && b && a->video && b->video);
                    QCOMPARE(b->video->clip.sourceUs, a->video->clip.sourceUs);
                    QCOMPARE(a->audio.size(), std::size_t(1)); QCOMPARE(b->audio.size(), std::size_t(1));
                    QCOMPARE(b->audio[0].clip.sourceUs, a->audio[0].clip.sourceUs);
                }
            }
            ++repeated;
        }
    }
    QVERIFY(successes > 0 && rejected > 0 && repeated > 0 && evaluations > 0);
    qInfo() << "Niezalezna enumeracja: udane" << successes << "odrzucone" << rejected
            << "ponowne ciecia" << repeated << "punkty evaluate" << evaluations;
}

void SplitEdgesTest::controllerRejectsUnconfirmedOrWrongClip()
{
    EditorController c;
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    c.importUrls({QUrl::fromLocalFile(fixtures.filePath(QStringLiteral("A.mp4"))),
                  QUrl::fromLocalFile(fixtures.filePath(QStringLiteral("B.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
    QCOMPARE(c.sourceModel()->rowCount(), 2);
    QVERIFY(c.appendSource(id(c, 0))); QVERIFY(c.appendSource(id(c, 1)));
    const auto video = sortedClips(c.project(), TrackKind::Video);
    QCOMPARE(video.size(), std::size_t(2));
    const QString first = QString::fromStdString(video[0]->id), second = QString::fromStdString(video[1]->id);
    QVERIFY(c.selectClip(first)); c.showFilm();
    QVERIFY(c.requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.frameGeneration() == c.requestGeneration() && c.projectFrameIndex() == 0, 30000);
    const auto revision = c.documentRevision();
    const Project snapshot = c.project();
    QVERIFY(!c.canSplitSelectedClip()); QVERIFY(!c.splitSelectedClip());
    QCOMPARE(c.documentRevision(), revision); QCOMPARE(c.selectedClipId(), first); QVERIFY(unchanged(c.project(), snapshot));
    QVERIFY(c.requestPreview(2000000));
    QVERIFY(c.previewLoading() || c.frameGeneration() != c.requestGeneration());
    QVERIFY(!c.canSplitSelectedClip()); QVERIFY(!c.splitSelectedClip());
    QCOMPARE(c.documentRevision(), revision); QCOMPARE(c.selectedClipId(), first); QVERIFY(unchanged(c.project(), snapshot));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.frameGeneration() == c.requestGeneration() && c.projectFrameIndex() == 60, 30000);
    QVERIFY(c.selectClip(second));
    QVERIFY(!c.canSplitSelectedClip()); QVERIFY(!c.splitSelectedClip());
    QCOMPARE(c.documentRevision(), revision); QCOMPARE(c.selectedClipId(), second); QVERIFY(unchanged(c.project(), snapshot));
    QVERIFY(c.requestPreview(5000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.frameGeneration() == c.requestGeneration() && c.projectFrameIndex() == 150, 30000);
    QVERIFY(!c.canSplitSelectedClip()); QVERIFY(!c.splitSelectedClip());
    QCOMPARE(c.documentRevision(), revision); QCOMPARE(c.selectedClipId(), second); QVERIFY(unchanged(c.project(), snapshot));
}

QTEST_MAIN(SplitEdgesTest)
#include "tst_split_edges.moc"
