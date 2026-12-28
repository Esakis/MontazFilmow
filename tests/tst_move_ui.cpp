#include "app/EditorController.h"
#include "core/Project.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <utility>

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;

namespace {
QString fixture(const char* n) { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(n)); }
QQuickItem* find(QQuickItem* root, const std::function<bool(QQuickItem*)>& pred) {
    if (!root) return nullptr;
    if (pred(root)) return root;
    for (auto* child : root->childItems()) if (auto* found = find(child, pred)) return found;
    return nullptr;
}
QQuickItem* named(QQuickWindow* w, const QString& n) {
    return find(w->contentItem(), [&](QQuickItem* i) { return i->objectName() == n && i->isVisible(); });
}
QQuickItem* clipItem(QQuickWindow* w, const Id& id) {
    return find(w->contentItem(), [&](QQuickItem* i) { return i->objectName() == QStringLiteral("timelineClip") && i->property("clipId").toString() == QString::fromStdString(id) && i->isVisible(); });
}
QPoint center(QQuickItem* i) { return i->mapToScene(QPointF(i->width()/2, i->height()/2)).toPoint(); }
QString sourceId(EditorController* c, int row) {
    auto* m=c->sourceModel(); return m->data(m->index(row,0),SourceModel::SourceIdRole).toString();
}
std::vector<Clip> videos(const Project& p) {
    std::vector<Clip> v; for (const auto& c:p.clips) if (c.track==TrackKind::Video) v.push_back(c);
    std::sort(v.begin(),v.end(),[](const Clip& a,const Clip& b){ return a.startUs<b.startUs; }); return v;
}
const Clip* byId(const Project& p, const Id& id) {
    for (const auto& c:p.clips) if (c.id==id) return &c; return nullptr;
}
const Clip* linked(const Project& p, const Clip& v) {
    for (const auto& c:p.clips) if (c.track==TrackKind::Original && c.linkId && c.linkId==v.linkId) return &c; return nullptr;
}
int number(const QImage& image) {
    if (image.width()<64 || image.height()<36) return -1;
    int result=0;
    for (int bit=0;bit<8;++bit) {
        const int x=qRound((36+bit*48)*image.width()/640.0), y=qRound(320*image.height()/360.0);
        int sum=0; for(int dy=-1;dy<=1;++dy) for(int dx=-1;dx<=1;++dx) sum+=qGray(image.pixel(x+dx,y+dy));
        if(sum/9>180) result|=1<<bit; else if(sum/9>70) return -1;
    }
    return result;
}
QString output() { return QDir(QString::fromUtf8(MOVE_UI_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); }
void moveMouse(QQuickWindow* w, const QPoint& from, const QPoint& to) {
    // Several actual move events ensure the pointer crosses the Qt drag threshold.
    for (int step=1;step<=8;++step) QTest::mouseMove(w,from+(to-from)*step/8,30);
}
bool sameDocument(const Project& a,const Project& b) {
    return a.schemaVersion==b.schemaVersion && a.id==b.id && a.profile==b.profile && a.sources==b.sources && a.clips==b.clips && a.cues==b.cues && a.tracks==b.tracks;
}
QString listenTone(EditorController* c,bool chirp) {
    if (!c->play()) return QStringLiteral("Nie udało się uruchomić odtwarzania");
    QElapsedTimer timer; timer.start(); QByteArray collected; qint64 next=-1, lastBlock=-1, firstFrame=-1; quint64 generation=0; QAudioFormat format;
    while(timer.elapsed()<10000 && c->playing()) {
        const auto d=c->audioDiagnostics(); const auto f=d.deviceFormat; const int bytes=f.bytesPerFrame();
        if(d.deviceGeneration && f.isValid() && f.channelCount()>=2 && bytes>0 && !d.lastAcceptedPcm.isEmpty()) {
            if (d.lastAcceptedFirstDeviceFrame==lastBlock) { QTest::qWait(2); continue; }
            if(generation!=d.generation || format!=f || (next>=0 && next!=d.lastAcceptedFirstDeviceFrame)) {
                collected.clear(); generation=d.generation; format=f; next=d.lastAcceptedFirstDeviceFrame; firstFrame=next;
            }
            lastBlock=d.lastAcceptedFirstDeviceFrame;
            if(d.lastAcceptedFirstDeviceFrame==next) {
                collected+=d.lastAcceptedPcm; next+=d.lastAcceptedPcm.size()/bytes;
            }
            const auto n=collected.size()/bytes;
            if(n>=f.sampleRate()*80/1000) {
                const double time=double(d.startUs)/1000000.0 + (double(firstFrame)+double(n)/2)/f.sampleRate();
                const double chirpHz=400.0+100.0*time;
                const double expected=chirp ? chirpHz : 440.0;
                const double competitor=chirp ? 440.0 : chirpHz;
                for(int channel=0;channel<2;++channel) {
                    const auto amplitude=[&](double hz) { double re=0,im=0; for(qsizetype i=0;i<n;++i) {
                        const auto v=f.normalizedSampleValue(collected.constData()+i*bytes+channel*f.bytesPerSample());
                        const double a=2*std::numbers::pi*hz*double(i)/f.sampleRate(); re+=v*std::cos(a); im+=v*std::sin(a);
                    } return 2*std::hypot(re,im)/double(n); };
                    const auto peak=amplitude(expected), rival=amplitude(competitor);
                    if(peak<0.015 || peak<1.8*rival) { c->pause(); return QStringLiteral("Błędny ton PCM, kanał %1, %2 Hz").arg(channel).arg(expected); }
                    qInfo()<<"PCM kanał"<<channel<<"Hz"<<expected<<"amplituda"<<peak<<"konkurent Hz"<<competitor<<"amplituda"<<rival<<"rate"<<f.sampleRate()<<"ramek"<<n;
                }
                c->pause(); return {};
            }
        }
        QTest::qWait(2);
    }
    c->pause(); return QStringLiteral("Brak wystarczającego ciągłego PCM w urządzeniu audio");
}
}

