#include "app/EditorController.h"
#include "audio/AudioMixer.h"
#include "core/Append.h"
#include "media/Probe.h"
#include "preview/PlaybackClock.h"
#include "preview/PreviewItem.h"

extern "C" {
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
}

#include <QAudioDevice>
#include <QDir>
#include <QElapsedTimer>
#include <QMediaDevices>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTest>
#include <QUuid>

#include <chrono>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

using namespace montaz;
using namespace std::chrono_literals;

namespace {
QString fixture(const char *name)
{
    return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name));
}

bool importAB(app::EditorController *controller)
{
    controller->importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(fixture("B.mp4"))});
    QElapsedTimer timer; timer.start();
    while (controller->importing() && timer.elapsed() < 30000) QTest::qWait(10);
    auto *model = controller->sourceModel();
    if (controller->importing() || model->rowCount() != 2) return false;
    for (int i = 0; i < 2; ++i) {
        const auto index = model->index(i, 0);
        if (model->data(index, app::SourceModel::StatusRole).toInt() != int(app::SourceModel::Ready)
            || !controller->appendSource(model->data(index, app::SourceModel::SourceIdRole).toString())) return false;
    }
    return controller->timelineDurationUs() == 10000000;
}

bool colour(const QImage &image, bool blue)
{
    if (image.isNull()) return false;
    const QColor c = image.pixelColor(image.width() / 2, image.height() / 2);
    return blue ? c.blue() > 180 && c.red() < 65 && c.green() < 65
                : c.red() > 180 && c.blue() < 65 && c.green() < 65;
}

// Analiza dotyczy dokładnie ostatniego zapisu zaakceptowanego przez QAudioSink,
// a nie zegara wysyłania ani nagrania urządzenia.
double amplitude(const preview::AudioOutputDiagnostics &d, double hz)
{
    const auto &f = d.deviceFormat;
    const int frameBytes = f.bytesPerFrame();
    const int sampleBytes = f.bytesPerSample();
    if (frameBytes <= 0 || sampleBytes <= 0 || f.sampleRate() <= 0) return 0;
    const qsizetype count = d.lastAcceptedPcm.size() / frameBytes;
    if (count < f.sampleRate() / 100) return 0;
    double re = 0, im = 0;
    for (qsizetype i = 0; i < count; ++i) {
        const float value = f.normalizedSampleValue(d.lastAcceptedPcm.constData() + i * frameBytes);
        const double phase = 2 * std::numbers::pi * hz * double(i) / f.sampleRate();
        re += double(value) * std::cos(phase);
        im -= double(value) * std::sin(phase);
    }
    return 2 * std::hypot(re, im) / double(count);
}

struct ContinuousPcm {
    QByteArray data;
    qint64 first = -1;
    qint64 next = -1;
    quint64 generation = 0;
    QAudioFormat format;
    void add(const preview::AudioOutputDiagnostics &d)
    {
        const int frameBytes=d.deviceFormat.bytesPerFrame();
        if (frameBytes<=0 || d.lastAcceptedPcm.isEmpty() || d.lastAcceptedPcm.size()%frameBytes!=0) return;
        const qint64 position=d.lastAcceptedFirstDeviceFrame;
        if (generation!=d.generation || position!=next || format!=d.deviceFormat) {
            data.clear(); first=position; next=position; generation=d.generation; format=d.deviceFormat;
        }
        data.append(d.lastAcceptedPcm); next=position+d.lastAcceptedPcm.size()/frameBytes;
    }
    bool enough() const { return format.isValid() && data.size()/format.bytesPerFrame()>=format.sampleRate()/100; }
    preview::AudioOutputDiagnostics snapshot(const preview::AudioOutputDiagnostics &source) const
    {
        auto copy=source; copy.deviceFormat=format; copy.lastAcceptedPcm=data; copy.lastAcceptedFirstDeviceFrame=first; return copy;
    }
};
}

class ClockTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(QRegularExpression(QStringLiteral("Failed to initialize COM library.*"))); }
    void clockBoundaries();
    void unavailablePlayback();
    void realBoundary();
    void realGap();
    void fullPlayback();
    void realRepeatedEndpoints();
    void defaultDeviceChanged();
private:
    void devicePlayback(bool full);
};

