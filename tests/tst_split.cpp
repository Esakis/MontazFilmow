#include "core/Append.h"
#include "core/Split.h"
#include "app/EditorController.h"

#include <QDir>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <functional>

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;

namespace {
Source source(bool audio = true)
{
    Source s; s.durationUs = 5000000; s.width = 640; s.height = 360; s.fpsNum = 30;
    Stream v; v.index = 0; v.kind = StreamKind::Video; v.width = 640; v.height = 360;
    v.fpsNum = 30; v.durationUs = s.durationUs; s.streams.push_back(v);
    if (audio) { Stream a; a.index = 1; a.kind = StreamKind::Audio; a.durationUs = s.durationUs; s.streams.push_back(a); }
    return s;
}
std::vector<const Clip*> clips(const Project& p, TrackKind kind)
{
    std::vector<const Clip*> v;
    for (const auto& c : p.clips) if (c.track == kind) v.push_back(&c);
    std::sort(v.begin(), v.end(), [](const Clip* a, const Clip* b) { return a->startUs < b->startUs; });
    return v;
}
QQuickItem* findItem(QQuickItem* root, const std::function<bool(QQuickItem*)>& predicate)
{
    if (!root) return nullptr;
    if (predicate(root)) return root;
    for (auto* child : root->childItems()) if (auto* found = findItem(child, predicate)) return found;
    return nullptr;
}
bool click(QQuickWindow* w, QQuickItem* item)
{
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    const QPoint p = item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint();
    if (!QRect(QPoint(), w->size()).contains(p)) return false;
    QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, p); return true;
}
int number(const QImage& image)
{
    if (image.width() < 64 || image.height() < 36) return -1;
    int value = 0;
    for (int bit = 0; bit < 8; ++bit) {
        const int x = qRound((36 + bit*48)*image.width()/640.0), y = qRound(320*image.height()/360.0);
        int sum = 0;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) sum += qGray(image.pixel(x+dx,y+dy));
        if (sum/9 > 180) value |= 1 << bit; else if (sum/9 > 70) return -1;
    }
    return value;
}
QString id(EditorController* c, int row)
{
    auto* m = c->sourceModel(); return m->data(m->index(row, 0), SourceModel::SourceIdRole).toString();
}
void checkPairs(const Project& p, TimeUs firstEnd, TimeUs finalEnd, TimeUs nextStart)
{
    const auto v = clips(p, TrackKind::Video), a = clips(p, TrackKind::Original);
    QCOMPARE(v.size(), std::size_t(3)); QCOMPARE(a.size(), std::size_t(3));
    QCOMPARE(v[0]->startUs, TimeUs(0)); QCOMPARE(a[0]->startUs, TimeUs(0));
    for (int i = 0; i < 2; ++i) {
        QVERIFY(v[i]->linkId && a[i]->linkId); QCOMPARE(*v[i]->linkId, *a[i]->linkId);
        QCOMPARE(v[i]->startUs, a[i]->startUs); QCOMPARE(clipEndUs(*v[i]), clipEndUs(*a[i]));
        QCOMPARE(v[i]->inUs, a[i]->inUs); QCOMPARE(v[i]->outUs, a[i]->outUs);
    }
    QVERIFY(v[0]->linkId != v[1]->linkId);
    QSet<QString> ids;
    for (const auto& c : p.clips) ids.insert(QString::fromStdString(c.id));
    QCOMPARE(ids.size(), int(p.clips.size()));
    QCOMPARE(clipEndUs(*v[0]), firstEnd); QCOMPARE(v[1]->startUs, firstEnd);
    QCOMPARE(clipEndUs(*v[1]), finalEnd); QCOMPARE(v[2]->startUs, nextStart);
    QCOMPARE(a[2]->startUs, nextStart);
}
}

class SplitTest : public QObject {
    Q_OBJECT
private slots:
    void coreAcceptance();
    void coreErrors();
    void coreRates();
    void windowAcceptance_data();
    void windowAcceptance();
    void rangeSequence();
    void vfrSequence();
    void physicalRulerClick();
    void fractionalRangeSplit();
};

