#include "audio/AudioReader.h"
#include "core/Append.h"
#include "export/RenderJob.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QCryptographicHash>
#include <filesystem>
#include "app/EditorController.h"
#include "cache/CacheStore.h"
#include "preview/SourceResolver.h"
#include <QFile>
#include "app/DocumentController.h"
#include "storage/Recovery.h"
#include "core/Project.h"
#include "preview/PreviewItem.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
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

#include "ExportTestSupport.h"

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;
namespace preview = montaz::preview;

namespace {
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
    return QDir(QString::fromUtf8(GPU_STAGE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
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

class GpuStageTest : public QObject {
    Q_OBJECT
private slots:
    void k1Proxy_data();
    void k1Proxy();
    void k3Proxy();
    void k4Proxy();
};

void GpuStageTest::k1Proxy_data() {
    QTest::addColumn<QString>("fixtureName");
    QTest::newRow("B-CFR") << QStringLiteral("t17-numbered-30.mp4");
    QTest::newRow("B-VFR") << QStringLiteral("t17-numbered-vfr.mp4");
}

void GpuStageTest::k1Proxy() {
    QFETCH(QString, fixtureName);
    const QString dir = output(); QVERIFY(QDir().mkpath(dir));
    const QString source = QDir(dir).filePath(QStringLiteral("source.mp4"));
    QVERIFY(QFile::copy(fixture(fixtureName.toLatin1().constData()), source));
    auto digest=[](const QImage &image) {
        const auto canonical=image.convertToFormat(QImage::Format_RGB32);
        return QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char *>(canonical.constBits()), canonical.sizeInBytes()), QCryptographicHash::Sha256);
    };
    struct Ref { qint64 pts; qint64 time; QByteArray hash; };
    std::vector<Ref> refs;
    montaz::media::VideoReader reader;
    const auto opened=reader.open(std::filesystem::path(source.toStdWString()));
    QVERIFY2(bool(opened),opened.error.c_str());
    for (;;) {
        const auto read=reader.next();
        if (read.status==montaz::media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(read.status==montaz::media::VideoReadStatus::Frame && read.frame && read.frame->image && read.frame->pts && read.frame->presentationUs,read.error.c_str());
        const auto frame=montaz::render::renderCpuFrame(*read.frame,640,360);
        const QImage image(frame.pixels.data(),frame.width,frame.height,frame.stride,QImage::Format_RGB32);
        QVERIFY(number(image)>0);
        refs.push_back({*read.frame->pts,*read.frame->presentationUs,digest(image)});
    }
    QCOMPARE(refs.size(),std::size_t(150));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto *w=qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000));
    auto *c=w->findChild<EditorController *>(); QVERIFY(c);
    montaz::cache::CacheStore::Options options; options.directory=QDir(dir).filePath(QStringLiteral("cache")); options.limitBytes=500000000;
    c->timelineMedia()->configureDiskCache(options,false);
    c->importUrls({QUrl::fromLocalFile(source)});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    QVERIFY(c->openSource(id(c,0)));
    QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(),int(preview::ProxyState::Missing),30000);
    c->createProxy();
    QTRY_VERIFY_WITH_TIMEOUT(c->proxyState()==int(preview::ProxyState::Ready) || c->proxyState()==int(preview::ProxyState::Failed),180000);
    QVERIFY2(c->proxyState()==int(preview::ProxyState::Ready),qPrintable(c->proxyError()));
    c->useProxy(); QVERIFY(c->play());
    QTRY_VERIFY_WITH_TIMEOUT(c->previewUsesProxy() && c->sourceFrameIndex()>=5,30000);
    c->togglePlayback(); QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);
    auto ready=[&](int i) {
        QElapsedTimer timer; timer.start();
        while ((c->previewLoading() || c->sourceFrameIndex()!=i || c->frameGeneration()!=c->requestGeneration()) && timer.elapsed()<30000) QTest::qWait(5);
        const auto &r=refs.at(std::size_t(i));
        return !c->previewLoading() && c->sourceFrameIndex()==i && c->frameGeneration()==c->requestGeneration()
            && c->sourcePts().isValid() && c->sourcePts().toLongLong()==r.pts && c->sourceTimeUs().isValid()
            && c->sourceTimeUs().toLongLong()==r.time && digest(c->previewImage())==r.hash;
    };
    QVERIFY(c->requestSourceFrame(59)); QVERIFY(ready(59));
    auto *focus=named(w,QStringLiteral("stepForwardButton")); QVERIFY(focus); focus->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(),5000);
    auto step=[&](int direction,int target) { QTest::keyClick(w,direction>0?Qt::Key_Right:Qt::Key_Left); return ready(target); };
    QVERIFY(step(1,60)); QVERIFY(step(-1,59));
    for (int i=1;i<=20;++i) QVERIFY(step(1,59+i));
    for (int i=1;i<=20;++i) QVERIFY(step(-1,79-i));
    QVERIFY(c->requestSourceFrame(0)); QVERIFY(ready(0)); QVERIFY(step(-1,0));
    QVERIFY(c->requestSourceFrame(149)); QVERIFY(ready(149)); QVERIFY(step(1,149));
    w->close();
}

