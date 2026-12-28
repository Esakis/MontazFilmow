#include "app/EditorController.h"
#include "app/DocumentController.h"
#include "storage/Recovery.h"
#include "core/Project.h"
#include "preview/PreviewItem.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <functional>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;
namespace preview = montaz::preview;

namespace {
QString fixture(const char* name) { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)); }
QString id(EditorController* c, int row) {
    auto* m = c->sourceModel();
    return m->data(m->index(row, 0), SourceModel::SourceIdRole).toString();
}
QQuickItem* findItem(QQuickItem* root, const std::function<bool(QQuickItem*)>& predicate) {
    if (!root) return nullptr;
    if (predicate(root)) return root;
    for (auto* child : root->childItems()) if (auto* item = findItem(child, predicate)) return item;
    return nullptr;
}
QQuickItem* named(QQuickWindow* w, const QString& name) {
    return findItem(w->contentItem(), [&](QQuickItem* i) { return i->objectName() == name && i->isVisible(); });
}
QQuickItem* handle(QQuickWindow* w, const QString& clipId, bool end) {
    auto* clip = findItem(w->contentItem(), [&](QQuickItem* i) {
        return i->objectName() == QStringLiteral("timelineClip") && i->property("clipId").toString() == clipId
            && i->property("isVideo").toBool() && i->isVisible();
    });
    return findItem(clip, [&](QQuickItem* i) { return i->objectName() == (end ? QStringLiteral("clipEndHandle") : QStringLiteral("clipStartHandle")); });
}
QPoint center(QQuickItem* i) { return i->mapToScene(QPointF(i->width()/2, i->height()/2)).toPoint(); }
bool usable(QQuickWindow* w, QQuickItem* i) {
    return i && i->isVisible() && i->isEnabled() && i->width() > 0 && i->height() > 0
        && QRect(QPoint(), w->size()).contains(center(i));
}
bool click(QQuickWindow* w, QQuickItem* i) {
    if (!usable(w, i)) return false;
    QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, center(i)); return true;
}
bool propertyValues(QQuickWindow* w, const QString& start, const QString& end, const QString& duration) {
    auto* a=named(w,QStringLiteral("trimPropertyStart"));
    auto* b=named(w,QStringLiteral("trimPropertyEnd"));
    auto* d=named(w,QStringLiteral("trimPropertyDuration"));
    return a && b && d && a->property("value").toString()==start
        && b->property("value").toString()==end && d->property("value").toString()==duration;
}
bool insidePanel(QQuickWindow* w, QQuickItem* item) {
    auto* panel=named(w,QStringLiteral("clipProperties"));
    if (!usable(w,panel) || !usable(w,item)) return false;
    const QRectF p(panel->mapToScene(QPointF{}),QSizeF(panel->width(),panel->height()));
    const QRectF r(item->mapToScene(QPointF{}),QSizeF(item->width(),item->height()));
    return p.contains(r) && QRectF(QPointF{},QSizeF(w->size())).contains(r);
}
int number(const QImage& image) {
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
QString output() {
    return QDir(QString::fromUtf8(TRIM_UI_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
}
int numberOnScreen(QQuickWindow* w, QQuickItem* item, const QImage& shot) {
    if (!usable(w,item) || shot.isNull()) return -1;
    const QSizeF fitted=QSizeF(640,360).scaled(item->size(),Qt::KeepAspectRatio);
    const QPointF top((item->width()-fitted.width())/2,(item->height()-fitted.height())/2);
    int result=0;
    for (int bit=0;bit<8;++bit) {
        const auto scene=item->mapToScene(top+QPointF((36+bit*48)*fitted.width()/640.0,320*fitted.height()/360.0));
        const QPoint pixel(qRound(scene.x()*shot.width()/w->width()),qRound(scene.y()*shot.height()/w->height()));
        if (!shot.rect().contains(pixel)) return -1;
        const int gray=qGray(shot.pixel(pixel));
        if (gray>180) result|=1<<bit; else if (gray>70) return -1;
    }
    return result;
}
QColor screenCenter(QQuickWindow* w, QQuickItem* item, const QImage& shot) {
    const auto p=item->mapToScene(QPointF(item->width()/2,item->height()/2));
    const QPoint pixel(qRound(p.x()*shot.width()/w->width()),qRound(p.y()*shot.height()/w->height()));
    return shot.rect().contains(pixel) ? shot.pixelColor(pixel) : QColor{};
}
// Poll only the PCM accepted by the test's own QAudioSink; no recording or system changes.
QString listenAround(EditorController* c, qint64 expectedStart, qint64 expectedEnd,
                     bool chirpBefore, bool blueAfter, bool silentBefore=false) {
    QElapsedTimer timer; timer.start(); int rate=0, channels=0; quint64 generation=0;
    qint64 observedStart=-1, observedEnd=-1, lastBlock=-1, maxPlayed=0;
    quint64 deviceGeneration=0, documentRevision=0; QByteArray deviceId;
    std::vector<float> pcm;
    while (c->playing() && timer.elapsed()<15000) {
        const auto d=c->audioDiagnostics(); const auto fmt=d.deviceFormat;
        if (d.state==preview::AudioOutputState::DeviceLost || d.state==preview::AudioOutputState::OutputError || d.state==preview::AudioOutputState::DecodeError)
            return QStringLiteral("Blad odsluchu po %1 ms: stan %2, komunikat %3, generacja %4, urzadzenie %5, odegrane %6, wyslane %7")
                .arg(timer.elapsed()).arg(int(d.state)).arg(d.notice).arg(d.generation).arg(d.deviceGeneration).arg(d.playedDeviceFrames).arg(d.submittedDeviceFrames);
        if (d.deviceGeneration && fmt.isValid() && fmt.channelCount()>=2 && !d.lastAcceptedPcm.isEmpty()) {
            if (!rate) {
                rate=fmt.sampleRate(); channels=fmt.channelCount(); generation=d.generation;
                deviceGeneration=d.deviceGeneration; documentRevision=d.documentRevision; deviceId=d.deviceId;
                observedStart=d.startUs; observedEnd=d.endUs;
                qInfo() << "Odsłuch start ms" << timer.elapsed() << "generacja" << generation
                        << "urządzenie" << deviceGeneration << "rewizja" << documentRevision
                        << "format" << fmt << "zakres" << observedStart << observedEnd
                        << "blok" << d.lastAcceptedFirstDeviceFrame;
                pcm.assign(static_cast<std::size_t>((3*rate+4096)*2),std::numeric_limits<float>::quiet_NaN());
            }
            if (rate!=fmt.sampleRate() || channels!=fmt.channelCount() || generation!=d.generation)
                return QStringLiteral("Zmiana formatu lub generacji po %1 ms: gen %2->%3, urzadzenie %4->%5 (id zgodne %6), rewizja %7->%8, Hz %9->%10, kanaly %11->%12, zakres %13..%14 -> %15..%16, blok %17, stan %18, komunikat %19, odegrane %20, wyslane %21")
                    .arg(timer.elapsed()).arg(generation).arg(d.generation).arg(deviceGeneration).arg(d.deviceGeneration)
                    .arg(deviceId==d.deviceId).arg(documentRevision).arg(d.documentRevision).arg(rate).arg(fmt.sampleRate())
                    .arg(channels).arg(fmt.channelCount()).arg(observedStart).arg(observedEnd).arg(d.startUs).arg(d.endUs).arg(d.lastAcceptedFirstDeviceFrame)
                    .arg(int(d.state)).arg(d.notice).arg(d.playedDeviceFrames).arg(d.submittedDeviceFrames);
            const int frameBytes=fmt.bytesPerFrame(), sampleBytes=fmt.bytesPerSample();
            if (frameBytes<=0 || sampleBytes<=0 || d.lastAcceptedPcm.size()%frameBytes) return QStringLiteral("Niepełny blok PCM");
            if (d.lastAcceptedFirstDeviceFrame!=lastBlock) {
                lastBlock=d.lastAcceptedFirstDeviceFrame;
                const auto n=d.lastAcceptedPcm.size()/frameBytes;
                for (qsizetype i=0;i<n;++i) {
                    const qint64 frame=lastBlock+i;
                    if (frame<0 || static_cast<std::size_t>(2*frame+1)>=pcm.size()) return QStringLiteral("PCM poza zakresem");
                    for(int ch=0;ch<2;++ch) pcm[static_cast<std::size_t>(2*frame+ch)] =
                        fmt.normalizedSampleValue(d.lastAcceptedPcm.constData()+i*frameBytes+ch*sampleBytes);
                }
            }
            maxPlayed=std::max(maxPlayed,static_cast<qint64>(d.playedDeviceFrames));
        }
        QTest::qWait(2);
    }
    const auto finalDiagnostics=c->audioDiagnostics();
    if (finalDiagnostics.state==preview::AudioOutputState::DeviceLost || finalDiagnostics.state==preview::AudioOutputState::OutputError || finalDiagnostics.state==preview::AudioOutputState::DecodeError)
        return QStringLiteral("Blad na koncu odsluchu: stan %1, komunikat %2, generacja %3, urzadzenie %4, odegrane %5, wyslane %6")
            .arg(int(finalDiagnostics.state)).arg(finalDiagnostics.notice).arg(finalDiagnostics.generation).arg(finalDiagnostics.deviceGeneration)
            .arg(finalDiagnostics.playedDeviceFrames).arg(finalDiagnostics.submittedDeviceFrames);
    if (c->playing()) return QStringLiteral("Odsłuch nie zakończył się");
    if (!rate || maxPlayed<=0 || std::abs(observedStart-expectedStart)>1000 || std::abs(observedEnd-expectedEnd)>1000)
        return QStringLiteral("Błędny zakres lub brak rzeczywistego wyjścia audio: %1..%2").arg(observedStart).arg(observedEnd);
    const int durationMs=int((observedEnd-observedStart)/1000);
    for (int zone=0; zone<2; ++zone) {
        const int middleMs=zone==0 ? durationMs/4 : 3*durationMs/4;
        const qint64 centerFrame=qint64(middleMs)*rate/1000;
        const qint64 radius=rate/8, window=rate/100;
        bool found=false;
        for(qint64 start=std::max<qint64>(0,centerFrame-radius); start<centerFrame+radius && !found; start+=std::max(1,rate/1000)) {
            if (static_cast<std::size_t>(2*(start+window))>pcm.size()) break;
            bool complete=true;
            for(qint64 i=0;i<window;++i) if (!std::isfinite(pcm[static_cast<std::size_t>(2*(start+i))]) || !std::isfinite(pcm[static_cast<std::size_t>(2*(start+i)+1)])) { complete=false; break; }
            if (!complete) continue;
            const double at=(double(observedStart)/1000000.0)+(double(start)+double(window)/2)/rate;
            const double hz=zone==0 && chirpBefore ? 400+100*at : zone==1 && blueAfter ? 880 : 440;
            for(int ch=0;ch<2;++ch) {
                if (zone==0 && silentBefore) {
                    float peak=0;
                    for(qint64 i=0;i<window;++i) peak=std::max(peak,std::abs(pcm[static_cast<std::size_t>(2*(start+i)+ch)]));
                    if (peak>0.002f) return QStringLiteral("Przed początkiem cięcia nie ma ciszy");
                    qInfo() << "Cisza przed początkiem, kanal" << ch << "szczyt" << peak;
                    continue;
                }
                const auto amp=[&](double frequency) { double re=0,im=0; for(qint64 i=0;i<window;++i) {
                    const double a=2*std::numbers::pi*frequency*double(i)/rate, v=pcm[static_cast<std::size_t>(2*(start+i)+ch)];
                    re+=v*std::cos(a); im+=v*std::sin(a);
                } return 2*std::hypot(re,im)/double(window); };
                const double peak=amp(hz), other=amp(hz+200);
                if (peak<=0.015 || peak<=1.5*other) return QStringLiteral("Niepoprawny ton PCM, zakres %1 kanał %2, Hz %3 amplituda %4").arg(zone).arg(ch).arg(hz).arg(peak);
                qInfo() << "PCM zakres" << zone << "kanal" << ch << "Hz" << hz << "amplituda" << peak << "start" << start;
            }
            found=true;
        }
        if(!found) return QStringLiteral("Brak ciągłego 10 ms PCM w zakresie %1").arg(zone);
    }
    qInfo() << "Odsłuch us" << observedStart << observedEnd << "Hz urządzenia" << rate << "odegrane" << maxPlayed;
    return {};
}
}

class TrimUiTest : public QObject {
    Q_OBJECT
private slots:
    void k4();
    void numericAndDrag();
    void oneFrameHandle();
    void startPlaybackBounds();
    void silentAndVfr_data();
    void silentAndVfr();
};

void TrimUiTest::k4() {
    const QString dir = QDir(QString::fromUtf8(RECOVERY_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "K4 dowody:" << dir;
    QVERIFY(QFileInfo::exists(fixture("t17-numbered-30.mp4")));
    QVERIFY(QFileInfo::exists(fixture("B.mp4")));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000));
    w->requestActivate(); QTest::qWait(150);
    QObject::connect(w, &QWindow::activeChanged, w, [w] { qInfo() << "R29 k4 active changed" << w->isActive(); });
    QObject::connect(w, &QQuickWindow::activeFocusItemChanged, w, [w] {
        const auto *focus = w->activeFocusItem();
        qInfo() << "R29 k4 focus changed" << (focus ? focus->metaObject()->className() : "<none>")
                << (focus ? focus->objectName() : QStringLiteral("<none>"));
    });
    auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("t17-numbered-30.mp4")), QUrl::fromLocalFile(fixture("B.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    QVERIFY(c->appendSource(id(c,0))); QVERIFY(c->appendSource(id(c,1)));
    const auto original = c->project();
    QString clipId;
    for (const auto& clip : original.clips) if (clip.track == TrackKind::Video && clip.startUs == 0) clipId = QString::fromStdString(clip.id);
    QVERIFY(!clipId.isEmpty());
    c->showFilm(); QVERIFY(c->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision() == c->documentRevision() && c->frameGeneration() == c->requestGeneration(),30000);
    QCOMPARE(number(c->previewImage()),31);
    auto* edge = handle(w,clipId,true); QVERIFY2(usable(w,edge),"Brak dostępnego uchwytu końca klipu");
    QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    QCOMPARE(c->trimState().value("edge").toInt(),int(EditorController::TrimEnd));
    auto* panel = named(w,QStringLiteral("trimPanel")); QVERIFY2(panel,"Brak widocznego panelu przycinania");
    auto* beforeItem=qobject_cast<montaz::preview::PreviewItem*>(named(w,QStringLiteral("trimBeforeImage")));
    auto* afterItem=qobject_cast<montaz::preview::PreviewItem*>(named(w,QStringLiteral("trimAfterImage")));
    QVERIFY(beforeItem && afterItem);
    QTRY_COMPARE_WITH_TIMEOUT(number(beforeItem->thumbnail()),150,30000);
    QTRY_VERIFY_WITH_TIMEOUT(!afterItem->thumbnail().isNull(),30000);
    const QColor initialBlue=afterItem->thumbnail().pixelColor(afterItem->thumbnail().width()/2,afterItem->thumbnail().height()/2);
    QVERIFY(initialBlue.blue()>160 && initialBlue.red()<90 && initialBlue.green()<90);
    QTest::qWait(150);
    const auto initialShot=w->grabWindow(); QVERIFY(!initialShot.isNull());
    QCOMPARE(numberOnScreen(w,beforeItem,initialShot),150);
    const auto blueOnScreen=screenCenter(w,afterItem,initialShot);
    QVERIFY(blueOnScreen.isValid() && blueOnScreen.blue()>160 && blueOnScreen.red()<90 && blueOnScreen.green()<90);
    QVERIFY(initialShot.save(QDir(dir).filePath(QStringLiteral("k4-przed-krokiem.png"))));
    const auto revision = c->documentRevision();
    QTest::keyClick(w,Qt::Key_Left);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("lastFrame").toLongLong() == 149,30000);
    QCOMPARE(c->documentRevision(),revision);
    QCOMPARE(number(c->trimBeforeImage()),149);
    QVERIFY(c->trimAfterImage().isNull());
    QVERIFY(c->trimState().value("afterLabel").toString().contains(QStringLiteral("Przerwa")));
    QTRY_COMPARE_WITH_TIMEOUT(number(beforeItem->thumbnail()),149,30000);
    QTRY_VERIFY_WITH_TIMEOUT(afterItem->thumbnail().isNull(),30000);
    QTest::qWait(150); const auto gapShot=w->grabWindow(); QVERIFY(!gapShot.isNull());
    QCOMPARE(numberOnScreen(w,beforeItem,gapShot),149);
    const auto blackOnScreen=screenCenter(w,afterItem,gapShot);
    QVERIFY(blackOnScreen.isValid() && blackOnScreen.red()<25 && blackOnScreen.green()<25 && blackOnScreen.blue()<25);
    QVERIFY(gapShot.save(QDir(dir).filePath(QStringLiteral("k4-przed-esc.png"))));
    QTest::keyClick(w,Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),5000);
    QCOMPARE(c->documentRevision(),revision); QVERIFY(c->project().clips == original.clips);
    edge = handle(w,clipId,true); QVERIFY(usable(w,edge));
    QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    const auto k4State = [&](const char *when) {
        const auto *focus = w->activeFocusItem();
        qInfo() << "R29 k4 second Left" << when << "active" << w->isActive()
                << "focus class" << (focus ? focus->metaObject()->className() : "<none>")
                << "focus name" << (focus ? focus->objectName() : QStringLiteral("<none>"))
                << "transportShortcutsEnabled" << w->property("transportShortcutsEnabled")
                << "editingText" << w->property("editingText")
                << "shortcutOverlayOpen" << w->property("shortcutOverlayOpen")
                << "trimNumbersPending" << w->property("trimNumbersPending")
                << "videoLayerMoveActive" << w->property("videoLayerMoveActive")
                << "trimActive" << c->trimActive() << "loading" << c->trimState().value("loading")
                << "lastFrame" << c->trimState().value("lastFrame");
    };
    if (!w->isActive()) w->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000));
    k4State("before");
    QTest::keyClick(w,Qt::Key_Left);
    k4State("after");
    QTRY_COMPARE_WITH_TIMEOUT(c->trimState().value("lastFrame").toLongLong(),qint64(149),30000);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool(),30000);
    const auto cut=c->trimState().value("cutUs").toLongLong();
    auto* play = named(w,QStringLiteral("trimPlayAround")); QVERIFY2(click(w,play),"Brak przycisku odsłuchu cięcia");
    QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    const auto beforeError=listenAround(c,cut-1000000,cut+1000000,true,true);
    QVERIFY2(beforeError.isEmpty(),qPrintable(beforeError));
    QCOMPARE(c->documentRevision(),revision);
    QTest::keyClick(w,Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    QVERIFY(c->documentRevision() > revision); const auto committed = c->documentRevision();
    QVERIFY(c->project().clips != original.clips);
    QVERIFY2(click(w,named(w,QStringLiteral("trimReplayButton"))),"Brak przycisku ponownego odsłuchu po zatwierdzeniu");
    QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    const auto afterError=listenAround(c,cut-1000000,cut+1000000,true,true);
    QVERIFY2(afterError.isEmpty(),qPrintable(afterError)); QCOMPARE(c->documentRevision(),committed);
    const auto undoState = [&](const char *when) {
        const auto *focus = w->activeFocusItem();
        qInfo() << "R29 k4 undo" << when << "active" << w->isActive()
                << "applicationState" << QGuiApplication::applicationState()
                << "focus class" << (focus ? focus->metaObject()->className() : "<none>")
                << "focus name" << (focus ? focus->objectName() : QStringLiteral("<none>"))
                << "keyboardModifiers" << QGuiApplication::keyboardModifiers()
                << "timelineShortcutsEnabled" << w->property("timelineShortcutsEnabled")
                << "editingText" << w->property("editingText")
                << "shortcutOverlayOpen" << w->property("shortcutOverlayOpen")
                << "canUndo" << c->canUndo() << "playing" << c->playing();
    };
    undoState("before activation");
    if (!w->isActive()) w->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(w, 5000));
    undoState("before key");
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    undoState("after key");
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips == original.clips,5000);
    QTest::keyClick(w,Qt::Key_Y,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips != original.clips,5000);
    const auto trimmed=c->project();
    for (const auto& clip : trimmed.clips) if (clip.track==TrackKind::Video && clip.startUs==0) {
        QCOMPARE(clip.outUs,TimeUs(4966666));
        QVERIFY(clip.trimTiming); QCOMPARE(clip.trimTiming->sourceOut.fraction.numerator(),2u);
        QCOMPARE(clip.trimTiming->sourceOut.fraction.denominator(),3u);
        QVERIFY(clip.frameRange); QCOMPARE(clip.frameRange->out.presentationIndex,quint64(148));
    }
    auto* doc=w->findChild<montaz::app::DocumentController*>(); QVERIFY(doc);
    const QString recoveryDir=dir;
    QVERIFY(QDir().mkpath(recoveryDir)); qInfo().noquote() << "K4 zapis i odzyskanie:" << recoveryDir;
    const QString manual=QDir(recoveryDir).filePath(QStringLiteral("k4.montaz"));
    qint64 now=0;
    doc->setRecoveryDirectory(QUrl::fromLocalFile(QDir(recoveryDir).filePath(QStringLiteral("kopie"))));
    doc->setRecoveryClock([&now]{ return now; }); doc->setRecoveryEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(!doc->recoveryBusy(),10000);
    doc->saveFile(QUrl::fromLocalFile(manual));
    QTRY_VERIFY_WITH_TIMEOUT(!doc->busy(),30000); QVERIFY2(doc->error().isEmpty(),qPrintable(doc->error())); QVERIFY(!doc->dirty());
    doc->newDocument(); QTRY_VERIFY_WITH_TIMEOUT(c->project().clips.empty(),5000);
    doc->openFile(QUrl::fromLocalFile(manual));
    QTRY_VERIFY_WITH_TIMEOUT(!doc->busy() && c->project()==trimmed,30000);
    QTRY_VERIFY_WITH_TIMEOUT(!c->checkingSources(),30000); QVERIFY(!doc->dirty());
    c->showFilm(); QVERIFY(c->requestPreview(4933333));
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    QCOMPARE(number(c->previewImage()),149);
    QVERIFY(c->appendSource(id(c,0))); const auto recovered=c->project(); QVERIFY(doc->dirty());
    const auto copy=montaz::storage::Recovery::filePath(QDir(recoveryDir).filePath(QStringLiteral("kopie")),recovered.id);
    now=30000; doc->checkRecovery(); QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(copy) && !doc->recoveryBusy(),10000);
    {
        montaz::app::EditorController restarted; montaz::app::DocumentController restored;
        restored.setRecoveryDirectory(QUrl::fromLocalFile(QDir(recoveryDir).filePath(QStringLiteral("kopie"))));
        restored.setRecoveryClock([&now]{ return now; }); restored.setEditor(&restarted); restored.setRecoveryEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(!restored.recoveryBusy() && !restored.recoveryCandidates().isEmpty(),10000);
        restored.restoreRecovery(QString::fromStdString(recovered.id));
        QTRY_VERIFY_WITH_TIMEOUT(!restored.recoveryBusy() && restarted.project()==recovered,30000);
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.checkingSources(),30000); QVERIFY(restored.dirty());
        restarted.showFilm(); QVERIFY(restarted.requestPreview(4933333));
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.previewLoading() && restarted.frameRevision()==restarted.documentRevision() && restarted.frameGeneration()==restarted.requestGeneration(),30000);
        QCOMPARE(number(restarted.previewImage()),149);
    }
    w->close();
}