void ClockTest::defaultDeviceChanged()
{
    if (QMediaDevices::defaultAudioOutput().isNull()) {
        if (qEnvironmentVariableIntValue("MONTAZ_CTEST_ALLOW_NO_AUDIO") == 1) QSKIP("Brak wyjscia audio");
        QFAIL("Brak rzeczywistego wyjscia audio");
    }
    const QString output = QDir(QString::fromUtf8(CLOCK_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<app::EditorController *>(); QVERIFY(controller);
    QVERIFY(importAB(controller)); QVERIFY(controller->requestPreview(1000000));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(1000000), 15000);
    QVERIFY(controller->play());
    QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().state == preview::AudioOutputState::Playing && controller->audioDiagnostics().playedDeviceFrames > 0, 10000);
    const auto before = controller->audioDiagnostics();
    controller->setDefaultDeviceChangedForTesting(true);
    QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().state, preview::AudioOutputState::DeviceLost, 10000);
    const auto lost = controller->audioDiagnostics();
    QCOMPARE(lost.failure, preview::AudioOutputFailure::DefaultDeviceChanged);
    QVERIFY(lost.positionUs >= before.positionUs);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->audioNotice().trimmed().isEmpty(), 5000);
    const QString lossNotice = controller->audioNotice();
    auto *notice = window->findChild<QQuickItem *>(QStringLiteral("audioNotice")); QVERIFY(notice);
    QTRY_VERIFY_WITH_TIMEOUT(notice->isVisible() && notice->property("text").toString() == controller->audioNotice(), 5000);
    QVERIFY(!notice->property("truncated").toBool());
    QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("device-changed.png"))));
    QTRY_VERIFY_WITH_TIMEOUT(controller->cursorTimeUs() > lost.positionUs + 100000, 10000);
    const auto fallback = controller->cursorTimeUs();
    controller->pause(); controller->setDefaultDeviceChangedForTesting(false);
    QVERIFY(controller->play());
    QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().state == preview::AudioOutputState::Playing && controller->audioDiagnostics().playedDeviceFrames > 0, 10000);
    const auto resumed = controller->audioDiagnostics();
    QVERIFY(resumed.generation > lost.generation); QVERIFY(resumed.deviceGeneration > 0);
    QVERIFY(resumed.positionUs >= lost.positionUs);
    qInfo() << "Zmiana urzadzenia: przed" << before.positionUs << "utrata" << lost.positionUs << "fallback" << fallback
            << "wznowienie" << resumed.positionUs << "generacje" << lost.generation << resumed.generation
            << "komunikat" << lossNotice << "dowody" << output;
    controller->pause(); window->close(); controller->shutdown();
}

