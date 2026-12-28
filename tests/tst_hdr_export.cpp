#include "ExportTestSupport.h"
#include "export/VerifyOutput.h"
#include "render/HdrFrame.h"
#include "core/Cue.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/SourceModel.h"
#include "cache/CacheStore.h"
#include "preview/TimelineMedia.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QCryptographicHash>
#include <QGuiApplication>
#include <QSet>
#include <QStandardPaths>

using namespace montaz;
using namespace montaz::exporting;

namespace {
QString makeDir()
{
    const auto dir = QDir(QString::fromUtf8(HDR_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    need(QDir().mkpath(dir), QStringLiteral("Cannot create HDR test directory"));
    return dir;
}
QString makeHdr(const QString &dir, const QString &transfer)
{
    const auto file = QDir(dir).filePath(transfer + ".mp4");
    const QString filter = "nullsrc=s=1024x256:r=30:d=2,format=yuv420p10le,geq=lum='if(lt(Y,192),64+876*X/1023,if(lt(X,256),250,if(lt(X,512),500,if(lt(X,768),700,850))))':cb='if(lt(Y,96),512,if(lt(X,128),300,if(lt(X,256),700,512)))':cr='if(lt(Y,96),512,if(lt(X,128),700,if(lt(X,256),300,512)))'";
    process(QString::fromUtf8(FFMPEG_PATH), {"-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i", filter,
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=2", "-t", "2", "-c:v", "libx265",
        "-preset", "ultrafast", "-x265-params", QStringLiteral("lossless=1:pools=1:frame-threads=1:log-level=error:colorprim=bt2020:transfer=%1:colormatrix=bt2020nc").arg(transfer == QStringLiteral("smpte2084") ? 16 : 18), "-pix_fmt", "yuv420p10le",
        "-color_primaries", "bt2020", "-color_trc", transfer, "-colorspace", "bt2020nc", "-color_range", "tv",
        "-tag:v", "hvc1", "-c:a", "aac", "-ac", "2", file}, dir + "/generate-" + transfer + ".txt");
    return file;
}
void inspect(const QString &file, const QString &dir, const QString &transfer, int width, int height, int frames)
{
    const auto data = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-count_frames", "-show_streams", "-of", "json", file}, dir + "/probe.txt");
    const auto streams = QJsonDocument::fromJson(data).object().value("streams").toArray();
    int video = 0, audio = 0;
    for (const auto &entry : streams) {
        const auto stream = entry.toObject();
        if (stream.value("codec_type").toString() == "video") {
            ++video;
            need(stream.value("codec_name").toString() == "hevc" && stream.value("codec_tag_string").toString() == "hvc1", "Invalid HEVC tag");
            need(stream.value("profile").toString() == "Main 10" && stream.value("pix_fmt").toString() == "yuv420p10le", "Not Main10");
            need(stream.value("color_primaries").toString() == "bt2020" && stream.value("color_space").toString() == "bt2020nc"
                && stream.value("color_transfer").toString() == transfer && stream.value("color_range").toString() == "tv", "Incorrect HDR signaling");
            need(stream.value("width").toInt() == width && stream.value("height").toInt() == height
                && stream.value("nb_read_frames").toString().toInt() == frames, "Incorrect HDR geometry or frame count");
        } else if (stream.value("codec_type").toString() == "audio") {
            ++audio;
            need(stream.value("codec_name").toString() == "aac" && std::abs(stream.value("duration").toString().toDouble() - frames / 30.0) < .05, "Invalid AAC duration");
        }
    }
    need(video == 1 && audio == 1, "Missing output streams");
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", file, "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, dir + "/decode.txt");
    const auto raw = process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-i", file, "-frames:v", "1", "-pix_fmt", "yuv420p10le", "-f", "rawvideo", "-"}, dir + "/frame.txt");
    need(raw.size() >= width * height * 2, "Incomplete raw frame");
    QSet<int> levels;
    const auto *pixels = reinterpret_cast<const unsigned char *>(raw.constData());
    for (int x = 0; x < width; ++x) {
        const int offset = 2 * (height / 4 * width + x);
        levels.insert(int(pixels[offset]) | int(pixels[offset + 1]) << 8);
    }
    const int chromaWidth = width / 2;
    const int chromaHeight = height / 2;
    need(raw.size() >= width * height * 3, "Incomplete chroma planes");
    const auto sample = [&](int plane, int x, int y) {
        const int offset = 2 * (width * height + plane * chromaWidth * chromaHeight + y * chromaWidth + x);
        return int(pixels[offset]) | int(pixels[offset + 1]) << 8;
    };
    const int cbLeft = sample(0, chromaWidth / 8, chromaHeight * 7 / 8);
    const int crLeft = sample(1, chromaWidth / 8, chromaHeight * 7 / 8);
    const int cbRight = sample(0, chromaWidth * 3 / 8, chromaHeight * 7 / 8);
    const int crRight = sample(1, chromaWidth * 3 / 8, chromaHeight * 7 / 8);
    qInfo() << "R27 chroma Cb/Cr" << cbLeft << crLeft << cbRight << crRight;
    need(std::abs(cbLeft - 402) < 40 && std::abs(crLeft - 680) < 40
        && std::abs(cbRight - 689) < 40 && std::abs(crRight - 310) < 40,
        "Incorrect chroma color fields");
    qInfo() << "R27 distinct 10-bit luma levels" << levels.size() << "transfer" << transfer;
    need(levels.size() > 256, "10-bit gradient collapsed to 8 bits");
}
}

class HdrExportTest : public QObject {
    Q_OBJECT
private slots:
    void preservePqAndHlg();
    void rejectMixed();
    void rejectInvalidHdr();
    void hdrCaptions();
    void sdrPreviewAndExport();
    void windowWorkflow();
};

void HdrExportTest::preservePqAndHlg()
{
    try {
        const auto base = makeDir();
        for (const auto &transfer : {QStringLiteral("smpte2084"), QStringLiteral("arib-std-b67")}) {
            const auto dir = QDir(base).filePath(transfer);
            QVERIFY(QDir().mkpath(dir));
            const auto input = makeHdr(dir, transfer);
            const auto original = QDir(dir).filePath("original"); QVERIFY(QDir().mkpath(original));
            inspect(input, original, transfer, 1024, 256, 60);
            media::VideoReader inputReader;
            QVERIFY(bool(inputReader.open(path(input))));
            const auto first = inputReader.next();
            QVERIFY(first.frame && first.frame->image);
            const auto decodedSource = source(input);
            const auto videoStream = std::find_if(decodedSource.streams.begin(), decodedSource.streams.end(),
                [](const auto &stream) { return stream.kind == core::StreamKind::Video; });
            QVERIFY(videoStream != decodedSource.streams.end());
            core::Profile nativeProfile;
            nativeProfile.width = 1024; nativeProfile.height = 256;
            const auto kind = transfer == QStringLiteral("smpte2084") ? core::HdrTransfer::Pq : core::HdrTransfer::Hlg;
            const auto uncompressed = render::renderHdrFrame(first.frame->image.get(), *videoStream, nativeProfile, 0, kind, {});
            QVERIFY(uncompressed);
            QSet<int> nativeLevels;
            const AVFrame &reference = *first.frame->image;
            for (int plane = 0; plane < 3; ++plane) {
                const int width = plane == 0 ? 1024 : 512;
                const int height = plane == 0 ? 256 : 128;
                for (int y = 0; y < height; ++y) {
                    const auto *before = reference.data[plane] + y * reference.linesize[plane];
                    const auto *after = uncompressed->data[plane] + y * uncompressed->linesize[plane];
                    QVERIFY2(std::memcmp(before, after, width * 2) == 0, "HDR pre-encoder samples differ from input");
                    if (plane == 0 && y == 64) {
                        for (int x = 0; x < width; ++x)
                            nativeLevels.insert(int(after[x * 2]) | (int(after[x * 2 + 1]) << 8));
                    }
                }
            }
            QCOMPARE(nativeLevels.size(), 877);
            qInfo() << "R27 native pre-encoder exact YUV, distinct levels" << transfer << nativeLevels.size();
            const auto hdrSource = source(input);
            auto project = append(append(core::Project{}, hdrSource), hdrSource);
            project.profile.width = 1280; project.profile.height = 320;
            RenderSettings settings;
            settings.mode = RenderMode::FullRender;
            settings.encoder.preference = EncoderPreference::Cpu;
            settings.encoder.codec = VideoCodec::Hevc;
            settings.preserveHdr = true;
            const auto output = QDir(dir).filePath("output.mp4");
            const auto result = RenderJob(project, settings).run(path(output), [&](const auto &f, const auto &r) { return verifyOutput(f, project.profile, r); });
            QCOMPARE(result.videoFrames, qint64(120));
            QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
            const auto inspected = QDir(dir).filePath("output-inspection"); QVERIFY(QDir().mkpath(inspected));
            inspect(output, inspected, transfer, 1280, 320, 120);
        }
        qInfo().noquote() << "R27 HDR evidence:" << base;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HdrExportTest::rejectMixed()
{
    try {
        const auto dir = makeDir();
        const auto pq = makeHdr(dir, QStringLiteral("smpte2084"));
        const auto hlg = makeHdr(dir, QStringLiteral("arib-std-b67"));
        auto project = append(append(core::Project{}, source(pq)), source(hlg));
        RenderSettings settings; settings.mode = RenderMode::FullRender;
        settings.encoder.preference = EncoderPreference::Cpu; settings.encoder.codec = VideoCodec::Hevc; settings.preserveHdr = true;
        const auto output = QDir(dir).filePath("mixed.mp4");
        bool rejected = false;
        try { const auto result = RenderJob(project, settings).run(path(output), [&](const auto &f, const auto &r) { return verifyOutput(f, project.profile, r); }); Q_UNUSED(result); }
        catch (const std::exception &e) { rejected = true; qInfo() << "R27 mixed HDR rejected:" << e.what(); }
        QVERIFY(rejected); QVERIFY(!QFile::exists(output)); QVERIFY(QFile::exists(pq)); QVERIFY(QFile::exists(hlg));
        qInfo().noquote() << "R27 mixed evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HdrExportTest::rejectInvalidHdr()
{
    try {
        const auto dir = makeDir();
        const auto pq = makeHdr(dir, QStringLiteral("smpte2084"));
        const auto hdr = append(core::Project{}, source(pq));
        auto effected = hdr;
        for (auto &clip : effected.clips) if (clip.track == core::TrackKind::Video) clip.effects.brightness = .2;
        QFile sourceFile(pq); QVERIFY(sourceFile.open(QIODevice::ReadOnly));
        const auto initialHash = QCryptographicHash::hash(sourceFile.readAll(), QCryptographicHash::Sha256); sourceFile.close();
        const auto sdr = append(core::Project{}, source(fixture("A.mp4")));
        for (int scenario = 0; scenario < 5; ++scenario) {
            RenderSettings settings; settings.mode = RenderMode::FullRender;
            settings.encoder.preference = EncoderPreference::Cpu;
            settings.encoder.codec = scenario == 0 ? VideoCodec::H264 : VideoCodec::Hevc;
            settings.preserveHdr = true;
            if (scenario == 2 || scenario == 3) settings.encoder.preference = EncoderPreference::Nvidia;
            if (scenario == 3) settings.tryD3D11Nvenc = true;
            const auto &project = scenario == 1 ? sdr : scenario == 4 ? effected : hdr;
            const auto output = QDir(dir).filePath(QStringLiteral("invalid-%1.mp4").arg(scenario));
            bool rejected = false;
            try {
                const auto result = RenderJob(project, settings).run(path(output), [&](const auto &f, const auto &r) { return verifyOutput(f, project.profile, r); });
                Q_UNUSED(result);
            } catch (const std::exception &e) {
                rejected = true;
                qInfo() << "R27 invalid HDR scenario" << scenario << "rejected:" << e.what();
            }
            QVERIFY(rejected); QVERIFY(!QFile::exists(output));
        }
        QVERIFY(QFile::exists(pq));
    } catch (const std::exception &e) { QFAIL(e.what()); }
}
void HdrExportTest::hdrCaptions()
{
    try {
        const auto dir = makeDir();
        const auto input = makeHdr(dir, QStringLiteral("smpte2084"));
        auto project = append(core::Project{}, source(input));
        project.profile.width = 1024; project.profile.height = 256;
        core::CaptionStyle style;
        const auto added = core::addCue(project, 300000, "R27 HDR caption", 1000000, style);
        QVERIFY(added.project.has_value());
        project = *added.project;
        RenderSettings settings; settings.mode = RenderMode::FullRender;
        settings.encoder.preference = EncoderPreference::Cpu;
        settings.encoder.codec = VideoCodec::Hevc; settings.preserveHdr = true;
        settings.captions = CaptionMode::BurnIn;
        const auto denied = QDir(dir).filePath("burn-in.mp4");
        bool rejected = false;
        try {
            const auto result = RenderJob(project, settings).run(path(denied), [&](const auto &f, const auto &r) { return verifyOutput(f, project.profile, r); });
            Q_UNUSED(result);
        } catch (const std::exception &e) {
            rejected = true;
            qInfo() << "R27 HDR burn-in refused:" << e.what();
        }
        QVERIFY(rejected); QVERIFY(!QFile::exists(denied));
        settings.captions = CaptionMode::SeparateSrt;
        const auto output = QDir(dir).filePath("with-srt.mp4");
        const auto result = RenderJob(project, settings).run(path(output), [&](const auto &f, const auto &r) { return verifyOutput(f, project.profile, r); });
        QVERIFY(result.srtPath.has_value());
        QFile srt(QDir(dir).filePath("with-srt.srt")); QVERIFY(srt.open(QIODevice::ReadOnly));
        QVERIFY(srt.readAll().contains("R27 HDR caption"));
        const auto inspection = QDir(dir).filePath("srt-inspection"); QVERIFY(QDir().mkpath(inspection));
        inspect(output, inspection, QStringLiteral("smpte2084"), 1024, 256, 60);
        qInfo().noquote() << "R27 HDR captions evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}
void HdrExportTest::sdrPreviewAndExport()
{
    try {
        const auto base = makeDir();
        for (const auto &transfer : {QStringLiteral("smpte2084"), QStringLiteral("arib-std-b67")}) {
            const auto dir = QDir(base).filePath(transfer); QVERIFY(QDir().mkpath(dir));
            const auto input = makeHdr(dir, transfer);
            app::EditorController editor;
            cache::CacheStore::Options cache;
            cache.directory = QDir(dir).filePath("cache"); cache.limitBytes = 500000000;
            editor.timelineMedia()->configureDiskCache(cache, false);
            editor.importUrls({QUrl::fromLocalFile(input)});
            QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
            QCOMPARE(editor.sourceModel()->rowCount(), 1);
            const auto id = editor.sourceModel()->data(editor.sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
            QVERIFY(editor.appendSource(id));
            QVERIFY(editor.setProjectProfile(1024, 256, 30, 1, false));
            editor.showFilm(); QVERIFY(editor.requestPreview(1000000));
            QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
                && editor.frameGeneration() == editor.requestGeneration(), 30000);
            const QImage preview = editor.previewImage().copy();
            QVERIFY(!preview.isNull());
            const auto project = editor.project();
            RenderSettings settings; settings.mode = RenderMode::FullRender;
            settings.encoder.preference = EncoderPreference::Cpu;
            const auto output = QDir(dir).filePath("sdr.mp4");
            const auto result = RenderJob(project, settings).run(path(output), [&](const auto &f, const auto &r) { return verifyOutput(f, project.profile, r); });
            QCOMPARE(result.videoFrames, qint64(60));
            media::VideoReader reader; QVERIFY(bool(reader.open(path(output))));
            auto frame = reader.seekByIndex(30); QVERIFY(frame.frame.has_value());
            const auto rgb = render::renderCpuFrame(*frame.frame, 1024, 256);
            const QImage rendered(rgb.pixels.data(), rgb.width, rgb.height, rgb.stride, QImage::Format_ARGB32);
            const auto dark = preview.pixelColor(128, 64), bright = preview.pixelColor(850, 64);
            QVERIFY(bright.red() > dark.red() + 10);
            for (const auto &point : {QPoint(128, 64), QPoint(512, 64), QPoint(850, 64), QPoint(128, 224), QPoint(384, 224)}) {
                const auto a = preview.pixelColor(point), b = rendered.pixelColor(point);
                qInfo() << "R27 SDR preview/export" << transfer << point << a << b;
                QVERIFY(std::abs(a.red() - b.red()) <= 20 && std::abs(a.green() - b.green()) <= 20 && std::abs(a.blue() - b.blue()) <= 20);
            }
            process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", output, "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, dir + "/sdr-decode.txt");
        }
        qInfo().noquote() << "R27 SDR comparison:" << base;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}
void HdrExportTest::windowWorkflow()
{
    try {
        const auto dir = makeDir();
        const auto input = makeHdr(dir, QStringLiteral("smpte2084"));
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
        auto *editor = window->findChild<app::EditorController *>();
        auto *exporter = window->findChild<app::ExportController *>(QStringLiteral("exportController"));
        QVERIFY(editor && exporter);
        cache::CacheStore::Options cache;
        cache.directory = QDir(dir).filePath("cache"); cache.limitBytes = 500000000;
        editor->timelineMedia()->configureDiskCache(cache, false);
        editor->importUrls({QUrl::fromLocalFile(input)});
        QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
        QCOMPARE(editor->sourceModel()->rowCount(), 1);
        const auto id = editor->sourceModel()->data(editor->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
        QVERIFY(editor->appendSource(id));
        QVERIFY(editor->setProjectProfile(1024, 256, 30, 1, false));
        editor->showFilm(); QVERIFY(editor->requestPreview(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
            && editor->frameGeneration() == editor->requestGeneration(), 30000);
        auto *selector = window->findChild<QQuickItem *>(QStringLiteral("exportCodecSelector"));
        QVERIFY(selector && selector->isVisible() && selector->isEnabled());
        const auto center = selector->mapToScene(QPointF(selector->width() / 2, selector->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
        QTest::keyClick(window, Qt::Key_End); QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(exporter->codecChoice(), app::ExportController::HevcHdr, 5000);
        const auto screenshot = QDir(dir).filePath(QStringLiteral("R27-hdr-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(screenshot));
        qInfo().noquote() << "R27 UI screenshot:" << screenshot;
        const auto output = QDir(dir).filePath("queue-hdr.mp4");
        exporter->setEncoderChoice(app::ExportController::Cpu);
        QVERIFY(exporter->enqueue(editor, QUrl::fromLocalFile(output), {}, {}));
        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier | Qt::ShiftModifier);
        auto *queue = window->findChild<QObject *>(QStringLiteral("exportQueueDialog"));
        QVERIFY(queue);
        QTRY_VERIFY_WITH_TIMEOUT(queue->property("visible").toBool(), 5000);
        auto *queueSelector = window->findChild<QQuickItem *>(QStringLiteral("queueCodecSelector"));
        auto *queueList = window->findChild<QQuickItem *>(QStringLiteral("queueList"));
        QVERIFY(queueSelector && queueList && queueSelector->isVisible());
        QCOMPARE(queueSelector->property("currentText").toString(), QStringLiteral("HEVC HDR"));
        QTest::qWait(300);
        const auto queueShot = QDir(dir).filePath(QStringLiteral("R27-hdr-queue-%1.png").arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(queueShot));
        qInfo().noquote() << "R27 HDR queue screenshot:" << queueShot;
        QQuickItem *codecLabel = nullptr;
        const auto findCodec = [&](const auto &self, QQuickItem *root) -> void {
            if (root->property("text").toString() == QStringLiteral("HEVC HDR")) codecLabel = root;
            for (auto *child : root->childItems()) self(self, child);
        };
        findCodec(findCodec, queueList);
        QVERIFY(codecLabel);
        qInfo() << "R27 list codec width/implicitWidth" << codecLabel->width() << codecLabel->implicitWidth();
        QVERIFY2(codecLabel->width() >= codecLabel->implicitWidth(), "HDR codec label is clipped in queue list");
        auto *queueClose = window->findChild<QQuickItem *>(QStringLiteral("queueClose"));
        QVERIFY(queueClose && queueClose->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
            queueClose->mapToScene(QPointF(queueClose->width() / 2, queueClose->height() / 2)).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!queue->property("visible").toBool(), 5000);
        exporter->startQueue();
        QTRY_VERIFY_WITH_TIMEOUT(!exporter->queueRunning(), 180000);
        QCOMPARE(exporter->queueItems().size(), 1);
        QCOMPARE(exporter->queueItems().first().toMap().value("state").toString(), QStringLiteral("succeeded"));
        const auto inspection = QDir(dir).filePath("queue-inspection"); QVERIFY(QDir().mkpath(inspection));
        const auto &profile = editor->project().profile;
        inspect(output, inspection, QStringLiteral("smpte2084"), profile.width, profile.height, 60);
    } catch (const std::exception &e) { QFAIL(e.what()); }
}
int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    HdrExportTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_hdr_export.moc"
