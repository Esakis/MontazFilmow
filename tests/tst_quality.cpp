#include "preview/PreviewQuality.h"
#include "preview/PreviewItem.h"
#include "app/EditorController.h"
#include "core/Evaluate.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QDir>
#include <QElapsedTimer>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QSignalSpy>
#include <QUuid>
#include <functional>
#include <QtTest>
#include <chrono>

using namespace std::chrono_literals;
using montaz::preview::AutoPreviewQuality;
using montaz::preview::PreviewQuality;
using montaz::preview::qualityDivisor;

class QualityTest : public QObject {
    Q_OBJECT
private slots:
    void divisors();
    void thresholdAndBounds();
    void recoveryAndLoss();
    void discontinuities();
    void windowWorkflow();
    void forcedAuto();
};

void QualityTest::divisors()
{
    QCOMPARE(qualityDivisor(PreviewQuality::Full), 1);
    QCOMPARE(qualityDivisor(PreviewQuality::Half), 2);
    QCOMPARE(qualityDivisor(PreviewQuality::Quarter), 4);
}

void QualityTest::thresholdAndBounds()
{
    AutoPreviewQuality q;
    QCOMPARE(q.level(), PreviewQuality::Full);
    QVERIFY(!q.observe(0us, 0, 0));
    QVERIFY(!q.observe(1999999us, 99, 6));
    QCOMPARE(q.level(), PreviewQuality::Full);
    QVERIFY(q.observe(2s, 100, 6));
    QCOMPARE(q.level(), PreviewQuality::Half);
    QVERIFY(!q.observe(3999999us, 199, 12));
    QVERIFY(q.observe(4s, 200, 12));
    QCOMPARE(q.level(), PreviewQuality::Quarter);
    QVERIFY(!q.observe(6s, 300, 112));
    QCOMPARE(q.level(), PreviewQuality::Quarter);

    q.reset();
    QVERIFY(!q.observe(0us, 0, 0));
    QVERIFY(!q.observe(2s, 100, 5)); // exactly 5% is not above the threshold
    QCOMPARE(q.level(), PreviewQuality::Full);
    QVERIFY(q.observe(4s, 200, 11));
    QCOMPARE(q.level(), PreviewQuality::Half);
}

void QualityTest::recoveryAndLoss()
{
    AutoPreviewQuality q;
    q.observe(0us, 0, 0);
    QVERIFY(q.observe(2s, 100, 6));
    QVERIFY(q.observe(4s, 200, 12));
    QVERIFY(!q.observe(13999999us, 699, 12));
    QCOMPARE(q.level(), PreviewQuality::Quarter);
    QVERIFY(q.observe(14s, 700, 12));
    QCOMPARE(q.level(), PreviewQuality::Half);
    QVERIFY(!q.observe(20s, 1000, 13)); // a loss restarts the clean period
    QVERIFY(!q.observe(29999999us, 1499, 13));
    QCOMPARE(q.level(), PreviewQuality::Half);
    QVERIFY(q.observe(30s, 1500, 13));
    QCOMPARE(q.level(), PreviewQuality::Full);
    QVERIFY(!q.observe(40s, 2000, 13));
    QCOMPARE(q.level(), PreviewQuality::Full);
}

void QualityTest::discontinuities()
{
    AutoPreviewQuality q;
    q.observe(0us, 0, 0);
    QVERIFY(q.observe(2s, 100, 6));
    q.restartWindow(); // pause or seek: old counters and elapsed time are irrelevant
    QVERIFY(!q.observe(100s, 5000, 400));
    QVERIFY(!q.observe(101999999us, 5099, 406));
    QVERIFY(q.observe(102s, 5100, 406));
    QCOMPARE(q.level(), PreviewQuality::Quarter);
    QVERIFY(!q.observe(1s, 1, 0)); // backward clock/counters after seek
    QVERIFY(!q.observe(10999999us, 500, 0));
    QVERIFY(q.observe(11s, 501, 0));
    QCOMPARE(q.level(), PreviewQuality::Half);
    q.reset();
    QCOMPARE(q.level(), PreviewQuality::Full);
    QVERIFY(!q.observe(50s, 5000, 500));
    QVERIFY(!q.observe(52s, 5000, 500)); // no presented frames cannot trigger a transition
    QCOMPARE(q.level(), PreviewQuality::Full);
}