class MoveUiTest : public QObject {
    Q_OBJECT
private slots:
    void reorderAndUndo();
    void libraryInsertionAndCancel();
    void freeMoveAndTrimControls();
    void collisionAndIndependentTracks();
    void trimmedReorder();
};

void MoveUiTest::reorderAndUndo() {
    const QString dir=output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote()<<"Zrzuty move:"<<dir;
    for (const char* n : {"A.mp4","B.mp4","t17-numbered-30.mp4"}) QVERIFY2(QFileInfo::exists(fixture(n)),n);
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4")),QUrl::fromLocalFile(fixture("B.mp4")),QUrl::fromLocalFile(fixture("t17-numbered-30.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),3);
    for(int i=0;i<3;++i) QVERIFY(c->appendSource(sourceId(c,i)));
    const Project original=c->project(); const auto before=videos(original); QCOMPARE(before.size(),size_t(3));
    QCOMPARE(projectEndUs(original),TimeUs(15000000));
    auto* from=clipItem(w,before[2].id); auto* first=clipItem(w,before[0].id); QVERIFY(from && first);
    const QPoint start=center(from); const QPoint target=first->mapToScene(QPointF(1,first->height()/2)).toPoint();
    const auto revision=c->documentRevision();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,start); moveMouse(w,start,target);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000); QVERIFY(c->moveState().value("insertion").toBool()); QVERIFY(c->moveState().value("valid").toBool());
    QCOMPARE(c->documentRevision(),revision); QVERIFY(sameDocument(c->project(),original));
    auto* marker=named(w,QStringLiteral("timelineInsertionMarker")); QVERIFY(marker);
    QVERIFY(std::abs(marker->property("positionX").toDouble())<2.0);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("reorder-drag.png"))));
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,target);
    QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000); QTRY_VERIFY_WITH_TIMEOUT(c->documentRevision()>revision,5000);
    const auto after=videos(c->project()); QCOMPARE(after.size(),size_t(3));
    QCOMPARE(after[0].id,before[2].id); QCOMPARE(after[1].id,before[0].id); QCOMPARE(after[2].id,before[1].id);
    for(int i=0;i<3;++i) {
        QCOMPARE(after[i].startUs,TimeUs(i)*5000000); const auto* audio=linked(c->project(),after[i]); QVERIFY(audio);
        const auto* oldVideo=byId(original,after[i].id); QVERIFY(oldVideo); const auto* oldAudio=linked(original,*oldVideo); QVERIFY(oldAudio);
        QCOMPARE(audio->id,oldAudio->id); QCOMPARE(audio->startUs,after[i].startUs); QCOMPARE(audio->sourceId,after[i].sourceId);
    }
    QCOMPARE(projectEndUs(c->project()),TimeUs(15000000)); QCOMPARE(c->timelineDurationUs(),qint64(15000000));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("reorder-drop.png"))));
    c->showFilm(); QVERIFY(c->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    QCOMPARE(number(c->previewImage()),31);
    const auto movedAudioError=listenTone(c,true); QVERIFY2(movedAudioError.isEmpty(),qPrintable(movedAudioError));
    auto state=[&](const char* when) {auto* focus=w->activeFocusItem(); qInfo()<<"Undo diagnostic"<<when<<"window active"<<w->isActive()<<"focus"<<(focus ? focus->objectName() : QStringLiteral("<none>"))<<"canUndo"<<c->canUndo()<<"playing"<<c->playing()<<"revision"<<c->documentRevision();};
    state("before activation"); if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000)); state("before key"); QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTest::qWait(100); state("after"); QTRY_VERIFY_WITH_TIMEOUT(sameDocument(c->project(),original),5000);
    QVERIFY(c->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    const auto image=c->previewImage(); QVERIFY(!image.isNull()); const auto color=image.pixelColor(image.width()/2,image.height()/2);
    QVERIFY(color.isValid() && color.red()>160 && color.blue()<90 && color.green()<90);
    const auto undoAudioError=listenTone(c,false); QVERIFY2(undoAudioError.isEmpty(),qPrintable(undoAudioError));
    w->close();
}
void MoveUiTest::trimmedReorder() {
    const QString dir=output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote()<<"Zrzuty move:"<<dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4")),QUrl::fromLocalFile(fixture("t17-numbered-30.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->appendSource(sourceId(c,0))); QVERIFY(c->appendSource(sourceId(c,1)));
    const auto initial=videos(c->project()); QCOMPARE(initial.size(),size_t(2));
    auto* item=clipItem(w,initial[1].id); QVERIFY(item);
    auto* edge=find(item,[](QQuickItem* i){return i->objectName()==QStringLiteral("clipEndHandle");}); QVERIFY(edge && edge->width()>0);
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    const auto oldLast=c->trimState().value("lastFrame").toLongLong(); QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Left);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("lastFrame").toLongLong()==oldLast-1,30000);
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    const Project trimmed=c->project(); const auto* oldVideo=byId(trimmed,initial[1].id); QVERIFY(oldVideo && oldVideo->trimTiming);
    const auto* oldAudio=linked(trimmed,*oldVideo); QVERIFY(oldAudio && oldAudio->trimTiming);
    const auto oldVideoCopy=*oldVideo, oldAudioCopy=*oldAudio;
    item=clipItem(w,initial[1].id); auto* first=clipItem(w,initial[0].id); QVERIFY(item && first);
    const QPoint from=center(item), to=first->mapToScene(QPointF(1,first->height()/2)).toPoint(); const auto revision=c->documentRevision();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from); moveMouse(w,from,to);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000); QVERIFY(c->moveState().value("valid").toBool());
    QVERIFY(c->moveState().value("insertion").toBool()); QVERIFY(named(w,QStringLiteral("timelineInsertionMarker")));
    QCOMPARE(c->documentRevision(),revision); QVERIFY(sameDocument(c->project(),trimmed));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("trimmed-drag.png"))));
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    const auto* newVideo=byId(c->project(),oldVideoCopy.id); const auto* newAudio=byId(c->project(),oldAudioCopy.id);
    QVERIFY(newVideo && newAudio && newVideo->trimTiming && newAudio->trimTiming);
    QCOMPARE(newVideo->startUs,TimeUs(0)); QCOMPARE(newAudio->startUs,newVideo->startUs);
    for (const auto& pair : {std::pair<Clip,Clip>{oldVideoCopy,*newVideo},std::pair<Clip,Clip>{oldAudioCopy,*newAudio}}) {
        const auto& old=pair.first; const auto& now=pair.second;
        const auto delta=subtractPreciseTime({now.startUs,now.startFraction},{old.startUs,old.startFraction});
        QVERIFY(now.trimTiming->audioTimelineOrigin==addSignedPreciseTime(old.trimTiming->audioTimelineOrigin,delta));
        QVERIFY(now.trimTiming->sourceIn==old.trimTiming->sourceIn); QVERIFY(now.trimTiming->sourceOut==old.trimTiming->sourceOut);
        QVERIFY(now.trimTiming->frameIn==old.trimTiming->frameIn); QVERIFY(now.trimTiming->audioSourceOrigin==old.trimTiming->audioSourceOrigin);
        QVERIFY(now.trimTiming->audioSourceEnd==old.trimTiming->audioSourceEnd);
    }
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("trimmed-drop.png"))));
    c->showFilm(); QVERIFY(c->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    QCOMPARE(number(c->previewImage()),31);
    const auto undoState = [&](const char *when) {
        const auto *focus = w->activeFocusItem();
        qInfo() << "R30 move undo" << when << "active" << w->isActive()
                << "focus" << (focus ? focus->objectName() : QStringLiteral("<none>"))
                << "canUndo" << c->canUndo() << "revision" << c->documentRevision()
                << "timelineShortcutsEnabled" << w->property("timelineShortcutsEnabled")
                << "shortcutOverlayOpen" << w->property("shortcutOverlayOpen")
                << "editingText" << w->property("editingText");
    };
    undoState("before activation");
    if (!w->isActive()) w->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000));
    undoState("before key");
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    undoState("after key");
    QTRY_VERIFY_WITH_TIMEOUT(sameDocument(c->project(),trimmed),5000); w->close();
}