void SplitTest::coreAcceptance()
{
    Project p; const Source a = source(), b = source(); p.sources = {a,b};
    auto first = appendSource(p,a.id); QVERIFY2(first.ok(), first.error.c_str()); p = *first.project;
    auto second = appendSource(p,b.id); QVERIFY2(second.ok(), second.error.c_str()); p = *second.project;
    const auto oldV = clips(p,TrackKind::Video), oldA = clips(p,TrackKind::Original);
    const Id left = oldV[0]->id, sound = oldA[0]->id, next = oldV[1]->id;
    const auto result = splitClip(p,sound,2000000);
    QVERIFY2(result.ok(), result.error.c_str()); QVERIFY(result.project);
    checkPairs(*result.project,2000000,5000000,5000000);
    const auto v = clips(*result.project,TrackKind::Video), a2 = clips(*result.project,TrackKind::Original);
    QCOMPARE(v[0]->id,left); QCOMPARE(a2[0]->id,sound); QCOMPARE(v[2]->id,next);
    QCOMPARE(v[0]->inUs,TimeUs(0)); QCOMPARE(v[0]->outUs,TimeUs(2000000));
    QCOMPARE(v[1]->inUs,TimeUs(2000000)); QCOMPARE(v[1]->outUs,TimeUs(5000000));
    QCOMPARE(result.rightVideoClipId,v[1]->id); QCOMPARE(p.clips.size(),std::size_t(4));
    Project repeated; repeated.sources = {a};
    auto r = appendSource(repeated,a.id); QVERIFY(r.ok()); repeated = *r.project;
    r = appendSource(repeated,a.id); QVERIFY(r.ok()); repeated = *r.project;
    const auto untouched = clips(repeated,TrackKind::Video)[1]->id;
    const auto divided = splitClip(repeated, clips(repeated,TrackKind::Video)[0]->id,2000000);
    QVERIFY(divided.project); QCOMPARE(clips(*divided.project,TrackKind::Video)[2]->id,untouched);
    Project solo; const auto s = source(false); solo.sources = {s};
    const auto added = appendSource(solo,s.id); QVERIFY(added.ok());
    const auto cut = splitClip(*added.project,added.videoClipId,2000000); QVERIFY(cut.project);
    QCOMPARE(clips(*cut.project,TrackKind::Video).size(),std::size_t(2));
    QVERIFY(clips(*cut.project,TrackKind::Original).empty());
    QCOMPARE(clipEndUs(*clips(*cut.project,TrackKind::Video)[1]),TimeUs(5000000));
}

void SplitTest::coreErrors()
{
    Project p; const auto s = source(); p.sources = {s}; const auto a = appendSource(p,s.id); QVERIFY(a.ok()); p = *a.project;
    const auto before = p.clips;
    for (const TimeUs at : {TimeUs(0),TimeUs(5000000)}) {
        const auto r = splitClip(p,a.videoClipId,at); QVERIFY(r.ok()); QVERIFY(!r.project); QVERIFY(r.rightVideoClipId.empty());
    }
    for (const auto& r : {splitClip(p,"nieistniejacy",2000000), splitClip(p,a.videoClipId,-1), splitClip(p,a.videoClipId,5000001)}) {
        QVERIFY(!r.ok()); QVERIFY(!r.project); QVERIFY(r.rightVideoClipId.empty()); QVERIFY(!r.error.empty());
    }
    QCOMPARE(p.clips.size(),before.size());
    for (std::size_t i=0;i<before.size();++i) { QCOMPARE(p.clips[i].id,before[i].id); QCOMPARE(p.clips[i].linkId,before[i].linkId); }
}

