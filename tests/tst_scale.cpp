#include "app/EditorController.h"
#include "app/TimelineScale.h"
#include <QDir>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QTest>
#include <QUuid>
#include <QWheelEvent>
#include <cmath>
#include <tuple>
#include <vector>

using montaz::app::EditorController;
using montaz::app::TimelineScale;
using namespace montaz::core;

namespace {
QQuickItem* named(QQuickItem* item, const QString& name) {
    if (item->objectName() == name) return item;
    for (auto* child : item->childItems())
        if (auto* found = named(child, name)) return found;
    return nullptr;
}
void delegates(QQuickItem* item, std::vector<QQuickItem*>& result) {
    if (item->objectName() == QStringLiteral("timelineClip")) result.push_back(item);
    for (auto* child : item->childItems()) delegates(child, result);
}
void wheel(QQuickWindow* w, const QPointF& point, int steps) {
    QWheelEvent event(point, w->mapToGlobal(point.toPoint()), {}, QPoint(0, 120 * steps),
                      Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(w, &event);
    QTest::qWait(100);
}
}

class ScaleTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*activeFocusOnTab.*"))); }
    void geometry();
    void snap();
    void window();
    void dragAfterZoom();
};

void ScaleTest::geometry() {
    TimelineScale scale;
    for (const double start : {0.0, 3600000000.0, 7100000000.0}) {
        for (const double x : {0.0, 173.0, 700.0}) {
            const double before = scale.timeAt(start, x, 52);
            for (const double steps : {-1.0, 1.0}) {
                const double next = scale.zoomScale(52, steps);
                const double view = scale.zoomStartUs(start, x, 52, next, 7200000000.0);
                const double after = scale.timeAt(view, x, next);
                qInfo() << "oś start" << start << "x" << x << "skala" << 52 << next
                        << "czas przed/po" << before << after;
                if (view > 0 && view < 7200000000.0)
                    QVERIFY(std::abs(before-after) < 1.0);
                QVERIFY(view >= 0 && view <= 7200000000.0);
                QVERIFY(std::abs(scale.positionAt(before, start, 52)-x) < 0.0001);
            }
        }
    }
    for (double s : {1.0, 52.0, 4096.0}) {
        const auto ticks = scale.ticks(7100000000.0, 700, s);
        QVERIFY(!ticks.isEmpty());
        double previous = -1;
        for (const auto& tick : ticks) {
            const auto m = tick.toMap();
            QVERIFY(!m.value("label").toString().isEmpty());
            QVERIFY(m.value("timeUs").toDouble() > previous);
            previous = m.value("timeUs").toDouble();
        }
    }
}

void ScaleTest::snap() {
    using Kind = TimelineScale::SnapKind;
    for (const auto kind : {Kind::Cursor, Kind::ClipStart, Kind::ClipEnd}) for (double base : {10000000.0,7190000000.0}) for (double scale : {52.0,100.0,650.0}) {
        const std::vector<TimelineScale::SnapTarget> targets{{{qint64(base), Submicrosecond(1,3)}, kind, QStringLiteral("target")}};
        for (double distance : {-9.0, -8.001, -8.0, -7.999, 7.999, 8.0, 8.001, 9.0}) {
            const double candidate = base + 1.0/3.0 + distance * 1000000.0 / scale;
            const auto start = TimelineScale::nearestSnap(candidate, std::nullopt, scale, targets);
            const auto end = TimelineScale::nearestSnap(candidate-2000000, candidate, scale, targets);
            qInfo() << "odległość logiczna px" << distance << "początek" << bool(start) << "koniec" << bool(end);
            QCOMPARE(bool(start), std::abs(distance) <= 8);
            QCOMPARE(bool(end), std::abs(distance) <= 8);
            if (start) QVERIFY(!start->movingEnd);
            if (end) QVERIFY(end->movingEnd);
        }
    }
    const std::vector<TimelineScale::SnapTarget> exact{{{10000000, {}},Kind::Cursor,QStringLiteral("cursor")}};
    for (double distance : {-8.0,8.0}) {
        const auto candidate=10000000.0+distance*10000.0;
        QVERIFY(TimelineScale::nearestSnap(candidate,std::nullopt,100,exact));
        const auto end=TimelineScale::nearestSnap(candidate-2000000,candidate,100,exact);
        QVERIFY(end && end->movingEnd);
    }
}