void ClockTest::realRepeatedEndpoints()
{
    QVERIFY2(!QMediaDevices::defaultAudioOutput().isNull(),"Brak rzeczywistego wyjścia audio");
    app::EditorController controller; QVERIFY(importAB(&controller));
    const auto project=std::make_shared<const core::Project>(controller.project());
    audio::AudioMixer reference(*project);
    preview::AudioOutput output;
    for (int repeat=0;repeat<3;++repeat) for (const qint64 endUs : {qint64(12000),qint64(997000),qint64(999000),qint64(1001000),qint64(1003000),qint64(2000000)}) {
        output.startRange(project,controller.documentRevision(),{0,{}},{endUs,{}});
        QElapsedTimer timer; timer.start(); preview::AudioOutputDiagnostics d; bool finished=false;
        const auto report=[](const preview::AudioOutputDiagnostics& x) {
            qInfo()<<"sink/failure"<<int(x.failure)<<int(x.sink.state)<<int(x.sink.error)
                   <<"free/capacity"<<x.sink.freeBytes<<x.sink.bufferSizeBytes
                   <<"write requested/accepted"<<x.sink.requestedWriteBytes<<x.sink.acceptedWriteBytes
                   <<"padding write/frames"<<x.sink.paddingWrite<<x.sink.submittedPaddingFrames
                   <<"submitted/played"<<x.submittedDeviceFrames<<x.playedDeviceFrames<<"notice"<<x.notice;
        };
        while(timer.elapsed()<10000) {
            d=output.diagnostics();
            if (d.state==preview::AudioOutputState::Finished) { finished=true; break; }
            if (d.state==preview::AudioOutputState::DeviceLost || d.state==preview::AudioOutputState::OutputError
                || d.state==preview::AudioOutputState::DecodeError || d.state==preview::AudioOutputState::NoDevice) report(d);
            QVERIFY2(d.state!=preview::AudioOutputState::DeviceLost && d.state!=preview::AudioOutputState::OutputError
                     && d.state!=preview::AudioOutputState::DecodeError && d.state!=preview::AudioOutputState::NoDevice,qPrintable(d.notice));
            QTest::qWait(2);
        }
        qInfo()<<"endpoint"<<repeat<<endUs<<"wall_ms"<<timer.elapsed()<<"state"<<int(d.state)
               <<"rate"<<d.deviceFormat.sampleRate()<<"generation"<<d.generation
               <<"sent"<<d.submittedDeviceFrames<<"played"<<d.playedDeviceFrames
               <<"queued"<<d.queuedDeviceFrames<<"sink"<<d.sinkBufferedDeviceFrames
               <<"last"<<d.lastAcceptedFirstDeviceFrame<<"bytes"<<d.lastAcceptedPcm.size()<<"notice"<<d.notice;
        report(d);
        QVERIFY2(finished,"Brak stanu Finished przed limitem czasu");
        const auto fmt=d.deviceFormat; QVERIFY(fmt.isValid()); QVERIFY(fmt.channelCount()>=2);
        const qint64 mixFrames=(endUs*48000+999999)/1000000;
        const qint64 expected=(mixFrames*fmt.sampleRate()+47999)/48000;
        QCOMPARE(d.submittedDeviceFrames,expected); QCOMPARE(d.playedDeviceFrames,expected);
        QCOMPARE(d.queuedDeviceFrames,qint64(0)); QCOMPARE(d.sinkBufferedDeviceFrames,qint64(0));
        QCOMPARE(d.positionUs,endUs);
        const int frameBytes=fmt.bytesPerFrame(); QVERIFY(frameBytes>0 && d.lastAcceptedPcm.size()%frameBytes==0);
        const qint64 lastFrames=d.lastAcceptedPcm.size()/frameBytes; QVERIFY(lastFrames>0);
        QCOMPARE(d.lastAcceptedFirstDeviceFrame+lastFrames,expected);
        const auto expectedAudio=reference.read(0,static_cast<int>(mixFrames)); QVERIFY2(bool(expectedAudio),expectedAudio.error.c_str());
        QCOMPARE(fmt.channelCount(),2);
        std::vector<float> padded=expectedAudio.samples; padded.resize(padded.size()+2048,0.0f);
        AVChannelLayout stereo=AV_CHANNEL_LAYOUT_STEREO; SwrContext* raw=nullptr;
        const int setup=swr_alloc_set_opts2(&raw,&stereo,AV_SAMPLE_FMT_FLT,fmt.sampleRate(),&stereo,AV_SAMPLE_FMT_FLT,48000,0,nullptr);
        QVERIFY(setup>=0 && raw); std::unique_ptr<SwrContext,void(*)(SwrContext*)> converter(raw,[](SwrContext* p){swr_free(&p);});
        QVERIFY(swr_init(converter.get())>=0);
        const int capacity=static_cast<int>((mixFrames+1024)*fmt.sampleRate()/48000+1024);
        std::vector<float> converted(static_cast<std::size_t>(capacity)*2);
        auto* out=reinterpret_cast<std::uint8_t*>(converted.data());
        const auto* in=reinterpret_cast<const std::uint8_t*>(padded.data());
        const int produced=swr_convert(converter.get(),&out,capacity,&in,static_cast<int>(mixFrames+1024));
        QVERIFY(produced>=expected);
        for(int channel=0;channel<2;++channel) {
            double peak=0,maxError=0;
            for(qint64 i=0;i<lastFrames;++i) {
                const auto actual=fmt.normalizedSampleValue(d.lastAcceptedPcm.constData()+i*frameBytes+channel*fmt.bytesPerSample());
                const auto expectedSample=converted[static_cast<std::size_t>(d.lastAcceptedFirstDeviceFrame+i)*2+channel];
                peak=std::max(peak,double(std::abs(actual))); maxError=std::max(maxError,double(std::abs(actual-expectedSample)));
            }
            qInfo()<<"koncowy PCM kanal"<<channel<<"peak"<<peak<<"maks blad niezaleznego swresample"<<maxError;
            QVERIFY2(peak>0.001,"Ostatni blok programu nie zawiera oczekiwanego tonu A");
            QVERIFY2(maxError<0.0002,"Ostatni blok nie zgadza się z niezależnym przeliczeniem PCM");
        }
    }
}