void TrimUiTest::numericAndDrag() {
    const QString dir = output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "Granice dowody:" << dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    QVERIFY(QFileInfo::exists(fixture("A.mp4")));
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    QVERIFY(c->appendSource(id(c,0))); const auto original = c->project();
    QString clipId;
    for (const auto& clip : original.clips) if (clip.track == TrackKind::Video) clipId = QString::fromStdString(clip.id);
    QVERIFY(!clipId.isEmpty()); c->showFilm();
    auto* edge = handle(w,clipId,true); QVERIFY(usable(w,edge));
    QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    auto* first = named(w,QStringLiteral("trimFirstFrame")); auto* last = named(w,QStringLiteral("trimLastFrame"));
    QVERIFY(usable(w,first)); QVERIFY(usable(w,last));
    const auto revision = c->documentRevision();
    QVERIFY(click(w,first)); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_3); QTest::keyClick(w,Qt::Key_1);
    QTest::keyClick(w,Qt::Key_Left); QTest::keyClick(w,Qt::Key_Right);
    QCOMPARE(c->documentRevision(),revision); QCOMPARE(c->trimState().value("firstFrame").toLongLong(),qint64(1));
    QVERIFY(click(w,last)); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_1); QTest::keyClick(w,Qt::Key_2); QTest::keyClick(w,Qt::Key_0);
    QVERIFY(click(w,named(w,QStringLiteral("trimSetFrames"))));
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("firstFrame").toLongLong() == 31 && c->trimState().value("lastFrame").toLongLong() == 120,30000);
    QTRY_VERIFY_WITH_TIMEOUT(propertyValues(w,QStringLiteral("1 s"),QStringLiteral("4 s"),QStringLiteral("3 s")),5000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("granice-1-4.png"))));
    QVERIFY(click(w,named(w,QStringLiteral("trimPlayAround"))));
    QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    const auto endError=listenAround(c,3000000,4000000,false,false);
    QVERIFY2(endError.isEmpty(),qPrintable(endError));
    QCOMPARE(c->documentRevision(),revision);
    auto* panel=named(w,QStringLiteral("trimPanel")); QVERIFY(panel); panel->forceActiveFocus();
    QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    int paired = 0;
    for (const auto& clip : c->project().clips) if (clip.track == TrackKind::Video || clip.track == TrackKind::Original) {
        QCOMPARE(clip.startUs,TimeUs(1000000)); QCOMPARE(clip.inUs,TimeUs(1000000)); QCOMPARE(clip.outUs,TimeUs(4000000)); ++paired;
    }
    QCOMPARE(paired,2);
    QTRY_VERIFY_WITH_TIMEOUT(propertyValues(w,QStringLiteral("1 s"),QStringLiteral("4 s"),QStringLiteral("3 s")),5000);
    for (const auto& name : {QStringLiteral("trimPropertyStart"),QStringLiteral("trimPropertyEnd"),QStringLiteral("trimPropertyDuration"),
                             QStringLiteral("trimStartButton"),QStringLiteral("trimEndButton"),QStringLiteral("trimReplayButton")})
        QVERIFY2(insidePanel(w,named(w,name)),qPrintable(QStringLiteral("Element poza panelem: ")+name));
    auto* linkInfo=findItem(w->contentItem(),[](QQuickItem* item) {
        return item->isVisible() && item->property("text").toString().contains(QStringLiteral("Powiązany"),Qt::CaseInsensitive);
    });
    QVERIFY2(insidePanel(w,linkInfo),"Informacja o powiązaniu jest poza panelem");
    QTest::qWait(150);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("granice-po-zatwierdzeniu.png"))));
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips == original.clips,5000);
    edge = handle(w,clipId,true); QVERIFY(usable(w,edge));
    const QPoint from = center(edge); QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from);
    QTest::mouseMove(w,from - QPoint(52,0),100); QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,from-QPoint(52,0));
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive() && c->project().clips != original.clips,30000);
    for (const auto& clip : c->project().clips) if (clip.track == TrackKind::Video || clip.track == TrackKind::Original)
        QVERIFY(qAbs(clip.outUs - TimeUs(4000000)) < 40000);
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips == original.clips,5000);
    w->close();
}

