#include "app/EditorController.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QAudioDevice>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QMediaDevices>
#include <QMimeData>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <vector>

using namespace montaz;
using app::EditorController;
using app::SourceModel;

namespace {
QString fixture() { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t17-numbered-30.mp4")); }
QString outputDir() { return QDir(QString::fromUtf8(PLAYBACK_STAGE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); }

QQuickItem *findItem(QQuickItem *root, const std::function<bool(QQuickItem *)> &test)
{
    if (!root) return nullptr;
    if (test(root)) return root;
    for (auto *child : root->childItems()) if (auto *found = findItem(child, test)) return found;
    return nullptr;
}
QQuickItem *named(QQuickWindow *window, const char *name)
{
    return findItem(window->contentItem(), [name](QQuickItem *item) { return item->objectName() == QLatin1String(name); });
}
bool click(QQuickWindow *window, QQuickItem *item)
{
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    const QPoint point = item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint();
    if (!QRect(QPoint(), window->size()).contains(point)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    return true;
}
bool screenshot(QQuickWindow *window, const QString &dir, const QString &name)
{
    QTest::qWait(250);
    const auto image = window->grabWindow();
    return !image.isNull() && image.save(QDir(dir).filePath(name));
}
QByteArray digest(const QImage &image)
{
    if (image.isNull()) return {};
    const QImage canonical = image.convertToFormat(QImage::Format_RGB32);
    return QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char *>(canonical.constBits()), canonical.sizeInBytes()), QCryptographicHash::Sha256);
}
int number(const QImage &image)
{
    if (image.width() < 64 || image.height() < 36) return -1;
    int result = 0;
    for (int bit=0; bit<8; ++bit) {
        const int x=qRound((36+bit*48)*image.width()/640.0), y=qRound(320*image.height()/360.0);
        int sum=0; for (int dy=-1; dy<=1; ++dy) for (int dx=-1; dx<=1; ++dx) sum+=qGray(image.pixel(x+dx,y+dy));
        const int mean=sum/9; if (mean>180) result|=1<<bit; else if (mean>70) return -1;
    }
    return result;
}
struct Reference { qint64 pts; qint64 us; QByteArray image; };

bool importByDrop(QQuickWindow *window, EditorController *controller)
{
    auto *area=named(window,"libraryDropArea");
    if (!area || !area->isVisible() || area->width()<=0 || area->height()<=0) return false;
    const QPoint pos=area->mapToScene(QPointF(area->width()/2,area->height()/2)).toPoint();
    QMimeData mime; mime.setUrls({QUrl::fromLocalFile(fixture())});
    QDragEnterEvent enter(pos,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
    QCoreApplication::sendEvent(window,&enter);
    if (!enter.isAccepted()) return false;
    QDropEvent drop(QPointF(pos),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
    QCoreApplication::sendEvent(window,&drop);
    if (!drop.isAccepted()) return false;
    QElapsedTimer timer; timer.start();
    while (controller->importing() && timer.elapsed()<30000) QTest::qWait(10);
    return !controller->importing() && controller->sourceModel()->rowCount()==1;
}
bool openByDoubleClick(QQuickWindow *window, EditorController *controller)
{
    auto *model=controller->sourceModel();
    const auto row=model->index(0,0);
    const QString id=model->data(row,SourceModel::SourceIdRole).toString();
    if (QUuid(id).isNull() || model->data(row,SourceModel::StatusRole).toInt()!=int(SourceModel::Ready)) return false;
    QElapsedTimer timer; timer.start(); QQuickItem *item=nullptr;
    while (!item && timer.elapsed()<5000) {
        item=findItem(window->contentItem(),[&](QQuickItem *i) { return i->objectName()==QLatin1String("sourceRow") && i->property("sourceId").toString()==id && i->isVisible(); });
        if (!item) QTest::qWait(10);
    }
    if (!item) return false;
    const QPoint point=item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint();
    QTest::mouseDClick(window,Qt::LeftButton,Qt::NoModifier,point);
    timer.restart();
    while ((controller->previewMode()!=EditorController::Source || controller->previewSourceId()!=id) && timer.elapsed()<5000) QTest::qWait(10);
    return controller->previewMode()==EditorController::Source && controller->previewSourceId()==id;
}
bool readySource(EditorController *c, qint64 frame)
{
    QElapsedTimer timer; timer.start();
    while ((c->previewLoading() || c->sourceFrameIndex()!=frame || c->frameGeneration()!=c->requestGeneration()) && timer.elapsed()<30000) QTest::qWait(5);
    return !c->previewLoading() && c->sourceFrameIndex()==frame && c->frameGeneration()==c->requestGeneration();
}
bool readyFilm(EditorController *c, qint64 frame)
{
    QElapsedTimer timer; timer.start();
    while ((c->previewLoading() || c->projectFrameIndex()!=frame || c->frameGeneration()!=c->requestGeneration() || c->frameRevision()!=c->documentRevision()) && timer.elapsed()<30000) QTest::qWait(5);
    return !c->previewLoading() && c->projectFrameIndex()==frame && c->frameGeneration()==c->requestGeneration() && c->frameRevision()==c->documentRevision();
}
bool nonzeroPcm(const QByteArray &pcm)
{
    return std::any_of(pcm.cbegin(),pcm.cend(),[](char byte) { return byte!=0; });
}
bool liveAudio(EditorController *controller, const QAudioDevice &device)
{
    const auto d=controller->audioDiagnostics();
    return d.state==preview::AudioOutputState::Playing && d.deviceId==device.id()
        && d.deviceGeneration==d.generation && d.deviceGeneration>0
        && d.deviceFormat.isValid() && d.submittedDeviceFrames>0 && d.playedDeviceFrames>0
        && !d.lastAcceptedPcm.isEmpty() && nonzeroPcm(d.lastAcceptedPcm) && d.peakBeforeLimit>0;
}
bool noDeviceWindowFallback()
{
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    if (engine.rootObjects().size()!=1) return false;
    auto *window=qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!window) return false;
    window->resize(1100,700);
    if (!QTest::qWaitForWindowExposed(window,5000)) return false;
    auto *controller=window->findChild<EditorController *>();
    if (!controller || !importByDrop(window,controller) || !openByDoubleClick(window,controller)) return false;
    const auto row=controller->sourceModel()->index(0,0);
    if (!controller->appendSource(controller->sourceModel()->data(row,SourceModel::SourceIdRole).toString())) return false;
    controller->showFilm();
    if (!controller->requestPreview(0) || !readyFilm(controller,0) || !controller->play()) return false;
    QElapsedTimer timer; timer.start();
    while ((controller->audioDiagnostics().state!=preview::AudioOutputState::NoDevice || controller->projectFrameIndex()<5)
           && timer.elapsed()<10000) QTest::qWait(10);
    const auto d=controller->audioDiagnostics();
    const bool ok=controller->playing() && controller->projectFrameIndex()>=5 && d.state==preview::AudioOutputState::NoDevice
        && !controller->audioNotice().trimmed().isEmpty() && d.submittedDeviceFrames==0 && d.playedDeviceFrames==0;
    const QString dir=outputDir();
    const bool saved=QDir().mkpath(dir) && screenshot(window,dir,QStringLiteral("brak-urzadzenia.png"));
    qWarning().noquote() << "Brak sprzetowego wyjscia Qt: sprawdzono NoDevice i postep obrazu; bez odbioru dzwieku. Zrzut:" << dir;
    window->close();
    return ok && saved;
}
}

class PlaybackStageTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(QRegularExpression(QStringLiteral("Failed to initialize COM library.*"))); }
    void k1WithAudio();
    void rangeSplitAndPlayback();
};