void MoveUiTest::collisionAndIndependentTracks() {
    const QString dir=output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote()<<"Zrzuty move:"<<dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4")),QUrl::fromLocalFile(fixture("B.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->appendSource(sourceId(c,0))); QVERIFY(c->appendSource(sourceId(c,1)));
    const Project beforeSetup=c->project(); Project setup=beforeSetup; const auto shots=videos(setup); QCOMPARE(shots.size(),size_t(2));
    const auto* originalAudio=linked(setup,shots[0]); QVERIFY(originalAudio);
    Clip obstacle=*originalAudio; obstacle.id=newId(); obstacle.linkId.reset(); obstacle.startUs=10000000;
    Clip music=obstacle; music.id=newId(); music.track=TrackKind::Music; music.startUs=12000000;
    Clip voice=obstacle; voice.id=newId(); voice.track=TrackKind::Voice; voice.startUs=13000000;
    setup.clips.push_back(obstacle); setup.clips.push_back(music); setup.clips.push_back(voice);
    Cue cue; cue.startUs=17000000; cue.endUs=19000000; cue.text="Napisy"; setup.cues.push_back(cue);
    QString error; QVERIFY2(c->apply(setup,&error),qPrintable(error)); const Project original=c->project();
    QCOMPARE(projectEndUs(original),TimeUs(19000000));
    auto* item=clipItem(w,shots[0].id); QVERIFY(item); const QPoint from=center(item), to=from+QPoint(520,48);
    QVERIFY(QRect(QPoint(),w->size()).contains(to)); const auto revision=c->documentRevision();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from); moveMouse(w,from,to);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000); QVERIFY(!c->moveState().value("valid").toBool());
    QVERIFY(!c->moveError().isEmpty()); QCOMPARE(c->documentRevision(),revision); QVERIFY(sameDocument(c->project(),original));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("collision-drag.png"))));
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    QCOMPARE(c->documentRevision(),revision); QVERIFY(sameDocument(c->project(),original));
    QVERIFY(byId(c->project(),obstacle.id) && *byId(c->project(),obstacle.id)==obstacle);
    QVERIFY(byId(c->project(),music.id) && *byId(c->project(),music.id)==music);
    QVERIFY(byId(c->project(),voice.id) && *byId(c->project(),voice.id)==voice);
    QVERIFY(c->project().cues==original.cues); QCOMPARE(projectEndUs(c->project()),TimeUs(19000000));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("collision-drop.png"))));
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(sameDocument(c->project(),beforeSetup),5000);
    w->close();
}