void TrimUiTest::startPlaybackBounds() {
    const QString dir=output(); QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "Poczatek odsłuchu:" << dir;
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c=w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    QVERIFY(c->appendSource(id(c,0))); const auto original=c->project();
    QString clipId; for(const auto& clip:original.clips) if(clip.track==TrackKind::Video) clipId=QString::fromStdString(clip.id);
    auto* edge=handle(w,clipId,false); QVERIFY(usable(w,edge));
    QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    const auto revision=c->documentRevision();
    QVERIFY(click(w,named(w,QStringLiteral("trimPlayAround"))));
    QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    const auto startError=listenAround(c,0,1000000,false,false);
    QVERIFY2(startError.isEmpty(),qPrintable(startError)); QCOMPARE(c->documentRevision(),revision);
    QVERIFY(c->setTrimFrames(QStringLiteral("31"),QStringLiteral("150")));
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("firstFrame").toLongLong()==31,30000);
    QVERIFY(click(w,named(w,QStringLiteral("trimPlayAround"))));
    QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    const auto middleError=listenAround(c,0,2000000,false,false,true);
    QVERIFY2(middleError.isEmpty(),qPrintable(middleError)); QCOMPARE(c->documentRevision(),revision);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("poczatek-31.png"))));
    auto* panel=named(w,QStringLiteral("trimPanel")); QVERIFY(panel);
    qInfo()<<"Enter before activation"<<"window active"<<w->isActive()<<"focus"<<(w->activeFocusItem()?w->activeFocusItem()->objectName():QStringLiteral("<none>"))<<"canUndo"<<c->canUndo()<<"playing"<<c->playing()<<"revision"<<c->documentRevision();
    if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000)); panel->forceActiveFocus();
    qInfo()<<"Enter before key"<<"window active"<<w->isActive()<<"focus"<<(w->activeFocusItem()?w->activeFocusItem()->objectName():QStringLiteral("<none>"));
    QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    const auto committed=c->documentRevision(); QVERIFY(committed>revision);
    QVERIFY(click(w,named(w,QStringLiteral("trimReplayButton"))));
    QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    const auto replayError=listenAround(c,0,2000000,false,false,true);
    QVERIFY2(replayError.isEmpty(),qPrintable(replayError)); QCOMPARE(c->documentRevision(),committed);
    auto state=[&](const char* when) {auto* focus=w->activeFocusItem(); qInfo()<<"Undo diagnostic"<<when<<"window active"<<w->isActive()<<"focus"<<(focus ? focus->objectName() : QStringLiteral("<none>"))<<"canUndo"<<c->canUndo()<<"playing"<<c->playing()<<"revision"<<c->documentRevision();};
    state("before activation"); if(!w->isActive()) w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,5000)); state("before key"); QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier); QTest::qWait(100); state("after");
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips==original.clips,5000);
    w->close();
}