void ClockTest::clockBoundaries()
{
    const preview::PlaybackClock::TimePoint zero{};
    const preview::PlaybackClock clock(core::Rate(30, 1), 10000000, 0, zero);
    const auto before = clock.positionAt(zero + 4999999us);
    QCOMPARE(before.frameIndex, qint64(149));
    QVERIFY(!before.atEnd);
    const auto cut = clock.positionAt(zero + 5s);
    QCOMPARE(cut.frameIndex, qint64(150));
    QCOMPARE(cut.frameTimeUs, qint64(5000000));
    const auto last = clock.positionAt(zero + 9966666us);
    QCOMPARE(last.frameIndex, qint64(299));
    QVERIFY(!last.atEnd);
    QVERIFY(!clock.positionAt(zero + 9999999us).atEnd);
    const auto end = clock.positionAt(zero + 10s);
    QVERIFY(end.atEnd);
    QCOMPARE(end.frameTimeUs, qint64(9966666));
    const preview::PlaybackClock resumed(core::Rate(30, 1), 10000000, 6000000, zero);
    QCOMPARE(resumed.positionAt(zero + 1s).frameTimeUs, qint64(7000000));
}

void ClockTest::unavailablePlayback()
{
    app::EditorController controller;
    QVERIFY2(importAB(&controller), "Nie udało się dodać wzorców A i B");
    controller.setAudioDeviceUnavailableForTesting(true);
    QVERIFY(controller.requestPreview(4700000));
    QTRY_COMPARE_WITH_TIMEOUT(controller.frameTimeUs(), qint64(4700000), 15000);
    QVERIFY(controller.play());
    QTRY_COMPARE_WITH_TIMEOUT(controller.audioDiagnostics().state, preview::AudioOutputState::NoDevice, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.audioNotice().trimmed().isEmpty(),5000);
    const auto unavailable=controller.audioDiagnostics();
    QCOMPARE(unavailable.submittedDeviceFrames,qint64(0)); QCOMPARE(unavailable.playedDeviceFrames,qint64(0));
    QCOMPARE(unavailable.queuedDeviceFrames,qint64(0)); QCOMPARE(unavailable.sinkBufferedDeviceFrames,qint64(0));
    QTRY_VERIFY_WITH_TIMEOUT(controller.frameTimeUs()>=5100000,15000);
    QVERIFY(colour(controller.previewImage(), true));
    controller.pause();
    QVERIFY(!controller.playing());
    const auto paused=controller.frameTimeUs();
    QTest::qWait(100);
    QCOMPARE(controller.frameTimeUs(), paused);
    qInfo().noquote() << "NoDevice: faktyczny play 4,7->" << paused << "us, dostarczone 0, komunikat:" << unavailable.notice;
    controller.shutdown();
}

void ClockTest::realBoundary() { devicePlayback(false); }
void ClockTest::fullPlayback() { devicePlayback(true); }