void SplitTest::coreRates()
{
    Project p; const auto s = source(); p.sources = {s}; const auto a = appendSource(p,s.id); QVERIFY(a.ok()); p = *a.project;
    for (auto& c : p.clips) { c.rateNum = 3; c.rateDen = 2; }
    const auto feasible = splitClip(p,a.videoClipId,1000000); QVERIFY2(feasible.ok(),feasible.error.c_str()); QVERIFY(feasible.project);
    const auto v = clips(*feasible.project,TrackKind::Video);
    QCOMPARE(clipEndUs(*v[0]),TimeUs(1000000)); QCOMPARE(v[1]->startUs,TimeUs(1000000)); QCOMPARE(clipEndUs(*v[1]),TimeUs(3333334));
    for (auto& c : p.clips) { c.rateNum = 2; c.rateDen = 3; }
    const auto impossible = splitClip(p,a.videoClipId,1);
    QVERIFY(!impossible.ok()); QVERIFY(!impossible.project); QVERIFY(impossible.rightVideoClipId.empty());
    QCOMPARE(p.clips[0].id,a.videoClipId);
}

void SplitTest::windowAcceptance_data()
{
    QTest::addColumn<bool>("button"); QTest::newRow("skrot-S") << false; QTest::newRow("przycisk") << true;
}