void TrimUiTest::oneFrameHandle() {
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    QVERIFY(c->appendSource(id(c,0))); const auto full = c->project();
    QString clipId;
    for (const auto& clip : full.clips) if (clip.track == TrackKind::Video) clipId = QString::fromStdString(clip.id);
    auto* edge = handle(w,clipId,true); QVERIFY(usable(w,edge));
    QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    QVERIFY(c->setTrimFrames(QStringLiteral("31"),QStringLiteral("31")));
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("frameCount").toLongLong() == 1,30000);
    QVERIFY(c->commitTrim()); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    const auto single = c->project(); const auto revision = c->documentRevision();
    QVERIFY(c->selectClip(clipId));
    QTRY_VERIFY_WITH_TIMEOUT(usable(w,named(w,QStringLiteral("trimEndButton"))),5000);
    QVERIFY(click(w,named(w,QStringLiteral("trimEndButton"))));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    QCOMPARE(c->trimState().value("edge").toInt(),int(EditorController::TrimEnd));
    QTest::keyClick(w,Qt::Key_Left);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && !c->trimState().value("error").toString().isEmpty(),30000);
    QVERIFY(c->trimActive()); QCOMPARE(c->documentRevision(),revision);
    QCOMPARE(c->trimState().value("frameCount").toLongLong(),qint64(1));
    QVERIFY(c->project().clips == single.clips);
    QTest::keyClick(w,Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("frameCount").toLongLong()==2,30000);
    QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    QVERIFY(c->project().clips != single.clips);
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips == single.clips,5000);
    QVERIFY(c->selectClip(clipId));
    QTRY_VERIFY_WITH_TIMEOUT(usable(w,named(w,QStringLiteral("trimStartButton"))),5000);
    QVERIFY(click(w,named(w,QStringLiteral("trimStartButton"))));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    QCOMPARE(c->trimState().value("edge").toInt(),int(EditorController::TrimStart));
    QTest::keyClick(w,Qt::Key_Left);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("frameCount").toLongLong()==2,30000);
    QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),30000);
    QVERIFY(c->project().clips != single.clips);
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips == single.clips,5000);
    w->close();
}