void GpuStageTest::k3Proxy() {
    try {
        const QString dir=output(); QVERIFY(QDir().mkpath(dir));
        qInfo().noquote() << "K3 dowody:" << dir;
        const QString sourceFile=QDir(dir).filePath(QStringLiteral("source.mp4"));
        QVERIFY(QFile::copy(fixture("t17-numbered-30.mp4"),sourceFile));
        QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(),1);
        auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
        w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000));
        auto* c=w->findChild<EditorController*>(); QVERIFY(c);
        montaz::cache::CacheStore::Options options;
        options.directory=QDir(dir).filePath(QStringLiteral("cache")); options.limitBytes=500000000;
        c->timelineMedia()->configureDiskCache(options,false);
        c->importUrls({QUrl::fromLocalFile(sourceFile)});
        QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
        QVERIFY(c->openSource(id(c,0)));
        QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(),int(preview::ProxyState::Missing),30000);
        c->createProxy();
        QTRY_VERIFY_WITH_TIMEOUT(c->proxyState()==int(preview::ProxyState::Ready) || c->proxyState()==int(preview::ProxyState::Failed),180000);
        QVERIFY2(c->proxyState()==int(preview::ProxyState::Ready),qPrintable(c->proxyError()));
        c->useProxy(); QVERIFY(c->play());
        QTRY_VERIFY_WITH_TIMEOUT(c->previewUsesProxy() && c->sourceFrameIndex()>=5,30000);
        c->togglePlayback(); QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);
        auto* doc=w->findChild<montaz::app::DocumentController*>(); QVERIFY(doc);
        struct Case { int first, last, samples; const char* name; };
        for (const auto& test : {Case{31,90,96000,"io-31-90"}, Case{31,31,1600,"io-31-31"}, Case{149,150,3200,"io-149-150"}}) {
            c->clearSourceRange();
            QVERIFY(c->requestSourceFrame(test.first-1));
            QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex()==test.first-1 && c->frameGeneration()==c->requestGeneration() && c->canMarkSourceFrame(),30000);
            QCOMPARE(number(c->previewImage()),test.first); QVERIFY(!c->previewUsesProxy()); QVERIFY(c->markSourceIn());
            QVERIFY(c->requestSourceFrame(test.last-1));
            QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex()==test.last-1 && c->frameGeneration()==c->requestGeneration() && c->canMarkSourceFrame(),30000);
            QCOMPARE(number(c->previewImage()),test.last); QVERIFY(!c->previewUsesProxy()); QVERIFY(c->markSourceOut());
            QTRY_VERIFY_WITH_TIMEOUT(c->sourceRange().value(QStringLiteral("valid")).toBool(),30000);
            QVERIFY(c->appendSourceRange());
            auto project=c->exportSnapshot(); project.profile.width=640; project.profile.height=360;
            const int frames=test.last-test.first+1;
            const QString base=QDir(dir).filePath(QString::fromLatin1(test.name));
            const QString target=base+QStringLiteral(".mp4");
            montaz::exporting::RenderSettings settings;
            settings.mode=montaz::exporting::RenderMode::FullCpu;
            settings.encoder.preference=montaz::exporting::EncoderPreference::Cpu;
            bool verified=false;
            const auto result=montaz::exporting::RenderJob(project,settings).run(path(target),[&](const auto& partial,const auto& r) {
                need(r.videoFrames==frames && r.audioSamples==test.samples,
                    QStringLiteral("B??dne liczniki K3 %1: klatki %2/%3, pr?bki %4/%5, FPS %6/%7")
                    .arg(QString::fromLatin1(test.name)).arg(r.videoFrames).arg(frames).arg(r.audioSamples).arg(test.samples)
                    .arg(project.profile.fpsNum).arg(project.profile.fpsDen));
                inspect(partial,frames,test.samples,test.first,false,false,nullptr,30,1);
                verified=true; return true;
            });
            QVERIFY(verified); QCOMPARE(result.videoFrames,qint64(frames)); QCOMPARE(result.audioSamples,qint64(test.samples));
            QByteArray report;
            inspect(path(target),frames,test.samples,test.first,false,false,&report,30,1);
            save(base+QStringLiteral("-odczyt.csv"),report);
            independent(target,base,frames,test.samples);
            doc->newDocument();
            if (doc->dirty()) doc->resolveUnsaved(montaz::app::DocumentController::Discard);
            QTRY_VERIFY_WITH_TIMEOUT(c->project().clips.empty(),5000);
            // Po nowym dokumencie ponownie otw?rz to samo ?r?d?o z gotow? kopi?.
            if (test.last!=150) {
                c->importUrls({QUrl::fromLocalFile(sourceFile)});
                QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
                QVERIFY(c->openSource(id(c,0)));
                QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(),int(preview::ProxyState::Ready),30000);
                c->useProxy(); QVERIFY(c->play());
                QTRY_VERIFY_WITH_TIMEOUT(c->previewUsesProxy() && c->sourceFrameIndex()>=5,30000);
                c->togglePlayback(); QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);
            }
        }
        w->close();
    } catch (const std::exception& e) { QFAIL(e.what()); }
}