void ScaleTest::window() {
    const QString output = QDir(QString::fromUtf8(SCALE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output)); qInfo().noquote() << "Zrzuty scale:" << output;
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(w, 5000)); w->requestActivate();
    auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(), 30000); QCOMPARE(c->sourceModel()->rowCount(), 1);
    auto* model = c->sourceModel();
    const QString source = model->data(model->index(0, 0), montaz::app::SourceModel::SourceIdRole).toString();
    QVERIFY(c->appendSource(source));
    Project project = c->project();
    QVERIFY(!project.clips.empty());
    Clip sample;
    bool found = false;
    for (const auto& clip : project.clips) if (clip.track == TrackKind::Video) { sample = clip; found = true; break; }
    QVERIFY(found); sample.linkId.reset();
    project.clips.clear();
    for (int i = 0; i < 1000; ++i) {
        Clip clip = sample; clip.id = newId(); clip.startUs = qint64(i) * 7195000000LL / 999;
        project.clips.push_back(clip);
    }
    QString error; QVERIFY2(c->apply(project, &error), qPrintable(error));
    QVERIFY(c->beginMove(QString::fromStdString(project.clips[3].id),false));
    QVERIFY(c->updateMoveWithSnap(1000,52));
    QVERIFY2(!c->moveState().contains(QStringLiteral("snapUs")),"Klip przyciągnął się do własnej krawędzi");
    c->cancelMove();
    QVERIFY(c->beginMove(QString::fromStdString(project.clips[0].id),false));
    const auto neighbour=project.clips[1].startUs;
    QVERIFY(c->updateMoveWithSnap(double(neighbour)-5000000-50000,52));
    const auto endSnap=c->moveState(); qInfo()<<"snap konca do sasiedniego poczatku"<<endSnap;
    QCOMPARE(endSnap.value(QStringLiteral("snapKind")).toString(),QStringLiteral("clipStart"));
    QCOMPARE(endSnap.value(QStringLiteral("snapUs")).toLongLong(),qint64(neighbour));
    QCOMPARE(endSnap.value(QStringLiteral("endUs")).toLongLong(),qint64(neighbour));
    c->cancelMove();
    auto* timeline = named(w->contentItem(), QStringLiteral("timeline")); QVERIFY(timeline);
    auto* viewport = named(w->contentItem(), QStringLiteral("timelineViewport")); QVERIFY(viewport);
    QTest::qWait(300);
    auto inspect = [&](const char* label) {
        std::vector<QQuickItem*> clips; delegates(w->contentItem(), clips);
        int visible = 0;
        for (auto* clip : clips) {
            const QPointF p = clip->mapToItem(viewport, QPointF(0, 0));
            if (clip->isVisible() && p.x() < viewport->width() && p.x()+clip->width() > 0) ++visible;
        }
        qInfo() << label << "elementy" << clips.size() << "widoczne" << visible
                << "wymiary okna" << w->size() << "widok" << viewport->width() << viewport->height()
                << "początek" << timeline->property("viewStartUs") << "skala" << timeline->property("pixelsPerSecond");
        const double left=timeline->property("viewStartUs").toDouble();
        const double right=left+viewport->width()*1000000.0/timeline->property("pixelsPerSecond").toDouble();
        int expected=0; for(const auto& clip:project.clips)
            if(double(clip.startUs)<right && double(clip.startUs)+5000000.0>left) ++expected;
        qInfo()<<label<<"niezaleznie widoczne"<<expected;
        if(visible!=expected) qWarning()<<"Niezgodna liczba widocznych"<<visible<<expected;
        return std::tuple{clips.size(), visible, expected};
    };
    const auto first = inspect("początek"); QVERIFY(std::get<0>(first)>0); QCOMPARE(std::get<1>(first),std::get<2>(first)); QVERIFY(std::get<0>(first)<=size_t(std::get<2>(first)+8));
    QVERIFY(w->grabWindow().save(QDir(output).filePath(QStringLiteral("poczatek.png"))));
    const double width = viewport->width();
    const QPointF point = viewport->mapToScene(QPointF(width * 0.6, 12));
    const double before = timeline->property("viewStartUs").toDouble() + width * 0.6 * 1000000 / timeline->property("pixelsPerSecond").toDouble();
    const double oldScale = timeline->property("pixelsPerSecond").toDouble();
    wheel(w, point, 1);
    const double newScale = timeline->property("pixelsPerSecond").toDouble();
    const double after = timeline->property("viewStartUs").toDouble() + width * 0.6 * 1000000 / newScale;
    qInfo() << "zoom punkt" << point << "czas przed/po" << before << after << "odchylenie us" << after-before << "skala" << oldScale << newScale;
    QVERIFY(newScale > oldScale); QVERIFY(std::abs(before-after) <= 1.0);
    wheel(w, point, -1);
    QVERIFY(std::abs(timeline->property("pixelsPerSecond").toDouble()-oldScale) < 0.001);
    const double restored=timeline->property("viewStartUs").toDouble()+width*0.6*1000000/oldScale;
    qInfo()<<"powrót zoom odchylenie us"<<restored-before;
    QVERIFY(std::abs(restored-before)<=1.0);
    QVERIFY(viewport->setProperty("contentX",(viewport->property("contentWidth").toDouble()-width)/2));
    QTest::qWait(300); const auto middle=inspect("srodek");
    QVERIFY(std::get<0>(middle)>0 && std::get<0>(middle)<=size_t(std::get<2>(middle)+8)); QCOMPARE(std::get<1>(middle),std::get<2>(middle));
    qInfo()<<"Tab sequence before activation"<<"active"<<w->isActive()<<"focus"<<(w->activeFocusItem()?w->activeFocusItem()->objectName():QStringLiteral("<none>"));
    if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000));
    auto* previousFocus=w->activeFocusItem(); QQuickItem* focusedClip=nullptr;
    QSet<QQuickItem*> visited;
    if (previousFocus) visited.insert(previousFocus);
    for(int i=0;i<128 && !focusedClip;++i) {
        qInfo()<<"Tab before"<<i<<"active"<<w->isActive()<<"focus"<<(w->activeFocusItem()?w->activeFocusItem()->objectName():QStringLiteral("<none>"));
        if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000));
        QTest::keyClick(w,Qt::Key_Tab); QTest::qWait(20);
        qInfo()<<"Tab immediately after"<<i<<"active"<<w->isActive()<<"focus"<<(w->activeFocusItem()?w->activeFocusItem()->objectName():QStringLiteral("<none>"));
        if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000));
        auto* focus=w->activeFocusItem(); qInfo()<<"Tab after"<<i<<"active"<<w->isActive()<<"focus"<<(focus?focus->objectName():QStringLiteral("<none>"));
        if (focus == previousFocus) {
            qInfo() << "R30 Tab returned to initial focus after" << i + 1 << "steps";
            break;
        }
        QVERIFY2(focus, "Tab utracił fokus");
        QVERIFY2(!visited.contains(focus), "Tab powtórzył element przed zamknięciem cyklu");
        visited.insert(focus);
        for(auto* item=focus;item;item=item->parentItem())
            if(item->objectName()==QStringLiteral("timelineClip")) { focusedClip=item; break; }
    }
    QVERIFY2(focusedClip,"Tab nie przeniósł fokusu na widoczny klip osi");
    const auto focusedPosition=focusedClip->mapToItem(viewport,QPointF());
    QVERIFY(focusedClip->isVisible() && focusedPosition.x()<viewport->width() && focusedPosition.x()+focusedClip->width()>0);
    qInfo()<<"Tab fokus klip"<<focusedClip->property("clipId")<<"x"<<focusedPosition.x()<<"szerokosc"<<focusedClip->width();
    QVERIFY(w->grabWindow().save(QDir(output).filePath(QStringLiteral("srodek.png"))));
    QVERIFY(viewport->setProperty("contentX", viewport->property("contentWidth").toDouble()-width));
    QTest::qWait(300);
    const auto last = inspect("koniec"); QVERIFY(std::get<0>(last)>0); QVERIFY(std::get<0>(last)<=size_t(std::get<2>(last)+8)); QVERIFY(std::get<1>(last)>0); QCOMPARE(std::get<1>(last),std::get<2>(last));
    QVERIFY(w->grabWindow().save(QDir(output).filePath(QStringLiteral("koniec.png"))));
    for (int i = 0; i < 6; ++i) {
        const auto scaleBefore=timeline->property("pixelsPerSecond").toDouble();
        const auto timeBefore=timeline->property("viewStartUs").toDouble()+width*0.6*1000000/scaleBefore;
        wheel(w, point, 1);
        const auto scaleAfter=timeline->property("pixelsPerSecond").toDouble();
        const auto timeAfter=timeline->property("viewStartUs").toDouble()+width*0.6*1000000/scaleAfter;
        qInfo()<<"koniec zoom"<<i<<"przed/po"<<timeBefore<<timeAfter<<"odchylenie us"<<timeAfter-timeBefore;
        QVERIFY(std::abs(timeAfter-timeBefore)<=1.0);
        const int ticks=timeline->property("tickCount").toInt(); qInfo()<<"podzialka"<<ticks;
        QVERIFY(ticks>0 && ticks<=20);
    }
    const auto deep = inspect("głęboki zoom"); QVERIFY(std::get<0>(deep)<=size_t(std::get<2>(deep)+8)); QCOMPARE(std::get<1>(deep),std::get<2>(deep));
    QVERIFY(w->grabWindow().save(QDir(output).filePath(QStringLiteral("gleboki.png"))));
    for (int i=0;i<6;++i) {
        const auto old=timeline->property("pixelsPerSecond").toDouble();
        const auto timeBefore=timeline->property("viewStartUs").toDouble()+width*0.6*1000000/old;
        wheel(w,point,-1);
        const auto next=timeline->property("pixelsPerSecond").toDouble();
        const auto timeAfter=timeline->property("viewStartUs").toDouble()+width*0.6*1000000/next;
        qInfo()<<"koniec zoom out"<<i<<"odchylenie us"<<timeAfter-timeBefore;
        QVERIFY(std::abs(timeAfter-timeBefore)<=1.0);
    }
    w->close();
}