void MoveUiTest::libraryInsertionAndCancel() {
    const QString dir=output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote()<<"Zrzuty move:"<<dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4")),QUrl::fromLocalFile(fixture("B.mp4")),QUrl::fromLocalFile(fixture("t17-numbered-30.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),3);
    QVERIFY(c->appendSource(sourceId(c,0))); QVERIFY(c->appendSource(sourceId(c,1)));
    const Project original=c->project(); const auto before=videos(original); QCOMPARE(before.size(),size_t(2));
    auto* row=find(w->contentItem(),[&](QQuickItem* i){return i->objectName()==QStringLiteral("sourceRow") && i->isVisible() && i->property("sourceId").toString()==sourceId(c,0);});
    auto* b=clipItem(w,before[1].id); QVERIFY(row && b);
    const QPoint start=center(row), target=b->mapToScene(QPointF(2,b->height()/2)).toPoint(); const auto rev=c->documentRevision();
    qInfo() << "Library diagonal drag:" << start << "->" << target;
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,start);
    for (int step=1;step<=8;++step) {
        const QPoint point=start+(target-start)*step/8;
        QTest::mouseMove(w,point,30);
        qInfo() << "Library drag step" << step << point << "active" << c->moveActive();
    }
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000);
    qInfo() << "R30 Escape" << "active" << w->isActive()
            << "focus" << (w->activeFocusItem() ? w->activeFocusItem()->objectName() : QStringLiteral("<none>"))
            << "editorShortcutsBlocked" << w->property("editorShortcutsBlocked")
            << "shortcutsAvailable" << w->property("shortcutsAvailable")
            << "timelineGestureActive" << w->property("timelineGestureActive")
            << "moveActive" << c->moveActive() << "revision" << c->documentRevision();
    QVERIFY(w->isActive()); QTest::keyClick(w,Qt::Key_Escape); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,target); QTest::qWait(100);
    QCOMPARE(c->documentRevision(),rev); QVERIFY(sameDocument(c->project(),original));
    auto* first=clipItem(w,before[0].id); QVERIFY(first);
    const QPoint verticalTarget=first->mapToScene(QPointF(1,first->height()/2)).toPoint();
    const QPoint verticalStart=row->mapToScene(QPointF(qBound(2.0, double(verticalTarget.x())-row->mapToScene(QPointF()).x(), row->width()-2.0),row->height()/2)).toPoint();
    qInfo() << "Library near-vertical drag:" << verticalStart << "->" << verticalTarget;
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,verticalStart); moveMouse(w,verticalStart,verticalTarget);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000);
    qInfo() << "R30 Escape" << "active" << w->isActive()
            << "focus" << (w->activeFocusItem() ? w->activeFocusItem()->objectName() : QStringLiteral("<none>"))
            << "editorShortcutsBlocked" << w->property("editorShortcutsBlocked")
            << "shortcutsAvailable" << w->property("shortcutsAvailable")
            << "timelineGestureActive" << w->property("timelineGestureActive")
            << "moveActive" << c->moveActive() << "revision" << c->documentRevision();
    QVERIFY(w->isActive()); QTest::keyClick(w,Qt::Key_Escape); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,verticalTarget); QTest::qWait(100);
    QCOMPARE(c->documentRevision(),rev); QVERIFY(sameDocument(c->project(),original));
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,start); moveMouse(w,start,target);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000); QVERIFY(c->moveState().value("insertion").toBool()); QVERIFY(c->moveState().value("valid").toBool());
    QCOMPARE(c->documentRevision(),rev); QVERIFY(sameDocument(c->project(),original));
    auto* marker=named(w,QStringLiteral("timelineInsertionMarker")); QVERIFY(marker);
    QVERIFY(std::abs(c->moveState().value("markerUs").toDouble()-5000000.0)<1.0);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("library-drag.png"))));
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,target); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    const auto after=videos(c->project()); QCOMPARE(after.size(),size_t(3));
    QCOMPARE(after[0].id,before[0].id); QCOMPARE(after[2].id,before[1].id);
    QCOMPARE(after[1].sourceId,before[0].sourceId); QVERIFY(after[1].id!=before[0].id);
    QCOMPARE(after[1].startUs,TimeUs(5000000)); QCOMPARE(after[2].startUs,TimeUs(10000000));
    QVERIFY(linked(c->project(),after[1])); QCOMPARE(projectEndUs(c->project()),TimeUs(15000000));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("library-drop.png"))));
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(sameDocument(c->project(),original),5000);
    b=clipItem(w,before[1].id); auto* a=clipItem(w,before[0].id); QVERIFY(a && b);
    const QPoint from=center(b), to=a->mapToScene(QPointF(1,a->height()/2)).toPoint();
    const auto cancelRev=c->documentRevision(); QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from); moveMouse(w,from,to);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000); QVERIFY(sameDocument(c->project(),original));
    qInfo() << "R30 Escape" << "active" << w->isActive()
            << "focus" << (w->activeFocusItem() ? w->activeFocusItem()->objectName() : QStringLiteral("<none>"))
            << "editorShortcutsBlocked" << w->property("editorShortcutsBlocked")
            << "shortcutsAvailable" << w->property("shortcutsAvailable")
            << "timelineGestureActive" << w->property("timelineGestureActive")
            << "moveActive" << c->moveActive() << "revision" << c->documentRevision();
    QVERIFY(w->isActive()); QTest::keyClick(w,Qt::Key_Escape); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to); QTest::qWait(100);
    QCOMPARE(c->documentRevision(),cancelRev); QVERIFY(sameDocument(c->project(),original)); w->close();
}