void GpuStageTest::k4Proxy() {
    const QString dir = QDir(QString::fromUtf8(GPU_STAGE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "K4 dowody:" << dir;
    QVERIFY(QFileInfo::exists(fixture("t17-numbered-30.mp4")));
    QVERIFY(QFileInfo::exists(fixture("B.mp4")));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto* w = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000));
    w->requestActivate(); QTest::qWait(150);
    auto* c = w->findChild<EditorController*>(); QVERIFY(c);
    const QString source = QDir(dir).filePath(QStringLiteral("source.mp4"));
    QVERIFY(QFile::copy(fixture("t17-numbered-30.mp4"), source));
    montaz::cache::CacheStore::Options options;
    options.directory = QDir(dir).filePath(QStringLiteral("cache"));
    options.limitBytes = 500000000;
    c->timelineMedia()->configureDiskCache(options, false);
    c->importUrls({QUrl::fromLocalFile(source), QUrl::fromLocalFile(fixture("B.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),2);
    const QString proxySourceId=id(c,0); QVERIFY(!proxySourceId.isEmpty());
    QVERIFY(c->openSource(proxySourceId));
    QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(), int(preview::ProxyState::Missing), 30000);
    c->createProxy();
    QTRY_VERIFY_WITH_TIMEOUT(c->proxyState() == int(preview::ProxyState::Ready) || c->proxyState() == int(preview::ProxyState::Failed), 180000);
    QVERIFY2(c->proxyState() == int(preview::ProxyState::Ready), qPrintable(c->proxyError()));
    const auto proxyFiles=QDir(options.directory).entryInfoList({QStringLiteral("*.mp4")}, QDir::Files);
    QCOMPARE(proxyFiles.size(),1); const QString proxyPath=proxyFiles.front().absoluteFilePath();
    QVERIFY(QFileInfo::exists(proxyPath)); qInfo() << "K4 proxy zapisano:" << proxyPath;
    c->useProxy();
    QVERIFY(c->play());
    QTRY_VERIFY_WITH_TIMEOUT(c->previewUsesProxy() && c->sourceFrameIndex() >= 5, 30000);
    c->togglePlayback();
    QTRY_VERIFY_WITH_TIMEOUT(!c->playing(), 10000);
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
    QTest::keyClick(w,Qt::Key_Left);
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
    QTest::keyClick(w,Qt::Key_Z,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips == original.clips,5000);
    QTest::keyClick(w,Qt::Key_Y,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(c->project().clips != original.clips,5000);
    const auto trimmed=c->project();
    const auto originalSource=std::find_if(trimmed.sources.begin(),trimmed.sources.end(),[&](const auto& item){return QString::fromStdString(item.id)==proxySourceId;});
    QVERIFY(originalSource!=trimmed.sources.end());
    const auto originalPath=originalSource->path;
    const auto originalKey=montaz::cache::CacheStore::makeKey(originalPath,"proxy",1,"h264-sdr-720p-gop12");
    QVERIFY(!originalKey.isEmpty());
    qInfo().noquote() << "K4 PRZED path:" << QString::fromStdWString(originalPath.native()) << "key:" << originalKey;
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
    QVERIFY2(QFileInfo::exists(proxyPath), qPrintable(QStringLiteral("Brak pliku kopii po ponownym otwarciu: ")+proxyPath));
    const auto reopenedProject=c->project();
    const auto reopenedSource=std::find_if(reopenedProject.sources.begin(),reopenedProject.sources.end(),[&](const auto& item){return QString::fromStdString(item.id)==proxySourceId;});
    QVERIFY(reopenedSource!=reopenedProject.sources.end());
    const auto reopenedPath=reopenedSource->path;
    const auto reopenedKey=montaz::cache::CacheStore::makeKey(reopenedPath,"proxy",1,"h264-sdr-720p-gop12");
    qInfo().noquote() << "K4 PO path:" << QString::fromStdWString(reopenedPath.native()) << "key:" << reopenedKey;
    qInfo() << "K4 proxy po otwarciu istnieje:" << proxyPath << "sourceId" << proxySourceId;
    QCOMPARE(reopenedKey,originalKey);
    QVERIFY(c->openSource(proxySourceId));
    QTRY_COMPARE_WITH_TIMEOUT(c->proxyState(),int(preview::ProxyState::Ready),30000);
    c->useProxy(); QVERIFY(c->play());
    QTRY_VERIFY_WITH_TIMEOUT(c->previewUsesProxy() && c->sourceFrameIndex()>=5,30000);
    c->togglePlayback(); QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);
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
        restarted.timelineMedia()->configureDiskCache(options,false);
        QVERIFY2(QFileInfo::exists(proxyPath),qPrintable(QStringLiteral("Brak kopii po odzyskaniu: ")+proxyPath));
        QVERIFY(restarted.openSource(proxySourceId));
        QTRY_COMPARE_WITH_TIMEOUT(restarted.proxyState(),int(preview::ProxyState::Ready),30000);
        restarted.useProxy(); QVERIFY(restarted.play());
        QTRY_VERIFY_WITH_TIMEOUT(restarted.previewUsesProxy() && restarted.sourceFrameIndex()>=5,30000);
        restarted.togglePlayback(); QTRY_VERIFY_WITH_TIMEOUT(!restarted.playing(),10000);
        qInfo() << "K4 po odzyskaniu: gotowa i uzyta kopia" << proxyPath;
        restarted.showFilm(); QVERIFY(restarted.requestPreview(4933333));
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.previewLoading() && restarted.frameRevision()==restarted.documentRevision() && restarted.frameGeneration()==restarted.requestGeneration(),30000);
        QCOMPARE(number(restarted.previewImage()),149);
    }
    w->close();
}


QTEST_MAIN(GpuStageTest)
#include "tst_gpu_stage.moc"