void ScaleTest::dragAfterZoom() {
    const QString output=QDir(QString::fromUtf8(SCALE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output)); qInfo().noquote()<<"Zrzuty gestu scale:"<<output;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4")))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),montaz::app::SourceModel::SourceIdRole).toString();
    QVERIFY(c->appendSource(id)); QVERIFY(c->appendSource(id)); auto project=c->project();
    for(auto& clip:project.clips) if(clip.startUs==5000000) clip.startUs=10000000;
    QString error; QVERIFY2(c->apply(project,&error),qPrintable(error));
    auto* timeline=named(w->contentItem(),QStringLiteral("timeline")); auto* viewport=named(w->contentItem(),QStringLiteral("timelineViewport")); QVERIFY(timeline && viewport);
    viewport->setProperty("contentX",0); QTest::qWait(150);
    wheel(w,viewport->mapToScene(QPointF(200,12)),1);
    viewport->setProperty("contentX",0); QTest::qWait(150);
    const double scale=timeline->property("pixelsPerSecond").toDouble(); QVERIFY(scale>52);
    QVERIFY(c->seekTimeline(0,7*scale,scale));
    Id videoId; for(const auto& clip:project.clips) if(clip.track==TrackKind::Video && clip.startUs==10000000) videoId=clip.id;
    QVERIFY(!videoId.empty()); std::vector<QQuickItem*> clips; delegates(w->contentItem(),clips); QQuickItem* target=nullptr;
    for(auto* item:clips) if(item->property("clipId").toString()==QString::fromStdString(videoId)) target=item;
    QVERIFY(target);
    const QPoint from=target->mapToScene(QPointF(target->width()/2,target->height()/2)).toPoint();
    const QPoint to=from+QPoint(qRound(-3*scale+5),0);
    QTest::keyPress(w,Qt::Key_Shift); QTest::mousePress(w,Qt::LeftButton,Qt::ShiftModifier,from);
    for(int i=1;i<=8;++i) QTest::mouseMove(w,from+(to-from)*i/8,25);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000);
    qInfo()<<"snap after zoom"<<c->moveState(); QVERIFY(c->moveState().contains(QStringLiteral("snapUs")));
    QVERIFY(w->grabWindow().save(QDir(output).filePath(QStringLiteral("snap.png"))));
    QTest::keyPress(w,Qt::Key_Alt); QTRY_VERIFY_WITH_TIMEOUT(!c->moveState().contains(QStringLiteral("snapUs")),5000);
    QTest::keyRelease(w,Qt::Key_Alt); QTRY_VERIFY_WITH_TIMEOUT(c->moveState().contains(QStringLiteral("snapUs")),5000);
    QTest::keyClick(w,Qt::Key_Escape); QTest::mouseRelease(w,Qt::LeftButton,Qt::ShiftModifier,to); QTest::keyRelease(w,Qt::Key_Shift);
    QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    const QPoint edgeTo=from+QPoint(qRound(-5*scale+5),0);
    QTest::keyPress(w,Qt::Key_Shift); QTest::mousePress(w,Qt::LeftButton,Qt::ShiftModifier,from);
    for(int i=1;i<=8;++i) QTest::mouseMove(w,from+(edgeTo-from)*i/8,25);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000);
    qInfo()<<"snap do krawedzi po zoom"<<c->moveState();
    QCOMPARE(c->moveState().value(QStringLiteral("snapKind")).toString(),QStringLiteral("clipEnd"));
    QCOMPARE(c->moveState().value(QStringLiteral("snapUs")).toLongLong(),qint64(5000000));
    QTest::keyPress(w,Qt::Key_Alt); QTRY_VERIFY_WITH_TIMEOUT(!c->moveState().contains(QStringLiteral("snapUs")),5000);
    QTest::keyRelease(w,Qt::Key_Alt); QTRY_VERIFY_WITH_TIMEOUT(c->moveState().contains(QStringLiteral("snapUs")),5000);
    QTest::keyClick(w,Qt::Key_Escape); QTest::mouseRelease(w,Qt::LeftButton,Qt::ShiftModifier,edgeTo); QTest::keyRelease(w,Qt::Key_Shift);
    QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000); w->close();
}

QTEST_MAIN(ScaleTest)
#include "tst_scale.moc"