void PlaybackStageTest::k1WithAudio()
{
    const auto device=QMediaDevices::defaultAudioOutput();
    if (device.isNull() && qEnvironmentVariableIntValue("MONTAZ_CTEST_ALLOW_NO_AUDIO")==1) {
        QVERIFY2(noDeviceWindowFallback(),"Rzeczywista sciezka NoDevice nie dziala w oknie"); return;
    }
    QVERIFY2(!device.isNull(),"Qt nie widzi domyslnego wyjscia audio; K1 z dzwiekiem nie moze byc zaliczone");
    qInfo().noquote() << "Domyslne wyjscie Qt:" << device.description();
    media::VideoReader sequential;
    const auto opened=sequential.open(std::filesystem::path(fixture().toStdWString()));
    QVERIFY2(bool(opened),opened.error.c_str());
    std::vector<Reference> reference;
    for (;;) {
        const auto read=sequential.next();
        if (read.status==media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(read.status==media::VideoReadStatus::Frame && read.frame && read.frame->image && read.frame->pts && read.frame->presentationUs,read.error.c_str());
        const auto rendered=render::renderCpuFrame(*read.frame,640,360);
        const QImage image(rendered.pixels.data(),rendered.width,rendered.height,rendered.stride,QImage::Format_RGB32);
        QVERIFY(!image.isNull()); QCOMPARE(number(image),int(reference.size())+1);
        reference.push_back({*read.frame->pts,*read.frame->presentationUs,digest(image)});
    }
    QCOMPARE(reference.size(),std::size_t(150));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto *window=qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,5000));
    auto *controller=window->findChild<EditorController *>(); QVERIFY(controller);
    QVERIFY(importByDrop(window,controller)); QVERIFY(openByDoubleClick(window,controller));
    QVERIFY2(readySource(controller,0),"Po dwukliku pierwsza klatka Zrodla nie zostala potwierdzona");
    QCOMPARE(number(controller->previewImage()),1);
    QVERIFY(controller->requestSourceFrame(59)); QVERIFY(readySource(controller,59));
    auto check=[&](int i) {
        const auto &expected=reference.at(std::size_t(i));
        return controller->sourceFrameIndex()==i && controller->sourcePts().isValid()
            && controller->sourcePts().toLongLong()==expected.pts && controller->sourceTimeUs().isValid()
            && controller->sourceTimeUs().toLongLong()==expected.us && digest(controller->previewImage())==expected.image;
    };
    QVERIFY(check(59));
    auto *forward=named(window,"stepForwardButton"); QVERIFY(forward); forward->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(forward->hasActiveFocus(),5000);
    auto step=[&](int direction,int target) {
        QTest::keyClick(window,direction>0?Qt::Key_Right:Qt::Key_Left);
        return readySource(controller,target) && check(target);
    };
    QVERIFY(step(1,60)); QVERIFY(step(-1,59));
    for (int i=1;i<=20;++i) QVERIFY(step(1,59+i));
    for (int i=1;i<=20;++i) QVERIFY(step(-1,79-i));
    QVERIFY(controller->requestSourceFrame(0)); QVERIFY(readySource(controller,0)); QVERIFY(check(0));
    QTest::keyClick(window,Qt::Key_Left); QTest::qWait(250); QVERIFY(check(0));
    QVERIFY(controller->requestSourceFrame(149)); QVERIFY(readySource(controller,149)); QVERIFY(check(149));
    QTest::keyClick(window,Qt::Key_Right); QTest::qWait(250); QVERIFY(check(149));
    QVERIFY(controller->requestSourceFrame(30)); QVERIFY(readySource(controller,30));
    auto *play=named(window,"playPauseButton"); QVERIFY(play && click(window,play));
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(),5000);
    QTRY_VERIFY_WITH_TIMEOUT(liveAudio(controller,device),10000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceFrameIndex()>=32,10000);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(controller->frameTimeUs()-controller->audioDiagnostics().positionUs)<=66667,5000);
    const auto live=controller->audioDiagnostics();
    QCOMPARE(live.startUs,qint64(1000000)); QCOMPARE(live.firstMixSample,qint64(48000));
    qInfo("K1 audio: accepted=%lld played=%lld peak=%.8g positionUs=%lld",static_cast<long long>(live.submittedDeviceFrames),
          static_cast<long long>(live.playedDeviceFrames),double(live.peakBeforeLimit),static_cast<long long>(live.positionUs));
    qInfo()<<"Right before activation"<<"active"<<window->isActive()<<"focus"<<(window->activeFocusItem()?window->activeFocusItem()->objectName():QStringLiteral("<none>"))<<"playing"<<controller->playing()<<"revision"<<controller->documentRevision();
    if(!window->isActive()) window->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(window,5000));
    qInfo()<<"Right before key"<<"active"<<window->isActive()<<"focus"<<(window->activeFocusItem()?window->activeFocusItem()->objectName():QStringLiteral("<none>"));
    const qint64 confirmed=controller->sourceFrameIndex();
    QTest::keyClick(window,Qt::Key_Right);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(),5000);
    QVERIFY(readySource(controller,confirmed+1)); QVERIFY(check(int(confirmed+1)));
    QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().state==preview::AudioOutputState::Stopped,5000);
    QTRY_COMPARE_WITH_TIMEOUT(controller->audioDiagnostics().deviceGeneration,quint64(0),5000);
    auto paused=controller->audioDiagnostics();
    QCOMPARE(paused.queuedDeviceFrames,qint64(0)); QCOMPARE(paused.sinkBufferedDeviceFrames,qint64(0));
    QVERIFY(step(1,int(confirmed+2))); QVERIFY(step(-1,int(confirmed+1)));
    QTest::qWait(250);
    const auto stillPaused=controller->audioDiagnostics();
    QCOMPARE(stillPaused.state,preview::AudioOutputState::Stopped);
    QCOMPARE(stillPaused.submittedDeviceFrames,paused.submittedDeviceFrames);
    QCOMPARE(stillPaused.playedDeviceFrames,paused.playedDeviceFrames);
    QCOMPARE(stillPaused.queuedDeviceFrames,qint64(0)); QCOMPARE(stillPaused.sinkBufferedDeviceFrames,qint64(0));
    const QString dir=outputDir(); QVERIFY(QDir().mkpath(dir));
    QVERIFY(screenshot(window,dir,QStringLiteral("k1-po-pauzie.png")));
    qInfo().noquote() << "K1: 60-61-60, 20+20, konce, pauza od" << confirmed << "PTS i pelne obrazy zgodne; zrzut:" << dir;
    window->close();
}