void SplitTest::windowAcceptance()
{
    QFETCH(bool,button);
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w); w->resize(1100,700);
    QVERIFY(QTest::qWaitForWindowExposed(w,5000)); auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    c->importUrls({QUrl::fromLocalFile(fixtures.filePath(QStringLiteral("A.mp4"))),QUrl::fromLocalFile(fixtures.filePath(QStringLiteral("B.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->appendSource(id(c,0))); QVERIFY(c->appendSource(id(c,1)));
    const Id first = clips(c->project(),TrackKind::Video)[0]->id;
    QVERIFY(c->selectClip(QString::fromStdString(first))); c->showFilm();
    QVERIFY(c->seekTimeline(0, 105.04, 52));
    QCOMPARE(c->cursorTimeUs(),qint64(2020000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==60 && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    const QImage before = c->previewImage(); QVERIFY(!before.isNull());
    const auto revision = c->documentRevision();
    auto* focus = findItem(w->contentItem(),[](QQuickItem* i){return i->objectName()==QLatin1String("stepForwardButton");}); QVERIFY(focus);
    if (button) {
        auto* split = findItem(w->contentItem(),[](QQuickItem* i){return i->objectName()==QLatin1String("splitButton");});
        QVERIFY2(split,"Oczekiwany objectName przycisku: splitButton"); QVERIFY(click(w,split));
    } else { focus->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(),5000); QTest::keyClick(w,Qt::Key_S); }
    QTRY_COMPARE_WITH_TIMEOUT(c->documentRevision(),revision+1,10000);
    checkPairs(c->project(),2000000,5000000,5000000);
    QVERIFY(c->requestPreview(2020000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameGeneration()==c->requestGeneration(),30000);
    QCOMPARE(c->projectFrameIndex(),qint64(60)); QCOMPARE(c->previewImage(),before);
    const QString output = QDir(QString::fromUtf8(SPLIT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output)); QTest::qWait(250); const auto shot = w->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("okno-po-cieciu.png")))); qInfo().noquote() << "Zrzut:" << output;
    const auto stable = c->documentRevision(); const auto ids = c->project().clips.size();
    QStringList stableIds;
    for (const auto& clip : c->project().clips) stableIds << QString::fromStdString(clip.id);
    QVERIFY(c->selectClip(QString::fromStdString(first)));
    for (const qint64 edge : {qint64(0),qint64(2000000)}) {
        QVERIFY(c->requestPreview(edge));
        QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameGeneration()==c->requestGeneration(),30000);
        static_cast<void>(c->splitSelectedClip());
        QCOMPARE(c->documentRevision(),stable); QCOMPARE(c->project().clips.size(),ids);
        QStringList actualIds; for (const auto& clip : c->project().clips) actualIds << QString::fromStdString(clip.id);
        QCOMPARE(actualIds,stableIds);
    }
    QVERIFY(c->requestPreview(4000000));
    if (c->previewLoading() || c->frameGeneration() != c->requestGeneration()) {
        QVERIFY(!c->canSplitSelectedClip());
        QVERIFY(!c->splitSelectedClip());
        QCOMPARE(c->documentRevision(),stable); QCOMPARE(c->project().clips.size(),ids);
        QStringList actualIds; for (const auto& clip : c->project().clips) actualIds << QString::fromStdString(clip.id);
        QCOMPARE(actualIds,stableIds);
    } else {
        QFAIL("Nie udało się uchwycić niepotwierdzonego żądania podglądu");
    }
    QQmlComponent component(&engine); component.setData("import QtQuick\nTextInput { width: 140; height: 30 }",QUrl());
    auto* input = qobject_cast<QQuickItem*>(component.create()); QVERIFY2(input,qPrintable(component.errorString()));
    input->setParent(w->contentItem()); input->setParentItem(w->contentItem()); input->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(),5000); QTest::keyClick(w,Qt::Key_S);
    QCOMPARE(input->property("text").toString(),QStringLiteral("s")); QCOMPARE(c->documentRevision(),stable); QCOMPARE(c->project().clips.size(),ids);
    delete input;
    QVERIFY(c->openSource(id(c,0))); QTRY_COMPARE_WITH_TIMEOUT(c->previewMode(),EditorController::Source,5000);
    focus->forceActiveFocus(); QTest::keyClick(w,Qt::Key_S); QTest::qWait(200);
    QCOMPARE(c->documentRevision(),stable); QCOMPARE(c->project().clips.size(),ids);
    w->close();
}

void SplitTest::vfrSequence()
{
    EditorController c;
    const QDir f(QString::fromUtf8(FIXTURES_PATH));
    c.importUrls({QUrl::fromLocalFile(f.filePath(QStringLiteral("A.mp4"))),
                  QUrl::fromLocalFile(f.filePath(QStringLiteral("t17-numbered-vfr.mp4"))),
                  QUrl::fromLocalFile(f.filePath(QStringLiteral("B.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(),30000); QCOMPARE(c.sourceModel()->rowCount(),3);
    QVERIFY(c.appendSource(id(&c,0))); QVERIFY(c.appendSource(id(&c,1))); QVERIFY(c.appendSource(id(&c,2))); c.showFilm();
    QCOMPARE(c.project().profile.fpsNum,std::int64_t(30)); QCOMPARE(c.project().profile.fpsDen,std::int64_t(1));
    const auto originalVideo = clips(c.project(),TrackKind::Video);
    QCOMPARE(originalVideo.size(),std::size_t(3));
    const TimeUs start = originalVideo[1]->startUs, end = originalVideo[2]->startUs;
    QCOMPARE(start,TimeUs(5000000)); const Id next = originalVideo[2]->id;
    const auto exactEnd = clipEndTime(*originalVideo[1]);
    std::vector<int> reference;
    const int firstFrame = 150, finalFrame = int((end * 30 + 999999) / 1000000);
    for (int n=firstFrame;n<finalFrame;++n) {
        QVERIFY(c.requestPreview(qint64(n)*1000000/30));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex()==n && c.frameGeneration()==c.requestGeneration(),30000);
        reference.push_back(number(c.previewImage())); QVERIFY(reference.back()>0);
    }
    QCOMPARE(reference[0],1); QCOMPARE(reference[1],2); QCOMPARE(reference[2],2); QCOMPARE(reference[3],3);
    QVERIFY(c.selectClip(QString::fromStdString(originalVideo[1]->id)));
    QVERIFY(c.requestPreview(start+66666));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex()==152 && c.frameGeneration()==c.requestGeneration(),30000);
    QVERIFY2(c.splitSelectedClip(),qPrintable(c.splitError()));
    const auto video = clips(c.project(),TrackKind::Video), audio = clips(c.project(),TrackKind::Original);
    QCOMPARE(video.size(),std::size_t(4)); QCOMPARE(audio.size(),std::size_t(4));
    QCOMPARE(clipEndUs(*video[1]),start+66666); QCOMPARE(video[2]->startUs,start+66666);
    QCOMPARE(clipEndUs(*video[2]),end); QCOMPARE(video[3]->id,next); QCOMPARE(video[3]->startUs,end);
    for (int i : {1,2}) { QVERIFY(video[i]->linkId && audio[i]->linkId); QCOMPARE(*video[i]->linkId,*audio[i]->linkId); QCOMPARE(video[i]->startUs,audio[i]->startUs); QCOMPARE(clipEndUs(*video[i]),clipEndUs(*audio[i])); }
    QVERIFY(video[1]->linkId != video[2]->linkId);
    QVERIFY(clipEndTime(*video[2]) == exactEnd);
    QVERIFY(clipEndTime(*audio[2]) == exactEnd);
    for (int n=firstFrame;n<finalFrame;++n) {
        QVERIFY(c.requestPreview(qint64(n)*1000000/30));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex()==n && c.frameGeneration()==c.requestGeneration(),30000);
        QCOMPARE(number(c.previewImage()),reference[std::size_t(n-firstFrame)]);
    }
}

void SplitTest::rangeSequence()
{
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    const QDir f(QString::fromUtf8(FIXTURES_PATH));
    c->importUrls({QUrl::fromLocalFile(f.filePath(QStringLiteral("t17-numbered-30.mp4"))),QUrl::fromLocalFile(f.filePath(QStringLiteral("B.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->openSource(id(c,0))); QVERIFY(c->requestSourceFrame(30));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex()==30 && c->canMarkSourceFrame(),30000); QVERIFY(c->markSourceIn());
    QVERIFY(c->requestSourceFrame(89)); QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex()==89 && c->canMarkSourceFrame(),30000); QVERIFY(c->markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c->sourceRange().value(QStringLiteral("valid")).toBool(),30000); QVERIFY(c->appendSourceRange()); QVERIFY(c->appendSource(id(c,1)));
    c->showFilm(); QVERIFY(c->requestPreview(33333));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==1 && c->frameGeneration()==c->requestGeneration(),30000);
    QCOMPARE(number(c->previewImage()),32); QVERIFY(c->selectClip(QString::fromStdString(clips(c->project(),TrackKind::Original)[0]->id)));
    QVERIFY2(c->splitSelectedClip(),qPrintable(c->splitError())); checkPairs(c->project(),33333,2000000,2000000);
    QVERIFY(clipEndTime(*clips(c->project(),TrackKind::Video)[1]) == (PreciseTimeUs{2000000,{}}));
    QVERIFY(clipEndTime(*clips(c->project(),TrackKind::Original)[1]) == (PreciseTimeUs{2000000,{}}));
    for (int frame=0;frame<60;++frame) {
        QVERIFY(c->requestPreview(qint64(frame)*1000000/30));
        QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==frame && c->frameGeneration()==c->requestGeneration(),30000);
        QCOMPARE(number(c->previewImage()),frame+31);
    }
    w->close();
}

void SplitTest::physicalRulerClick()
{
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto *w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000));
    auto *c=w->findChild<EditorController*>(); QVERIFY(c);
    const QDir f(QString::fromUtf8(FIXTURES_PATH));
    c->importUrls({QUrl::fromLocalFile(f.filePath(QStringLiteral("A.mp4"))),QUrl::fromLocalFile(f.filePath(QStringLiteral("B.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->appendSource(id(c,0))); QVERIFY(c->appendSource(id(c,1)));
    const Id first=clips(c->project(),TrackKind::Video)[0]->id;
    QVERIFY(c->selectClip(QString::fromStdString(first))); c->showFilm();
    auto *viewport=findItem(w->contentItem(),[](QQuickItem* i){return i->objectName()==QLatin1String("timelineViewport");});
    auto *ruler=findItem(w->contentItem(),[](QQuickItem* i){return i->objectName()==QLatin1String("timelineRuler");});
    QVERIFY(viewport && ruler); QVERIFY(viewport->setProperty("contentX",0));
    const QPoint clickPoint=ruler->mapToScene(QPointF(105,ruler->height()/2)).toPoint();
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,clickPoint);
    QVERIFY(qAbs(c->cursorTimeUs()-qint64(2019231))<=2);
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==60 && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    const auto revision=c->documentRevision();
    QTest::keyClick(w,Qt::Key_S);
    QTRY_COMPARE_WITH_TIMEOUT(c->documentRevision(),revision+1,10000);
    checkPairs(c->project(),2000000,5000000,5000000);
    const QString output=QDir(QString::fromUtf8(SPLIT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output)); QTest::qWait(250);
    const QImage shot=w->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("klik-linijka-podzial.png"))));
    qInfo().noquote() << "Zrzut linijki:" << output; w->close();
}

void SplitTest::fractionalRangeSplit()
{
    EditorController c; const QDir f(QString::fromUtf8(FIXTURES_PATH));
    c.importUrls({QUrl::fromLocalFile(f.filePath(QStringLiteral("t17-numbered-30.mp4"))),QUrl::fromLocalFile(f.filePath(QStringLiteral("B.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c.importing(),30000); QCOMPARE(c.sourceModel()->rowCount(),2);
    QVERIFY(c.openSource(id(&c,0))); QVERIFY(c.requestSourceFrame(0));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex()==0 && c.canMarkSourceFrame(),30000);
    QVERIFY(c.markSourceIn()); QVERIFY(c.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(),30000); QVERIFY(c.appendSourceRange());
    QVERIFY(c.requestSourceFrame(30)); QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex()==30 && c.canMarkSourceFrame(),30000); QVERIFY(c.markSourceIn());
    QVERIFY(c.requestSourceFrame(89)); QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.sourceFrameIndex()==89 && c.canMarkSourceFrame(),30000); QVERIFY(c.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(c.sourceRange().value(QStringLiteral("valid")).toBool(),30000); QVERIFY(c.appendSourceRange()); QVERIFY(c.appendSource(id(&c,1)));
    const auto beforeVideo=clips(c.project(),TrackKind::Video);
    QCOMPARE(beforeVideo.size(),std::size_t(3));
    QCOMPARE(beforeVideo[1]->startUs,TimeUs(33333));
    QCOMPARE(beforeVideo[1]->startFraction.numerator(),std::uint32_t(1));
    QCOMPARE(beforeVideo[1]->startFraction.denominator(),std::uint32_t(3));
    const auto exactEnd=clipEndTime(*beforeVideo[1]);
    const Id selected=beforeVideo[1]->id, next=beforeVideo[2]->id;
    std::vector<int> reference;
    c.showFilm();
    for (int n=1;n<=60;++n) {
        QVERIFY(c.requestPreview(qint64(n)*1000000/30));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex()==n && c.frameGeneration()==c.requestGeneration(),30000);
        reference.push_back(number(c.previewImage())); QVERIFY(reference.back()>0);
    }
    QVERIFY(c.selectClip(QString::fromStdString(selected))); QVERIFY(c.requestPreview(100000));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex()==3 && c.frameGeneration()==c.requestGeneration(),30000);
    QVERIFY2(c.splitSelectedClip(),qPrintable(c.splitError()));
    const auto video=clips(c.project(),TrackKind::Video), audio=clips(c.project(),TrackKind::Original);
    QCOMPARE(video.size(),std::size_t(4)); QCOMPARE(audio.size(),std::size_t(4));
    QCOMPARE(video[1]->id,selected); QCOMPARE(clipEndUs(*video[1]),TimeUs(100000));
    QCOMPARE(video[2]->startUs,TimeUs(100000)); QVERIFY(clipEndTime(*video[2])==exactEnd);
    QCOMPARE(video[3]->id,next); QVERIFY(clipEndTime(*audio[2])==exactEnd);
    for (int i : {1,2}) { QVERIFY(video[i]->linkId && audio[i]->linkId); QCOMPARE(*video[i]->linkId,*audio[i]->linkId); QCOMPARE(video[i]->startUs,audio[i]->startUs); QCOMPARE(video[i]->inUs,audio[i]->inUs); QCOMPARE(video[i]->outUs,audio[i]->outUs); }
    QVERIFY(video[1]->linkId != video[2]->linkId);
    for (int n=1;n<=60;++n) {
        QVERIFY(c.requestPreview(qint64(n)*1000000/30));
        QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() && c.projectFrameIndex()==n && c.frameGeneration()==c.requestGeneration(),30000);
        QCOMPARE(number(c.previewImage()),reference[std::size_t(n-1)]);
    }
}

QTEST_MAIN(SplitTest)
#include "tst_split.moc"
