#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "core/Time.h"
#include "media/FrameIndex.h"
#include "preview/PreviewItem.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSet>
#include <QTest>
#include <QTextStream>
#include <QUrl>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <numeric>
#include <random>
#include <stdexcept>
#include <tuple>
#include <vector>

using namespace montaz;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void writeNew(const QString& path, const QByteArray& data) {
    QFile f(path); require(f.open(QIODevice::WriteOnly | QIODevice::NewOnly), "Cannot create output");
    require(f.write(data) == data.size(), "Cannot write output");
}
int imageNumber(const QImage& image, int width, int height) {
    if (image.width() != width || image.height() != height) return -1;
    int n = 0;
    for (int bit = 0; bit < 11; ++bit) {
        int sum = 0;
        for (int y = 116; y < 125; ++y) for (int x = 32 + 48*bit; x < 41 + 48*bit; ++x)
            sum += image.pixelColor(x, y).red();
        const int mean = sum / 81;
        if (mean > 180) n |= 1 << bit;
        else if (mean > 75) return -1;
    }
    return n;
}
template<class Predicate> bool waitFor(Predicate predicate, int timeoutMs) {
    QElapsedTimer timer; timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) QTest::qWait(2);
    return predicate();
}
}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    try {
        require(argc == 4, "Usage: bench_preview RUN SIZE TRIAL");
        const QString run = QDir::cleanPath(QString::fromLocal8Bit(argv[1]));
        const QString size = QString::fromLocal8Bit(argv[2]);
        const QString trial = QDir::cleanPath(QString::fromLocal8Bit(argv[3]));
        require(QDir::isAbsolutePath(run) && QDir::isAbsolutePath(trial), "Paths must be absolute");
        require(QFileInfo(run).isDir() && QFileInfo(trial).isDir(), "Missing directory");
        require(QFileInfo(trial).canonicalPath() == QFileInfo(run).canonicalFilePath(), "Trial must be a direct child of run");
        require(QDir(trial).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty(), "Trial must be empty");
        require(size == "1080p60" || size == "4k30", "Invalid size");
        const int width = size == "1080p60" ? 1920 : 3840;
        const int height = size == "1080p60" ? 1080 : 2160;
        const int fps = size == "1080p60" ? 60 : 30;
        const int count = fps * 15, perSegment = count / 2;
        const QString first = QDir(run).filePath(size + "-0.mp4");
        const QString second = QDir(run).filePath(size + "-1.mp4");
        require(QFileInfo::exists(first) && QFileInfo::exists(second), "Missing fixtures");
        media::FrameIndex indexA(std::filesystem::path(first.toStdWString()));
        media::FrameIndex indexB(std::filesystem::path(second.toStdWString()));
        require(waitFor([&] { const auto a=indexA.progress(), b=indexB.progress();
            return (a.status==media::VideoReadStatus::EndOfStream || a.status==media::VideoReadStatus::Error)
                && (b.status==media::VideoReadStatus::EndOfStream || b.status==media::VideoReadStatus::Error); }, 180000), "Index timed out");
        require(indexA.progress().status == media::VideoReadStatus::EndOfStream && indexB.progress().status == media::VideoReadStatus::EndOfStream,
                "Index scan failed");
        require(indexA.progress().indexedFrames == static_cast<unsigned>(perSegment) && indexB.progress().indexedFrames == static_cast<unsigned>(perSegment), "Wrong indexed frame count");
        QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        require(engine.rootObjects().size() == 1, "Cannot load window");
        auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); require(window, "No window");
        window->resize(1100,700); require(QTest::qWaitForWindowExposed(window,10000), "Window not exposed");
        require(QSGRendererInterface::isApiRhiBased(window->rendererInterface()->graphicsApi()), "Qt Quick is not using QRhi");
        auto* controller=window->findChild<app::EditorController*>();
        auto* view=window->findChild<preview::PreviewItem*>(QStringLiteral("previewItem")); require(controller && view, "Missing preview controller");
        controller->importUrls({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
        require(waitFor([&]{return !controller->importing();}, 120000), "Import timed out");
        auto* model=controller->sourceModel(); require(model->rowCount()==2, "Wrong import count");
        QString ids[2];
        for(int i=0;i<2;++i) {
            require(model->data(model->index(i,0),app::SourceModel::StatusRole).toInt()==int(app::SourceModel::Ready), "Import failed");
            ids[i]=model->data(model->index(i,0),app::SourceModel::SourceIdRole).toString();
            require(controller->appendSource(ids[i]), "Append failed");
        }
        require(controller->timelineDurationUs()==15000000, "Timeline is not 15 seconds");
        const auto revision=controller->documentRevision();
        require(controller->project().profile.width==width && controller->project().profile.height==height
             && controller->project().profile.fpsNum==fps && controller->project().profile.fpsDen==1, "Profile mismatch");
        require(!window->grabWindow().isNull(), "Cannot grab window");
        bool seeking=false, got=false, playingMeasurement=false;
        int target=-1, resultNumber=-1; quint64 generation=0; double latency=0;
        QString signalError; QByteArray playbackCsv("project_index,source_index,source_id,generation,revision,number,pixels_verified,offset_audio_ms,offset_first_swap_ms,in_audio_window\n");
        QSet<qint64> uniqueWithin, uniqueLate, uniqueEarly, uniqueVerified;
        std::optional<diagnostics::MetricsClock::time_point> firstSwap;
        std::optional<diagnostics::MetricsClock::time_point> audioStart;
        struct PresentationRow { diagnostics::PreviewPresentation presentation; int number; bool pixelsVerified; };
        std::vector<PresentationRow> playbackRows;
        int stalePixels=0, playbackPresentations=0;
        using ImageKey = std::tuple<quint64, quint64, qint64>;
        std::map<ImageKey, int> sampledNumbers;
        QObject::connect(view, &preview::PreviewItem::frameChanged, window, [&] {
            const auto idx=controller->projectFrameIndex();
            if (idx >= 0 && view->frameRevision() == revision)
                sampledNumbers[{view->frameRevision(),view->frameGeneration(),idx}] = imageNumber(view->image(),width,height);
        });
        QObject::connect(controller, &app::EditorController::previewPresented, window,
          [&](const diagnostics::PreviewPresentation& p) {
            if (p.frame.revision!=revision || p.frame.sourcePreview || p.frame.projectIndex<0) return;
            const int idx=int(p.frame.projectIndex), segment=idx/perSegment;
            if (segment<0 || segment>1 || p.frame.sourceId!=ids[segment].toUtf8()
                || p.frame.sourceIndex!=idx%perSegment) { signalError=QStringLiteral("Presentation identity mismatch"); return; }
            const auto sample=sampledNumbers.find({p.frame.revision,p.frame.generation,p.frame.projectIndex});
            const bool imageCurrent=sample!=sampledNumbers.end();
            const int number=imageCurrent ? sample->second : -1;
            if (imageCurrent && number!=idx+1) { signalError=QStringLiteral("Presented pixels disagree with identity"); return; }
            if (seeking && p.frame.generation==generation && idx==target) {
                if (!imageCurrent || !p.requestToPresentation) { signalError=QStringLiteral("Seek presentation image/stamp missing"); return; }
                got=true; resultNumber=number;
                latency=std::chrono::duration<double,std::milli>(*p.requestToPresentation).count();
            }
            if (playingMeasurement && p.playbackSession!=0) {
                if (!firstSwap) firstSwap=p.swappedAt;
                ++playbackPresentations;
                if (!imageCurrent) ++stalePixels;
                playbackRows.push_back({p,number,imageCurrent});
            }
          });
        const auto seek = [&](int idx) {
            target=idx; got=false; resultNumber=-1; seeking=true;
            const qint64 us=core::frameStartUs(idx,core::Rate(fps,1))+(idx ? 1 : 0);
            require(controller->requestPreview(us), "Seek rejected"); generation=controller->requestGeneration();
            require(waitFor([&]{return got || !signalError.isEmpty();},120000), "Seek presentation timed out");
            require(signalError.isEmpty(), qPrintable(signalError));
            require(got && resultNumber==idx+1 && latency>=0, "Incorrect seek"); seeking=false;
        };
        seek(perSegment-1); seek(count-1);
        QTest::qWait(150); require(window->grabWindow().save(QDir(trial).filePath("window.png")), "Screenshot failed");
        for(int i=0;i<8;++i) seek((i*107+19)%count);
        seek(0);
        require(controller->play(), "Playback warm-up rejected");
        require(waitFor([&]{return controller->audioDiagnostics().playedDeviceFrames > 20000;},30000), "Audio warm-up failed");
        controller->pause(); QTest::qWait(100);
        QByteArray seekCsv("target_index,expected_number,actual_number,latency_ms\n"); std::vector<double> times;
        std::vector<int> targets(count); std::iota(targets.begin(),targets.end(),0);
        std::mt19937 rng(0x543332u); std::shuffle(targets.begin(),targets.end(),rng);
        for(int i=0;i<100;++i) { const int idx=targets[i]; seek(idx); times.push_back(latency);
            seekCsv+=QByteArray::number(idx)+','+QByteArray::number(idx+1)+','+QByteArray::number(resultNumber)+','+QByteArray::number(latency,'f',3)+'\n'; }
        writeNew(QDir(trial).filePath("seeks.csv"),seekCsv);
        std::sort(times.begin(),times.end());
        seek(0); QTest::qWait(100);
        const auto before=controller->previewMetrics();
        playingMeasurement=true; require(controller->play(), "Playback rejected");
        require(waitFor([&]{return firstSwap.has_value() || !signalError.isEmpty();},30000), "Playback did not present first frame");
        require(signalError.isEmpty(),qPrintable(signalError));
        require(firstSwap.has_value(), "Playback presentation missing");
        require(waitFor([&]{
            const auto d=controller->audioDiagnostics();
            if (!audioStart && d.playedDeviceFrames>0) {
                audioStart=diagnostics::MetricsClock::now()-std::chrono::microseconds(d.positionUs);
            }
            return !controller->playing() || !signalError.isEmpty();
        },45000), "Playback did not finish");
        const auto audio=controller->audioDiagnostics();
        const double playbackElapsedMs=std::chrono::duration<double,std::milli>(diagnostics::MetricsClock::now()-*firstSwap).count();
        // Presentation of the final image may follow the end of playback. Keep it separate.
        QTest::qWait(500); controller->pause(); QTest::qWait(100);
        const auto after=controller->previewMetrics();
        playingMeasurement=false;
        require(signalError.isEmpty(),qPrintable(signalError));
        require(audioStart.has_value(), "Audio clock start was not observed");
        QSet<qint64> firstSwapWindow;
        int eventsBeforeAudio=0;
        for (const auto& row : playbackRows) {
            const auto& p=row.presentation; const auto idx=p.frame.projectIndex;
            const double ms=std::chrono::duration<double,std::milli>(p.swappedAt-*audioStart).count();
            const double sinceFirst=std::chrono::duration<double,std::milli>(p.swappedAt-*firstSwap).count();
            if (sinceFirst>=0 && sinceFirst<15000.0) firstSwapWindow.insert(idx);
            const bool within=ms>=0 && ms<15000.0;
            if (within) { uniqueWithin.insert(idx); if (row.pixelsVerified) uniqueVerified.insert(idx); }
            else if (ms>=15000.0) uniqueLate.insert(idx);
            else { uniqueEarly.insert(idx); ++eventsBeforeAudio; }
            playbackCsv+=QByteArray::number(idx)+','+QByteArray::number(p.frame.sourceIndex)+','+p.frame.sourceId+','
                +QByteArray::number(p.frame.generation)+','+QByteArray::number(p.frame.revision)+','+QByteArray::number(row.number)+','
                +QByteArray::number(row.pixelsVerified?1:0)+','+QByteArray::number(ms,'f',3)+','+QByteArray::number(sinceFirst,'f',3)+','+QByteArray::number(within?1:0)+'\n';
        }
        require(firstSwap.has_value() && !uniqueWithin.isEmpty(), "No presented playback images");
        require(audio.submittedDeviceFrames>0 && audio.playedDeviceFrames>0, "No real audio playback");
        require(!after.playbackFramePending, "Last playback slot remains open");
        writeNew(QDir(trial).filePath("playback.csv"),playbackCsv);
        auto lateOnly=uniqueLate; lateOnly.subtract(uniqueWithin);
        auto ever=uniqueWithin; ever.unite(uniqueLate); ever.unite(uniqueEarly);
        const auto expected=after.expectedPlaybackFrames-before.expectedPlaybackFrames;
        const auto skipped=after.skippedPlaybackFrames-before.skippedPlaybackFrames;
        QJsonObject json{{"size",size},{"width",width},{"height",height},{"fps",fps},{"duration_seconds",15},{"playback_elapsed_ms_from_first_swap",playbackElapsedMs},
            {"audio_start_minus_first_swap_ms",std::chrono::duration<double,std::milli>(*audioStart-*firstSwap).count()},
            {"audio_sample_rate",audio.deviceFormat.sampleRate()},
            {"first_swap_window_unique",firstSwapWindow.size()}, {"first_swap_window_fps",firstSwapWindow.size()/15.0},
            {"seek_count",100},{"seek_p95_ms",times.at(94)},{"seek_median_ms",(times[49]+times[50])/2},
            {"expected_intervals",double(expected)},{"intervals_missed",double(skipped)},
            {"presented_unique_within_15s",uniqueWithin.size()},{"presented_unique_fps",uniqueWithin.size()/15.0},
            {"never_presented_within_15s",count-uniqueWithin.size()}, {"late_unique",uniqueLate.size()},
            {"first_presented_late",lateOnly.size()}, {"presented_before_audio",uniqueEarly.size()}, {"presentation_events_before_audio",eventsBeforeAudio}, {"never_presented_even_late",count-ever.size()},
            {"pixel_verified_unique_within_15s",uniqueVerified.size()}, {"pixel_snapshot_stale",stalePixels},
            {"presentation_events",playbackPresentations},{"audio_submitted_frames",double(audio.submittedDeviceFrames)},
            {"audio_played_frames",double(audio.playedDeviceFrames)}, {"graphics_api",int(window->rendererInterface()->graphicsApi())},
            {"index_a",int(indexA.progress().indexedFrames)},{"index_b",int(indexB.progress().indexedFrames)}};
        writeNew(QDir(trial).filePath("preview.json"),QJsonDocument(json).toJson(QJsonDocument::Indented));
        qInfo().noquote()<<QJsonDocument(json).toJson(QJsonDocument::Compact); window->close(); return 0;
    } catch (const std::exception& e) { qCritical("bench_preview: %s",e.what()); return 1; }
}