void QualityTest::windowWorkflow() {
    using namespace montaz; using namespace core; using app::EditorController;
    const QString dir=QDir(QString::fromUtf8(QUALITY_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));QVERIFY(QDir().mkpath(dir));const QString source=QDir(dir).filePath("synthetic-4k.mp4");
    QProcess generate;generate.start(QString::fromUtf8(FFMPEG_PATH),{"-v","error","-nostdin","-n","-f","lavfi","-i","testsrc2=size=3840x2160:rate=30:duration=5","-f","lavfi","-i","sine=frequency=440:sample_rate=48000:duration=5","-frames:v","150","-af","volume=0.1","-c:a","aac","-ar","48000","-ac","2","-shortest","-c:v","libx264","-preset","ultrafast","-threads","2","-crf","30","-pix_fmt","yuv420p","-g","30","-bf","2",source});QVERIFY2(generate.waitForStarted(30000),qPrintable(generate.errorString()));QVERIFY(generate.waitForFinished(180000));QVERIFY2(generate.exitStatus()==QProcess::NormalExit && generate.exitCode()==0,generate.readAllStandardError().constData());
    QQmlApplicationEngine engine;engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(engine.rootObjects().size(),1);auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();QVERIFY(QTest::qWaitForWindowActive(w,5000));auto* c=w->findChild<EditorController*>();QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(source)});QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);QCOMPARE(c->sourceModel()->rowCount(),1);const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();QVERIFY(c->appendSource(id));
    QVERIFY2(c->addCue(QStringLiteral("TEST"),QStringLiteral("1"),QStringLiteral("2")),qPrintable(c->cueError()));const Project original=c->project();QCOMPARE(original.profile.width,3840);QCOMPARE(original.profile.height,2160);
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;find=[&](QQuickItem* x,const QString& n)->QQuickItem*{if(!x)return nullptr;if(x->objectName()==n && x->isVisible())return x;for(auto* child:x->childItems())if(auto* found=find(child,n))return found;return nullptr;};auto named=[&](const char* n){return find(w->contentItem(),QString::fromLatin1(n));};auto click=[&](QQuickItem* x){if(!x || !x->isEnabled())return false;QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,x->mapToScene(QPointF(x->width()/2,x->height()/2)).toPoint());return true;};
    auto ready=[&](){return !c->previewLoading() && !c->previewImage().isNull() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration();};
    auto select=[&](int index){auto* box=named("previewQualitySelector");if(!box || !click(box))return false;QTest::keyClick(w,Qt::Key_Home);for(int i=0;i<index;++i)QTest::keyClick(w,Qt::Key_Down);QTest::keyClick(w,Qt::Key_Return);return true;};
    auto report=[&](const char* label){auto* status=named("previewQualityStatus");qInfo()<<"Quality"<<label<<"requested"<<c->previewQuality()<<"presented"<<c->presentedPreviewQuality()<<"image"<<c->previewImage().size()<<"status"<<(status?status->property("text"):QVariant())<<"frame"<<c->projectFrameIndex()<<"source"<<c->sourceFrameIndex();};
    QVERIFY(c->requestPreview(1000000));QTRY_VERIFY_WITH_TIMEOUT(ready(),30000);QCOMPARE(c->previewQuality(),EditorController::Full);QCOMPARE(c->presentedPreviewQuality(),EditorController::Full);QCOMPARE(c->previewImage().size(),QSize(3840,2160));report("default full");const auto full=c->previewImage();QVERIFY(w->grabWindow().save(QDir(dir).filePath("01-full.png")));
    QVERIFY(select(1));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->presentedPreviewQuality()==EditorController::Half && c->previewImage().size()==QSize(1920,1080),30000);QVERIFY(c->project()==original);report("half paused");QVERIFY(w->grabWindow().save(QDir(dir).filePath("02-half.png")));
    QVERIFY(select(2));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->presentedPreviewQuality()==EditorController::Quarter && c->previewImage().size()==QSize(960,540),30000);QVERIFY(c->project()==original);const auto quarter=c->previewImage();report("quarter paused");QVERIFY(w->grabWindow().save(QDir(dir).filePath("03-quarter.png")));
    const auto oldIndex=c->projectFrameIndex();QVERIFY(click(named("stepForwardButton")));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->projectFrameIndex()==oldIndex+1,30000);QCOMPARE(c->previewImage().size(),QSize(960,540));QVERIFY(c->previewImage()!=quarter);QVERIFY(click(named("stepBackwardButton")));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->projectFrameIndex()==oldIndex,30000);QCOMPARE(c->previewImage(),quarter);
    QVERIFY(select(0));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->previewImage().size()==QSize(3840,2160),30000);QCOMPARE(c->previewImage(),full);QVERIFY(select(2));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->previewImage().size()==QSize(960,540),30000);
    auto* row=find(w->contentItem(),QStringLiteral("sourceRow"));QVERIFY(row);QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,row->mapToScene(QPointF(row->width()/2,row->height()/2)).toPoint());QTRY_COMPARE_WITH_TIMEOUT(c->previewMode(),EditorController::Source,5000);QTRY_VERIFY_WITH_TIMEOUT(ready() && c->previewImage().size()==QSize(960,540),30000);const auto srcIndex=c->sourceFrameIndex();QVERIFY(click(named("stepForwardButton")));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->sourceFrameIndex()==srcIndex+1,30000);QCOMPARE(c->previewImage().size(),QSize(960,540));report("quarter source");QVERIFY(w->grabWindow().save(QDir(dir).filePath("04-source-quarter.png")));
    QVERIFY(select(3));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->presentedPreviewQuality()==EditorController::Full && c->previewImage().size()==QSize(3840,2160),30000);
    QSignalSpy sourceFrames(c,&EditorController::previewFrameChanged);QSignalSpy sourceSwaps(w,&QQuickWindow::frameSwapped);const auto sourceMetricsBefore=c->previewMetrics();QVERIFY(click(named("playPauseButton")));QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->audioDiagnostics().deviceGeneration>0,10000);
    QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->audioDiagnostics().deviceFormat.isValid() && c->audioDiagnostics().playedDeviceFrames>=2LL*c->audioDiagnostics().deviceFormat.sampleRate(),45000);const auto sourceMetrics=c->previewMetrics();const auto sourceAudio=c->audioDiagnostics();QVERIFY(sourceFrames.size()>1);QVERIFY(sourceSwaps.size()>1);QVERIFY(sourceAudio.failure==preview::AudioOutputFailure::None);
    qInfo()<<"Source Auto actual device frames"<<sourceAudio.playedDeviceFrames<<"rate"<<sourceAudio.deviceFormat.sampleRate()<<"presentation changes"<<sourceFrames.size()<<"swaps"<<sourceSwaps.size()<<"T32 expected"<<sourceMetrics.expectedPlaybackFrames-sourceMetricsBefore.expectedPlaybackFrames<<"skipped"<<sourceMetrics.skippedPlaybackFrames-sourceMetricsBefore.skippedPlaybackFrames<<"quality"<<c->presentedPreviewQuality()<<"size"<<c->previewImage().size();QVERIFY(w->grabWindow().save(QDir(dir).filePath("04b-source-auto-playing.png")));QVERIFY(click(named("playPauseButton")));QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);QVERIFY(c->project()==original);
    QVERIFY(click(named("filmTab")));QTRY_COMPARE_WITH_TIMEOUT(c->previewMode(),EditorController::Film,5000);QVERIFY(c->requestPreview(0));QTRY_VERIFY_WITH_TIMEOUT(ready(),30000);QVERIFY(select(3));QTRY_VERIFY_WITH_TIMEOUT(ready() && c->presentedPreviewQuality()==EditorController::Full && c->previewImage().size()==QSize(3840,2160),30000);
    QElapsedTimer clock;QList<qint64> times;QList<qint64> audioPositions;QList<int> levels;QList<QSize> dimensions;int swaps=0;connect(w,&QQuickWindow::frameSwapped,this,[&](){if(c->playing())++swaps;});connect(c,&EditorController::previewFrameChanged,this,[&](){if(c->playing() && !c->previewImage().isNull()){times.push_back(clock.elapsed());audioPositions.push_back(c->audioDiagnostics().positionUs);levels.push_back(int(c->presentedPreviewQuality()));dimensions.push_back(c->previewImage().size());}});
    const auto metricsBefore=c->previewMetrics();clock.start();QVERIFY(click(named("playPauseButton")));QTRY_VERIFY_WITH_TIMEOUT(c->playing(),10000);
    QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->audioDiagnostics().positionUs>=2000000,45000);const auto metrics2=c->previewMetrics();const auto audio2=c->audioDiagnostics();
    QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->audioDiagnostics().positionUs>=3000000,45000);const auto metrics3=c->previewMetrics();const auto audio3=c->audioDiagnostics();
    const auto expected2=metrics2.expectedPlaybackFrames-metricsBefore.expectedPlaybackFrames;const auto lost2=metrics2.skippedPlaybackFrames-metricsBefore.skippedPlaybackFrames;
    const auto expected3=metrics3.expectedPlaybackFrames-metricsBefore.expectedPlaybackFrames;const auto lost3=metrics3.skippedPlaybackFrames-metricsBefore.skippedPlaybackFrames;
    qInfo()<<"Auto T32 at audio 2s/3s positions"<<audio2.positionUs<<audio3.positionUs<<"expected"<<expected2<<expected3<<"skipped"<<lost2<<lost3<<"presented"<<metrics3.playbackPresentedFrames-metricsBefore.playbackPresentedFrames;
    if(expected2>1 && lost2*100>(expected2-1)*5){QTRY_VERIFY_WITH_TIMEOUT(levels.contains(int(EditorController::Half)),5000);const auto i=levels.indexOf(int(EditorController::Half));qInfo()<<"Auto Full to Half device position us"<<audioPositions[i]<<"wall ms"<<times[i];}
    QTRY_VERIFY_WITH_TIMEOUT(times.size()>=2 && times.back()-times.front()>=2000,30000);QVERIFY(swaps>0);QVERIFY(c->projectFrameIndex()>0);const auto audioBefore=c->audioDiagnostics();QVERIFY(audioBefore.deviceGeneration>0);QVERIFY(audioBefore.playedDeviceFrames>0);QVERIFY(audioBefore.failure==preview::AudioOutputFailure::None);for(qsizetype i=0;i<levels.size();++i){const int divisor=levels[i]==int(EditorController::Full)?1:levels[i]==int(EditorController::Half)?2:4;QCOMPARE(dimensions[i],QSize(3840/divisor,2160/divisor));}qInfo()<<"Auto real presentation samples"<<times.size()<<"span ms"<<times.back()-times.front()<<"swaps"<<swaps<<"levels"<<levels;
    QVERIFY(select(1));QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->presentedPreviewQuality()==EditorController::Half && c->previewImage().size()==QSize(1920,1080),30000);report("half playing");const auto audioHalf=c->audioDiagnostics();QCOMPARE(audioHalf.deviceGeneration,audioBefore.deviceGeneration);QVERIFY(audioHalf.positionUs>=audioBefore.positionUs);QVERIFY(audioHalf.playedDeviceFrames>=audioBefore.playedDeviceFrames);QVERIFY(audioHalf.failure==preview::AudioOutputFailure::None);QVERIFY(select(2));QTRY_VERIFY_WITH_TIMEOUT(c->playing() && c->presentedPreviewQuality()==EditorController::Quarter && c->previewImage().size()==QSize(960,540),30000);report("quarter playing");const auto audioQuarter=c->audioDiagnostics();QCOMPARE(audioQuarter.deviceGeneration,audioBefore.deviceGeneration);QVERIFY(audioQuarter.positionUs>=audioHalf.positionUs);QVERIFY(audioQuarter.playedDeviceFrames>=audioHalf.playedDeviceFrames);QVERIFY(audioQuarter.failure==preview::AudioOutputFailure::None);QCOMPARE(audioQuarter.sink.submittedPaddingFrames,std::int64_t(0));qInfo()<<"Audio across quality change: device"<<audioBefore.deviceGeneration<<"positions"<<audioBefore.positionUs<<audioHalf.positionUs<<audioQuarter.positionUs<<"played"<<audioBefore.playedDeviceFrames<<audioHalf.playedDeviceFrames<<audioQuarter.playedDeviceFrames<<"padding"<<audioQuarter.sink.submittedPaddingFrames;QVERIFY(w->grabWindow().save(QDir(dir).filePath("05-playing-quarter.png")));QVERIFY(click(named("playPauseButton")));QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);QVERIFY(c->project()==original);
    const QString output=QDir(dir).filePath("quarter-selected-export.mp4");exporting::RenderSettings settings;settings.mode=exporting::RenderMode::FullCpu;settings.encoder.preference=exporting::EncoderPreference::Cpu;const auto result=exporting::RenderJob(c->project(),settings).run(std::filesystem::path(output.toStdWString()),[&](const auto& file,const auto& r){return exporting::verifyOutput(file,original.profile,r);});QCOMPARE(result.videoFrames,std::int64_t(150));QVERIFY(c->project()==original);
    media::VideoReader input,decoded;QVERIFY(bool(input.open(std::filesystem::path(source.toStdWString()))));QVERIFY(bool(decoded.open(std::filesystem::path(output.toStdWString()))));ProjectEvaluator evaluator(original);
    for(int n:{29,30,59,60}){const auto plan=evaluator.evaluateFrame(n);QVERIFY(plan && plan->video);QCOMPARE(plan->captions.size(),std::size_t(n>=30 && n<60));const auto in=input.seekByIndex(n),out=decoded.seekByIndex(n);QVERIFY(in.frame && out.frame);const auto expected=render::renderCpuFrame(*plan,*in.frame,true),base=render::renderCpuFrame(*plan,*in.frame,false),actual=render::renderCpuFrame(*out.frame,3840,2160);QCOMPARE(actual.width,3840);QCOMPARE(actual.height,2160);qint64 total=0,mask=0,matched=0;for(std::size_t i=0;i<actual.pixels.size();i+=4){int delta=0,error=0;for(int ch=0;ch<3;++ch){delta+=std::abs(int(expected.pixels[i+ch])-int(base.pixels[i+ch]));error+=std::abs(int(expected.pixels[i+ch])-int(actual.pixels[i+ch]));}total+=error;if(delta>90){++mask;if(error<150)++matched;}}const double mean=double(total)/(3840.*2160.*3.);QVERIFY(mean<15);if(n>=30 && n<60){QVERIFY(mask>100);QVERIFY(matched*100>=mask*70);}else QCOMPARE(mask,qint64(0));qInfo()<<"4K export frame"<<n+1<<"caption mask"<<mask<<"matched"<<matched<<"mean RGB"<<mean;}
    qInfo().noquote()<<"4K quality and export evidence:"<<dir;w->close();
}
void QualityTest::forcedAuto() {
    using namespace montaz;using app::EditorController;const QString dir=QDir(QString::fromUtf8(QUALITY_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));QVERIFY(QDir().mkpath(dir));const QString source=QDir(dir).filePath("forced-4k.mp4");
    const bool noAudio=qEnvironmentVariableIsSet("MONTAZ_TEST_AUTO_SILENT");const bool sourceMode=qEnvironmentVariableIsSet("MONTAZ_TEST_AUTO_SOURCE");QProcess generate;QStringList args={"-v","error","-nostdin","-n","-f","lavfi","-i","testsrc2=size=3840x2160:rate=30:duration=5","-f","lavfi","-i","sine=frequency=440:sample_rate=48000:duration=5","-frames:v","150","-af","volume=0.1","-c:a","aac","-ar","48000","-ac","2","-shortest","-c:v","libx264","-preset","ultrafast","-threads","2","-crf","30","-pix_fmt","yuv420p","-g","30","-bf","2"};if(noAudio)args << "-an";args << source;generate.start(QString::fromUtf8(FFMPEG_PATH),args);QVERIFY(generate.waitForStarted(30000));QVERIFY(generate.waitForFinished(180000));QVERIFY2(generate.exitStatus()==QProcess::NormalExit && generate.exitCode()==0,generate.readAllStandardError().constData());
    QQmlApplicationEngine engine;engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(engine.rootObjects().size(),1);auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();QVERIFY(QTest::qWaitForWindowActive(w,5000));auto* c=w->findChild<EditorController*>();QVERIFY(c);
    c->importUrls({QUrl::fromLocalFile(source)});QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);QCOMPARE(c->sourceModel()->rowCount(),1);const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();QVERIFY(c->appendSource(id));const qint64 startUs=qEnvironmentVariableIsSet("MONTAZ_TEST_AUTO_NONZERO") ? 1000000 : 0;QVERIFY(c->requestPreview(startUs));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;find=[&](QQuickItem* x,const QString& n)->QQuickItem*{if(!x)return nullptr;if(x->objectName()==n && x->isVisible())return x;for(auto* child:x->childItems())if(auto* found=find(child,n))return found;return nullptr;};auto named=[&](const char* n){return find(w->contentItem(),QString::fromLatin1(n));};auto click=[&](QQuickItem* x){if(!x || !x->isEnabled())return false;QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,x->mapToScene(QPointF(x->width()/2,x->height()/2)).toPoint());return true;};
    if(sourceMode){QVERIFY(c->openSource(id));QTRY_COMPARE_WITH_TIMEOUT(c->previewMode(),EditorController::Source,5000);QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading(),30000);}auto position=[&]()->qint64{return noAudio ? (sourceMode ? c->sourceTimeUs().toLongLong() : c->cursorTimeUs()) : c->audioDiagnostics().positionUs;};
    QVERIFY(click(named("previewQualitySelector")));QTest::keyClick(w,Qt::Key_End);QTest::keyClick(w,Qt::Key_Return);QTRY_COMPARE_WITH_TIMEOUT(c->previewQuality(),EditorController::Auto,5000);QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameGeneration()==c->requestGeneration(),30000);
    const auto baseline=c->previewMetrics();QElapsedTimer timer;timer.start();QList<qint64> halfDevice,halfWall;QSet<qint64> presentedIndices;
    connect(c,&EditorController::previewPresented,this,[&](const diagnostics::PreviewPresentation& p){
        if(!sourceMode && !p.frame.sourcePreview && p.playbackSession!=0 && p.frame.projectIndex>=0)
            presentedIndices.insert(p.frame.projectIndex);
    });
    connect(c,&EditorController::previewFrameChanged,this,[&](){if(c->playing() && c->presentedPreviewQuality()==EditorController::Half && halfDevice.isEmpty()){halfDevice.push_back(position());halfWall.push_back(timer.elapsed());}});
    QVERIFY(click(named("playPauseButton")));QTRY_VERIFY_WITH_TIMEOUT(c->playing() && (noAudio || c->audioDiagnostics().deviceGeneration>0) && position()>=startUs+100000,10000);const auto beforeSleep=c->audioDiagnostics();const auto stallWall=timer.elapsed();QTest::qSleep(350);
    QTRY_VERIFY_WITH_TIMEOUT(c->playing() && position()>=startUs+3000000,45000);const auto snapshot=c->previewMetrics();const auto after=c->audioDiagnostics();const auto expected=snapshot.expectedPlaybackFrames-baseline.expectedPlaybackFrames;const auto lost=snapshot.skippedPlaybackFrames-baseline.skippedPlaybackFrames;
    qInfo()<<"Forced GUI stall 350ms source/silent"<<sourceMode<<noAudio<<"at wall"<<stallWall<<"device before/after"<<beforeSleep.positionUs<<after.positionUs<<"T32 expected"<<expected<<"skipped"<<lost<<"actual"<<snapshot.playbackPresentedFrames-baseline.playbackPresentedFrames<<"quality"<<c->presentedPreviewQuality()<<"size"<<c->previewImage().size();QVERIFY(expected>1);QVERIFY(lost*100>(expected-1)*5);
    if(!sourceMode){
        QVERIFY(!presentedIndices.isEmpty());
        const auto first=*std::min_element(presentedIndices.cbegin(),presentedIndices.cend());
        const auto last=*std::max_element(presentedIndices.cbegin(),presentedIndices.cend());
        const auto span=last-first+1;
        const auto missing=span-presentedIndices.size();
        qInfo()<<"Forced Auto independently observed frameSwapped first/last"<<first<<last<<"unique"<<presentedIndices.size()<<"missing"<<missing;
        QVERIFY(span>1);
        QVERIFY2(missing*100>span*5,"Wymuszony przestoj nie spowodowal ponad 5% faktycznie brakujacych klatek");
    }
    QTRY_VERIFY_WITH_TIMEOUT(!halfDevice.isEmpty(),15000);qInfo()<<"Forced Auto Full->Half wall ms"<<halfWall.front()<<"device us"<<halfDevice.front()<<"delay from stall ms"<<halfWall.front()-stallWall;QVERIFY2(halfDevice.front() >= startUs+2000000, "Auto switched before two seconds of device playback");QCOMPARE(c->previewImage().size(),QSize(1920,1080));QVERIFY(w->grabWindow().save(QDir(dir).filePath("forced-auto-half.png")));QVERIFY(click(named("playPauseButton")));QTRY_VERIFY_WITH_TIMEOUT(!c->playing(),10000);qInfo().noquote()<<"Forced Auto evidence:"<<dir;w->close();
}
QTEST_MAIN(QualityTest)
#include "tst_quality.moc"