void ClockTest::realGap()
{
    const auto a=media::probe(std::filesystem::path(fixture("A.mp4").toStdWString()));
    const auto b=media::probe(std::filesystem::path(fixture("B.mp4").toStdWString()));
    QVERIFY2(bool(a),a.error.c_str()); QVERIFY2(bool(b),b.error.c_str());
    core::Project project; project.sources={a.source,b.source};
    const auto first=core::appendSource(project,a.source.id); QVERIFY2(first.ok(),first.error.c_str());
    const auto second=core::appendSource(*first.project,b.source.id); QVERIFY2(second.ok(),second.error.c_str());
    project=*second.project;
    for (auto &clip:project.clips) if (clip.sourceId==b.source.id) clip.startUs+=500000;
    preview::AudioOutput output;
    output.start(std::make_shared<const core::Project>(project),1,4700000,5800000);
    if (QMediaDevices::defaultAudioOutput().isNull()) {
        QVERIFY2(qEnvironmentVariableIntValue("MONTAZ_CTEST_ALLOW_NO_AUDIO")==1,"Brak rzeczywistego wyjscia audio");
        QTRY_COMPARE_WITH_TIMEOUT(output.diagnostics().state,preview::AudioOutputState::NoDevice,10000);
        QTRY_VERIFY_WITH_TIMEOUT(output.diagnostics().positionUs>4800000,5000);
        QCOMPARE(output.diagnostics().submittedDeviceFrames,qint64(0));
        qWarning() << "Brak HW: potwierdzono fallback NoDevice, PCM luki nie mogl byc zmierzony";
        output.shutdown(); return;
    }
    QElapsedTimer timer; timer.start(); qint64 last=-1; bool silence=false;
    ContinuousPcm pa,pb; std::optional<preview::AudioOutputDiagnostics> sampleA,sampleB;
    while (timer.elapsed()<8000) {
        QTest::qWait(3); const auto d=output.diagnostics();
        if (d.deviceFormat.isValid() && d.lastAcceptedFirstDeviceFrame!=last && !d.lastAcceptedPcm.isEmpty()) {
            last=d.lastAcceptedFirstDeviceFrame;
            const auto sent=d.startUs+last*1000000/d.deviceFormat.sampleRate();
            if (!sampleA && sent<4900000) { pa.add(d); if (pa.enough()) sampleA=pa.snapshot(d); }
            if (!sampleB && sent>5550000 && sent<5750000) { pb.add(d); if (pb.enough()) sampleB=pb.snapshot(d); }
            if (sent>5100000 && sent<5300000) {
                const int bytes=d.deviceFormat.bytesPerSample();
                if (bytes>0 && d.lastAcceptedPcm.size()%bytes==0) {
                    double peak=0;
                    for (qsizetype i=0;i<d.lastAcceptedPcm.size();i+=bytes)
                        peak=std::max(peak,std::abs(double(d.deviceFormat.normalizedSampleValue(d.lastAcceptedPcm.constData()+i))));
                    qInfo("Luka PCM przy %lld us, bajty=%lld szczyt=%.9g",static_cast<long long>(sent),static_cast<long long>(d.lastAcceptedPcm.size()),peak);
                    QVERIFY2(peak<0.0001,"W luce audio przekazano niezerowe probki"); silence=true;
                }
            }
        }
        if (d.positionUs>5700000 && silence && sampleA && sampleB) break;
    }
    QVERIFY(silence && sampleA && sampleB);
    const auto a440=amplitude(*sampleA,440),a880=amplitude(*sampleA,880);
    const auto b440=amplitude(*sampleB,440),b880=amplitude(*sampleB,880);
    qInfo("Luka: A 440 %.8g 880 %.8g; B 440 %.8g 880 %.8g",a440,a880,b440,b880);
    QVERIFY(a440>0.01 && a440>2*a880 && b880>0.01 && b880>2*b440);
    output.shutdown();
}