void TrimUiTest::silentAndVfr_data() {
    QTest::addColumn<QString>("file");
    QTest::newRow("silent") << QStringLiteral("silent.mp4");
    QTest::newRow("vfr") << QStringLiteral("t17-numbered-vfr.mp4");
}

void TrimUiTest::silentAndVfr() {
    QFETCH(QString,file);
    const QString path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(file); QVERIFY(QFileInfo::exists(path));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(path)}); QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);
    QCOMPARE(c->sourceModel()->rowCount(),1); QVERIFY(c->appendSource(id(c,0)));
    const auto original = c->project(); QString clipId;
    for (const auto& clip : original.clips) if (clip.track == TrackKind::Video) clipId = QString::fromStdString(clip.id);
    if (file == QStringLiteral("silent.mp4"))
        for (const auto& clip : original.clips) QVERIFY(clip.track != TrackKind::Original);
    auto* edge = handle(w,clipId,false); QVERIFY(usable(w,edge));
    QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(edge));
    QTRY_VERIFY_WITH_TIMEOUT(c->trimActive() && !c->trimState().value("loading").toBool(),30000);
    QCOMPARE(c->trimState().value("edge").toInt(),int(EditorController::TrimStart));
    const auto first = c->trimState().value("firstFrame").toLongLong();
    QTest::keyClick(w,Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("firstFrame").toLongLong() == first+1,30000);
    for (int i=0;i<5;++i) QTest::keyClick(w,Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(!c->trimState().value("loading").toBool() && c->trimState().value("firstFrame").toLongLong() == first+6,30000);
    if (file.contains(QStringLiteral("vfr"))) QCOMPARE(number(c->trimAfterImage()),int(first+6));
    QTest::keyClick(w,Qt::Key_Escape); QTRY_VERIFY_WITH_TIMEOUT(!c->trimActive(),5000);
    QVERIFY(c->project().clips == original.clips); w->close();
}

QTEST_MAIN(TrimUiTest)
#include "tst_trim_ui.moc"