void PlaybackStageTest::rangeSplitAndPlayback()
{
    const auto device=QMediaDevices::defaultAudioOutput();
    if (device.isNull() && qEnvironmentVariableIntValue("MONTAZ_CTEST_ALLOW_NO_AUDIO")==1) {
        QVERIFY2(noDeviceWindowFallback(),"Rzeczywista sciezka NoDevice nie dziala w oknie"); return;
    }
    QVERIFY2(!device.isNull(),"Qt nie widzi domyslnego wyjscia audio; odbior etapu wymaga urzadzenia");
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto *window=qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,5000));
    auto *controller=window->findChild<EditorController *>(); QVERIFY(controller);
    QVERIFY(importByDrop(window,controller)); QVERIFY(openByDoubleClick(window,controller));
    QVERIFY2(readySource(controller,0),"Po dwukliku pierwsza klatka Zrodla nie zostala potwierdzona");
    QCOMPARE(number(controller->previewImage()),1);
    auto *focus=named(window,"stepForwardButton"); QVERIFY(focus);
    QVERIFY(controller->requestSourceFrame(30)); QVERIFY(readySource(controller,30));
    focus->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(),5000);
    QTest::keyClick(window,Qt::Key_I);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(),qint64(30),5000);
    QVERIFY(controller->requestSourceFrame(89)); QVERIFY(readySource(controller,89));
    QTest::keyClick(window,Qt::Key_O);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(),qint64(89),5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(),30000);
    QCOMPARE(controller->sourceRange().value(QStringLiteral("frameCount")).toInt(),60);
    const QString dir=outputDir(); QVERIFY(QDir().mkpath(dir));
    QVERIFY(screenshot(window,dir,QStringLiteral("zakres-31-90.png")));
    auto *append=named(window,"appendSourceRange"); QVERIFY(append && click(window,append));
    QTRY_COMPARE_WITH_TIMEOUT(controller->project().clips.size(),std::size_t(2),5000);
    const auto &pair=controller->project().clips;
    QVERIFY(pair[0].linkId && pair[1].linkId && pair[0].linkId==pair[1].linkId);
    QVERIFY(pair[0].frameRange && pair[1].frameRange && *pair[0].frameRange==*pair[1].frameRange);
    QCOMPARE(pair[0].frameRange->in.presentationIndex,std::uint64_t(30));
    QCOMPARE(pair[0].frameRange->out.presentationIndex,std::uint64_t(89));
    auto *film=named(window,"filmTab"); QVERIFY(film && click(window,film));
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(),EditorController::Film,5000);
    QVERIFY2(readyFilm(controller,0),"Po wejsciu w Film poczatek zakresu nie zostal potwierdzony");
    QCOMPARE(controller->sourceFrameIndex(),qint64(30)); QCOMPARE(number(controller->previewImage()),31);
    QVERIFY(controller->requestPreview(1000000)); QVERIFY(readyFilm(controller,30));
    QCOMPARE(controller->sourceFrameIndex(),qint64(60)); QCOMPARE(number(controller->previewImage()),61);
    const auto revision=controller->documentRevision();
    focus->forceActiveFocus(); QTest::keyClick(window,Qt::Key_S);
    QTRY_COMPARE_WITH_TIMEOUT(controller->documentRevision(),revision+1,10000);
    QCOMPARE(controller->project().clips.size(),std::size_t(4));
    std::vector<const core::Clip *> video,audio;
    for (const auto &clip:controller->project().clips) {
        if (clip.track==core::TrackKind::Video) video.push_back(&clip);
        if (clip.track==core::TrackKind::Original) audio.push_back(&clip);
    }
    auto byStart=[](const core::Clip *a,const core::Clip *b) { return a->startUs<b->startUs; };
    std::sort(video.begin(),video.end(),byStart); std::sort(audio.begin(),audio.end(),byStart);
    QCOMPARE(video.size(),std::size_t(2)); QCOMPARE(audio.size(),std::size_t(2));
    QCOMPARE(core::clipEndUs(*video[0]),qint64(1000000)); QCOMPARE(video[1]->startUs,qint64(1000000));
    QCOMPARE(core::clipEndUs(*video[1]),qint64(2000000));
    for (int i:{0,1}) { QVERIFY(video[i]->linkId && audio[i]->linkId); QCOMPARE(*video[i]->linkId,*audio[i]->linkId); QCOMPARE(video[i]->startUs,audio[i]->startUs); QCOMPARE(core::clipEndUs(*video[i]),core::clipEndUs(*audio[i])); }
    QVERIFY(video[0]->linkId!=video[1]->linkId);
    QVERIFY(screenshot(window,dir,QStringLiteral("po-podziale.png")));
    QTest::keyClick(window,Qt::Key_Left); QVERIFY(readyFilm(controller,29)); QCOMPARE(number(controller->previewImage()),60);
    QTest::keyClick(window,Qt::Key_Right); QVERIFY(readyFilm(controller,30)); QCOMPARE(number(controller->previewImage()),61);
    QVERIFY(controller->requestPreview(0)); QVERIFY(readyFilm(controller,0)); QCOMPARE(number(controller->previewImage()),31);
    auto *play=named(window,"playPauseButton"); QVERIFY(play && click(window,play));
    QTRY_VERIFY_WITH_TIMEOUT(controller->playing(),5000);
    QElapsedTimer playback; playback.start();
    QTRY_VERIFY_WITH_TIMEOUT(liveAudio(controller,device),10000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().positionUs>=300000,5000);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(controller->frameTimeUs()-controller->audioDiagnostics().positionUs)<=66667,5000);
    const auto audioLive=controller->audioDiagnostics();
    qInfo("Zakres audio: accepted=%lld played=%lld peak=%.8g positionUs=%lld frameUs=%lld",static_cast<long long>(audioLive.submittedDeviceFrames),
          static_cast<long long>(audioLive.playedDeviceFrames),double(audioLive.peakBeforeLimit),static_cast<long long>(audioLive.positionUs),static_cast<long long>(controller->frameTimeUs()));
    QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().positionUs>=800000,5000);
    const auto beforeCut=controller->audioDiagnostics();
    QTRY_VERIFY_WITH_TIMEOUT(controller->audioDiagnostics().positionUs>=1200000,5000);
    const auto afterCut=controller->audioDiagnostics();
    QCOMPARE(afterCut.generation,beforeCut.generation);
    QCOMPARE(afterCut.deviceGeneration,beforeCut.deviceGeneration);
    QVERIFY(afterCut.playedDeviceFrames>beforeCut.playedDeviceFrames);
    QVERIFY(afterCut.submittedDeviceFrames>beforeCut.submittedDeviceFrames);
    QVERIFY(afterCut.peakBeforeLimit>0 && nonzeroPcm(afterCut.lastAcceptedPcm));
    qInfo("Odtwarzanie przez S: przed pos=%lld played=%lld po pos=%lld played=%lld, generation=%llu",
          static_cast<long long>(beforeCut.positionUs),static_cast<long long>(beforeCut.playedDeviceFrames),
          static_cast<long long>(afterCut.positionUs),static_cast<long long>(afterCut.playedDeviceFrames),static_cast<unsigned long long>(afterCut.generation));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(),10000);
    QCOMPARE(controller->projectFrameIndex(),qint64(59)); QCOMPARE(controller->sourceFrameIndex(),qint64(89)); QCOMPARE(number(controller->previewImage()),90);
    QVERIFY(playback.elapsed()>=1500 && playback.elapsed()<10000);
    QVERIFY(screenshot(window,dir,QStringLiteral("koniec-odtwarzania.png")));
    qInfo().noquote() << "Zakres 31-90, S przy klatce 61, kroki 60/61, calosc ms=" << playback.elapsed() << "; zrzuty:" << dir;
    window->close();
}

QTEST_MAIN(PlaybackStageTest)
#include "tst_playback_stage.moc"