void MoveUiTest::freeMoveAndTrimControls() {
    const QString dir=output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote()<<"Zrzuty move:"<<dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4")),QUrl::fromLocalFile(fixture("B.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->appendSource(sourceId(c,0))); QVERIFY(c->appendSource(sourceId(c,1)));
    const Project original=c->project(); const auto before=videos(original); QCOMPARE(before.size(),size_t(2));
    auto* item=clipItem(w,before[0].id); QVERIFY(item); const QPoint p=center(item);
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,p); QVERIFY(!c->moveActive()); QVERIFY(!c->trimActive()); QVERIFY(sameDocument(c->project(),original));
    QVERIFY(named(w,QStringLiteral("trimStartButton"))); QVERIFY(named(w,QStringLiteral("trimEndButton")));
    auto* edge=find(item,[](QQuickItem* i){return i->objectName()==QStringLiteral("clipEndHandle");}); QVERIFY(edge && edge->width()>0);
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge)); QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    const auto rev=c->documentRevision(); const auto last=c->trimState().value("lastFrame").toLongLong();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Left); QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("lastFrame").toLongLong()==last-1,30000);
    QCOMPARE(c->documentRevision(),rev); QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),5000);
    const Project trimmed=c->project(); QVERIFY(!sameDocument(trimmed,original));
    // Drag linked audio to the free region after B; the motion is measured from the press point.
    const auto* audio=linked(trimmed,before[0]); QVERIFY(audio && audio->trimTiming); const Clip audioBefore=*audio;
    const auto* videoBefore=byId(trimmed,before[0].id); QVERIFY(videoBefore && videoBefore->trimTiming);
    item=clipItem(w,audio->id); QVERIFY(item);
    const QPoint from=center(item), to=from+QPoint(520,0); QVERIFY(QRect(QPoint(),w->size()).contains(to));
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::mousePress(w,Qt::LeftButton,Qt::ShiftModifier,from); moveMouse(w,from,to);
    QTRY_VERIFY_WITH_TIMEOUT(c->moveActive(),5000); QVERIFY(!c->moveState().value("insertion").toBool());
    QVERIFY(c->moveState().value("valid").toBool()); QCOMPARE(c->documentRevision(),rev+1); QVERIFY(sameDocument(c->project(),trimmed));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("audio-free-drag.png"))));
    QTest::mouseRelease(w,Qt::LeftButton,Qt::ShiftModifier,to); QTRY_VERIFY_WITH_TIMEOUT(!c->moveActive(),5000);
    const auto* moved=byId(c->project(),before[0].id); QVERIFY(moved); QCOMPARE(moved->startUs,TimeUs(10000000));
    const auto* movedAudio=byId(c->project(),audio->id); QVERIFY(movedAudio); QCOMPARE(movedAudio->startUs,moved->startUs);
    QVERIFY(movedAudio->trimTiming && moved->trimTiming);
    QVERIFY(movedAudio->trimTiming->sourceIn==audioBefore.trimTiming->sourceIn);
    QVERIFY(movedAudio->trimTiming->sourceOut==audioBefore.trimTiming->sourceOut);
    QVERIFY(moved->trimTiming->sourceIn==videoBefore->trimTiming->sourceIn);
    QVERIFY(moved->trimTiming->sourceOut==videoBefore->trimTiming->sourceOut);
    QCOMPARE(projectEndUs(c->project()),TimeUs(14966666));
    QVERIFY(projectEndTime(c->project()) == (PreciseTimeUs{14966666, Submicrosecond(2,3)}));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("audio-free-drop.png"))));
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(sameDocument(c->project(),trimmed),5000);
    QVERIFY(QTest::qWaitForWindowActive(w, 5000) || (w->requestActivate(), QTest::qWaitForWindowActive(w, 5000))); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTRY_VERIFY_WITH_TIMEOUT(sameDocument(c->project(),original),5000); w->close();
}
QTEST_MAIN(MoveUiTest)
#include "tst_move_ui.moc"