void ClockTest::devicePlayback(bool full)
{
    if (QMediaDevices::defaultAudioOutput().isNull()) {
        qWarning() << "Brak fizycznego wyjścia audio: test QAudioSink nie został wykonany.";
        QVERIFY2(!full && qEnvironmentVariableIntValue("MONTAZ_CTEST_ALLOW_NO_AUDIO") == 1,
                 "Bezpośrednia próba wymaga rzeczywistego wyjścia audio");
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(),1);
        auto *window=qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
        window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,5000));
        auto *controller=window->findChild<app::EditorController *>(); QVERIFY(controller);
        QVERIFY(importAB(controller));
        QVERIFY(controller->requestPreview(4700000));
        QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(),qint64(4700000),15000);
        QVERIFY(controller->play());
        QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().state,preview::AudioOutputState::NoDevice,10000);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->audioNotice().trimmed().isEmpty(),5000);
        QTRY_VERIFY_WITH_TIMEOUT(controller->frameTimeUs()>=5100000,15000);
        QVERIFY(colour(controller->previewImage(),true));
        const auto d=controller->audioDiagnostics();
        QCOMPARE(d.submittedDeviceFrames,qint64(0)); QCOMPARE(d.playedDeviceFrames,qint64(0));
        qInfo().noquote() << "Brak HW: rzeczywisty NoDevice i postep A/B w oknie;" << d.notice;
        window->close(); controller->shutdown();
        return;
    }
    const QString output = QDir(QString::fromUtf8(CLOCK_OUTPUT_PATH)).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output));
    qInfo().noquote() << "Dowody:" << output;
    QQmlApplicationEngine engine;
    QList<QQmlError> warnings;
    connect(&engine, &QQmlApplicationEngine::warnings, &engine,
            [&warnings](const QList<QQmlError> &items) { warnings.append(items); });
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<app::EditorController *>();
    auto *view = window->findChild<preview::PreviewItem *>();
    QVERIFY(controller && view);
    QVERIFY(importAB(controller));
    const qint64 startUs = full ? 0 : 4000000;
    QVERIFY(controller->requestPreview(startUs));
    QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), startUs, 15000);
    QVERIFY(controller->play());
    QElapsedTimer timer; timer.start();
    bool redSeen = false, blueSeen = false;
    bool measuredBefore = false, measuredAfter = false;
    qint64 lastAccepted = -1;
    ContinuousPcm pcmA,pcmB;
    std::optional<preview::AudioOutputDiagnostics> sampleA,sampleB;
    std::optional<preview::AudioOutputDiagnostics> lastLive;
    bool sawFinished=false;
    qint64 firstBluePosition=-1,firstBlueFrame=-1,firstBlueWall=-1,lastRedPosition=-1;
    QObject callbackGuard;
    connect(window,&QQuickWindow::frameSwapped,&callbackGuard,[&] {
        const auto d=controller->audioDiagnostics();
        if (d.playedDeviceFrames<=0) return;
        if (controller->frameTimeUs()<5000000 && colour(view->image(),false)) lastRedPosition=d.positionUs;
        if (firstBluePosition<0 && controller->frameTimeUs()>=5000000 && colour(view->image(),true)) {
            firstBluePosition=d.positionUs; firstBlueFrame=controller->frameTimeUs(); firstBlueWall=timer.elapsed();
        }
    },Qt::QueuedConnection);
    while (timer.elapsed() < 20000 && controller->playing()) {
        QTest::qWait(5);
        const auto d = controller->audioDiagnostics();
        sawFinished |= d.state==preview::AudioOutputState::Finished;
        if (d.deviceFormat.isValid() && d.playedDeviceFrames>0) lastLive=d;
        if (d.lastAcceptedFirstDeviceFrame != lastAccepted && !d.lastAcceptedPcm.isEmpty()) {
            lastAccepted = d.lastAcceptedFirstDeviceFrame;
            const qint64 sentUs = d.startUs + (d.deviceFormat.sampleRate() > 0
                ? d.lastAcceptedFirstDeviceFrame * 1000000 / d.deviceFormat.sampleRate() : 0);
            if (!sampleA && sentUs > 500000 && sentUs < 4800000) { pcmA.add(d); if (pcmA.enough()) sampleA=pcmA.snapshot(d); }
            if (!sampleB && sentUs > 5200000 && sentUs < 9500000) { pcmB.add(d); if (pcmB.enough()) sampleB=pcmB.snapshot(d); }
        }
        if (controller->frameTimeUs() < 4900000) redSeen |= colour(view->image(), false);
        if (controller->frameTimeUs() > 5100000) blueSeen |= colour(view->image(), true);
        // Pozycja urządzenia dotyczy odegranych ramek, a nie danych w kolejce.
        if (d.playedDeviceFrames > 0 && d.positionUs > 4700000 && d.positionUs < 4900000
            && colour(view->image(), false) && controller->frameTimeUs() < 5000000)
            measuredBefore = true;
        if (d.playedDeviceFrames > 0 && d.positionUs > 5100000 && d.positionUs < 5300000
            && colour(view->image(), true) && controller->frameTimeUs() >= 5000000)
            measuredAfter = true;
        if (!full && controller->frameTimeUs() > 6000000 && sampleA && sampleB && blueSeen && firstBluePosition>=0) break;
    }
    const auto d = controller->audioDiagnostics();
    qInfo() << "Wysłane ramki:" << d.submittedDeviceFrames << "odegrane:" << d.playedDeviceFrames
            << "kolejka:" << d.queuedDeviceFrames << "bufor sink:" << d.sinkBufferedDeviceFrames
            << "czas sink us:" << d.sinkProcessedUs << "pozycja us:" << d.positionUs;
    QVERIFY2(sampleA && sampleB, "Brak ciaglych okien PCM A i B przyjetych przez QAudioSink");
    const double a440=amplitude(*sampleA,440),a880=amplitude(*sampleA,880);
    const double b440=amplitude(*sampleB,440),b880=amplitude(*sampleB,880);
    qInfo("PCM przyjety: A 440=%.8g 880=%.8g; B 440=%.8g 880=%.8g",a440,a880,b440,b880);
    QVERIFY(a440>0.01 && a440>2*a880 && b880>0.01 && b880>2*b440);
    qInfo("Pierwsza niebieska po frameSwapped: obraz=%lld us, pozycja urzadzenia=%lld us, odchylenie=%lld us, sciana=%lld ms, ostatnia czerwona=%lld us",
          static_cast<long long>(firstBlueFrame),static_cast<long long>(firstBluePosition),static_cast<long long>(firstBluePosition-5000000),
          static_cast<long long>(firstBlueWall),static_cast<long long>(lastRedPosition));
    QVERIFY(firstBluePosition>=0 && firstBlueFrame>=5000000);
    QVERIFY2(qAbs(firstBluePosition-5000000)<=66667,"Pierwsza niebieska klatka odbiega od pozycji urzadzenia o ponad dwie klatki");
    QVERIFY(redSeen && blueSeen);
    QVERIFY2(measuredBefore && measuredAfter, "Nie potwierdzono koloru względem pozycji odtwarzania urządzenia po obu stronach cięcia");
    QVERIFY2(controller->previewError().isEmpty(), qPrintable(controller->previewError()));
    if (full) {
        QVERIFY2(!controller->playing(), "Odtwarzanie nie zakończyło się w 20 s");
        QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(9966666), 15000);
        QVERIFY(lastLive);
        qInfo("Ostatnia migawka przed stop: sciana=%lld ms, pozycja=%lld us, played=%lld submitted=%lld queue=%lld sink=%lld state=%d finished_seen=%d format_hz=%d channels=%d sample_format=%d",
              static_cast<long long>(timer.elapsed()),static_cast<long long>(lastLive->positionUs),static_cast<long long>(lastLive->playedDeviceFrames),
              static_cast<long long>(lastLive->submittedDeviceFrames),static_cast<long long>(lastLive->queuedDeviceFrames),static_cast<long long>(lastLive->sinkBufferedDeviceFrames),
              int(lastLive->state),int(sawFinished),lastLive->deviceFormat.sampleRate(),lastLive->deviceFormat.channelCount(),int(lastLive->deviceFormat.sampleFormat()));
        QVERIFY(lastLive->positionUs>=9800000);
        QVERIFY(sawFinished);
        QCOMPARE(lastLive->state,preview::AudioOutputState::Finished);
        QCOMPARE(lastLive->submittedDeviceFrames,qint64(lastLive->deviceFormat.sampleRate())*10);
        QCOMPARE(lastLive->playedDeviceFrames,qint64(lastLive->deviceFormat.sampleRate())*10);
        QCOMPARE(lastLive->queuedDeviceFrames,qint64(0)); QCOMPARE(lastLive->sinkBufferedDeviceFrames,qint64(0));
    } else {
        const quint64 oldGeneration=d.generation;
        // Zwykła pauza przy sprawnym urządzeniu, następnie skok B -> A.
        controller->pause();
        QVERIFY(!controller->playing());
        const qint64 paused = controller->frameTimeUs();
        QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().deviceGeneration,quint64(0),5000);
        const auto pauseDiag=controller->audioDiagnostics();
        QCOMPARE(pauseDiag.state,preview::AudioOutputState::Stopped);
        QCOMPARE(pauseDiag.queuedDeviceFrames,qint64(0)); QCOMPARE(pauseDiag.sinkBufferedDeviceFrames,qint64(0));
        QTest::qWait(250);
        QCOMPARE(controller->frameTimeUs(), paused);
        QCOMPARE(controller->audioDiagnostics().submittedDeviceFrames,pauseDiag.submittedDeviceFrames);
        QVERIFY(controller->requestPreview(2000000));
        QTRY_COMPARE_WITH_TIMEOUT(controller->frameTimeUs(), qint64(2000000), 15000);
        QVERIFY(colour(controller->previewImage(),false));
        QVERIFY(controller->play());
        QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().state==preview::AudioOutputState::Playing
                                 && controller->audioDiagnostics().playedDeviceFrames>0, 10000);
        const auto resumed=controller->audioDiagnostics();
        QVERIFY(resumed.generation>oldGeneration);
        QCOMPARE(resumed.startUs,qint64(2000000));
        ContinuousPcm resumedPcm; std::optional<preview::AudioOutputDiagnostics> resumedWindow;
        qint64 resumeLast=-1; QElapsedTimer resumeTimer; resumeTimer.start();
        while (!resumedWindow && resumeTimer.elapsed()<3000 && controller->playing()) {
            QTest::qWait(5);
            const auto next=controller->audioDiagnostics();
            if (next.lastAcceptedFirstDeviceFrame!=resumeLast && !next.lastAcceptedPcm.isEmpty()) {
                resumeLast=next.lastAcceptedFirstDeviceFrame; resumedPcm.add(next);
                if (resumedPcm.enough()) resumedWindow=resumedPcm.snapshot(next);
            }
        }
        QVERIFY(resumedWindow);
        const double resumed440=amplitude(*resumedWindow,440), resumed880=amplitude(*resumedWindow,880);
        qInfo("Pauza i B->A: wznowienie generation=%llu start=%lld us: A 440=%.8g B 880=%.8g",
              static_cast<unsigned long long>(resumed.generation),static_cast<long long>(resumed.startUs),resumed440,resumed880);
        QVERIFY(resumed440>0.01 && resumed440>2*resumed880);
        QTRY_VERIFY_WITH_TIMEOUT(colour(view->image(),false),5000);
        const auto beforeLossDiag=controller->audioDiagnostics();
        const qint64 beforeLoss=beforeLossDiag.positionUs;
        controller->setAudioDeviceUnavailableForTesting(true);
        QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().state,preview::AudioOutputState::DeviceLost,10000);
        const auto lost=controller->audioDiagnostics();
        QVERIFY2(lost.positionUs>=beforeLoss,"Utrata wyjscia cofnela pozycje wzgledem odegranego audio");
        QTRY_VERIFY_WITH_TIMEOUT(!controller->audioNotice().trimmed().isEmpty(),5000);
        auto *notice=window->findChild<QQuickItem *>(QStringLiteral("audioNotice")); QVERIFY(notice);
        QTRY_VERIFY_WITH_TIMEOUT(notice->isVisible() && !notice->property("text").toString().trimmed().isEmpty(),5000);
        QCOMPARE(notice->property("text").toString(),controller->audioNotice());
        QVERIFY2(!notice->property("truncated").toBool(),"Komunikat bledu audio jest obciety w oknie 1100x700");
        QTest::qWait(100);
        QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("fallback-audio.png"))));
        QTRY_VERIFY_WITH_TIMEOUT(controller->cursorTimeUs()>beforeLoss+100000,10000);
        const auto lostStable=controller->audioDiagnostics();
        QCOMPARE(lostStable.queuedDeviceFrames,qint64(0)); QCOMPARE(lostStable.sinkBufferedDeviceFrames,qint64(0));
        QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().deviceGeneration,quint64(0),5000);
        const auto deliveredBefore=lostStable.submittedDeviceFrames;
        QTest::qWait(150);
        QCOMPARE(controller->audioDiagnostics().submittedDeviceFrames,deliveredBefore);
        qInfo("Utrata audio: przed=%lld us po=%lld us, generation=%llu, po fallback=%lld us",
              static_cast<long long>(beforeLoss),static_cast<long long>(lost.positionUs),static_cast<unsigned long long>(lost.generation),
              static_cast<long long>(controller->audioDiagnostics().positionUs));
        controller->pause();
        QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().deviceGeneration,quint64(0),5000);
        controller->setAudioDeviceUnavailableForTesting(false);
        QVERIFY(controller->play());
        QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().state==preview::AudioOutputState::Playing
                                 && controller->audioDiagnostics().playedDeviceFrames>0,10000);
        QVERIFY(controller->audioDiagnostics().generation>lost.generation);
        QVERIFY(controller->audioDiagnostics().deviceGeneration>0);
        controller->pause();
    }
    QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("window.png"))));
    window->close();
    controller->shutdown();
    QVERIFY2(warnings.isEmpty(), warnings.isEmpty() ? "" : qPrintable(warnings.first().toString()));
}

QTEST_MAIN(ClockTest)
#include "tst_clock.moc"
