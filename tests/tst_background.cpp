#include "app/ClipModel.h"
#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/BackgroundRemoval.h"
#include "render/CpuFrame.h"
#include "storage/ProjectJson.h"
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <limits>
#include <dxgi1_2.h>
#include <wrl/client.h>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

using namespace montaz;
using FramePtr = std::unique_ptr<AVFrame, void (*)(AVFrame *)>;

static FramePtr frameFromImage(const QImage &input)
{
    auto freeFrame = [](AVFrame *frame) { av_frame_free(&frame); };
    FramePtr frame(av_frame_alloc(), freeFrame);
    if (!frame) return frame;
    const auto image = input.convertToFormat(QImage::Format_ARGB32);
    frame->format = AV_PIX_FMT_BGRA;
    frame->width = image.width();
    frame->height = image.height();
    frame->alpha_mode = AVALPHA_MODE_STRAIGHT;
    if (av_frame_get_buffer(frame.get(), 32) < 0) return FramePtr(nullptr, freeFrame);
    for (int y = 0; y < image.height(); ++y)
        std::copy_n(image.constScanLine(y), image.width() * 4, frame->data[0] + y * frame->linesize[0]);
    return frame;
}

static int alphaAt(const AVFrame &frame, int x, int y)
{
    return frame.data[0][y * frame.linesize[0] + 4 * x + 3];
}

static QString sourceId(app::EditorController &editor, int row)
{
    return editor.sourceModel()->data(editor.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
}

class BackgroundTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void colorAlpha();
    void personStatic();
    void personEditorStill();
    void personSyntheticExport();
    void missingDependencyWorker();
    void missingDependency();
    void editing();
    void layeredExport();
    void mainTrackExport();
    void nvencExport();
    void windowWorkflow();
private:
    QString dir_, video_, base_, overlay_;
};

void BackgroundTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(BACKGROUND_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    base_ = QDir(dir_).filePath("base.png");
    overlay_ = QDir(dir_).filePath("alpha.png");
    QImage base(320, 180, QImage::Format_ARGB32);
    base.fill(QColor(0, 0, 240));
    QVERIFY(base.save(base_));
    QImage overlay(320, 180, QImage::Format_ARGB32);
    overlay.fill(Qt::transparent);
    { QPainter painter(&overlay); painter.fillRect(QRect(220, 20, 70, 60), QColor(240, 240, 0, 128)); }
    QVERIFY(overlay.save(overlay_));
    for (int n = 0; n < 60; ++n) {
        QImage image(320, 180, QImage::Format_RGB32);
        image.fill(QColor(0, 240, 0));
        QPainter painter(&image);
        painter.fillRect(QRect(40 + n, 45, 70, 70), QColor(240, 0, 0));
        painter.end();
        QVERIFY(image.save(QDir(dir_).filePath(QStringLiteral("frame-%1.png").arg(n, 4, 10, QLatin1Char('0')))));
    }
    video_ = QDir(dir_).filePath("greenscreen.mp4");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-framerate", "30", "-i",
        QDir(dir_).filePath("frame-%04d.png"), "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8",
        "-pix_fmt", "yuv420p", video_});
    QVERIFY(ffmpeg.waitForFinished(60000));
    QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
}

void BackgroundTest::colorAlpha()
{
    QImage input(3, 1, QImage::Format_ARGB32);
    input.setPixelColor(0, 0, QColor(0, 255, 0, 128));
    input.setPixelColor(1, 0, QColor(255, 0, 0, 128));
    input.setPixelColor(2, 0, QColor(0, 200, 0, 128));
    auto frame = frameFromImage(input);
    QVERIFY(frame);
    core::BackgroundRemoval settings;
    settings.mode = core::BackgroundMode::Color;
    settings.color = "#00FF00";
    settings.threshold = .1;
    settings.softness = .1;
    QVERIFY(render::applyBackgroundMask(*frame, settings, 1., 0.) == nullptr);
    QCOMPARE(alphaAt(*frame, 0, 0), 0);
    QCOMPARE(alphaAt(*frame, 1, 0), 128);
    QVERIFY(alphaAt(*frame, 2, 0) > 0);
    QVERIFY(alphaAt(*frame, 2, 0) < 128);
}

void BackgroundTest::personStatic()
{
    QImage astronaut(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("r18-astronaut.png"));
    QVERIFY(!astronaut.isNull());
    QCOMPARE(astronaut.size(), QSize(512, 512));
    astronaut = astronaut.convertToFormat(QImage::Format_ARGB32);
    auto translucent = astronaut.pixelColor(265, 300);
    translucent.setAlpha(128);
    astronaut.setPixelColor(265, 300, translucent);
    auto frame = frameFromImage(astronaut);
    QVERIFY(frame);
    core::BackgroundRemoval settings;
    settings.mode = core::BackgroundMode::Person;
    settings.threshold = .5;
    settings.softness = .1;
    const auto warning = render::applyBackgroundMask(*frame, settings, 1., 0.);
    QVERIFY2(warning == nullptr, warning);
    QVERIFY(alphaAt(*frame, 255, 100) > 200);
    QVERIFY(alphaAt(*frame, 265, 300) > 100 && alphaAt(*frame, 265, 300) <= 128);
    QVERIFY(alphaAt(*frame, 10, 10) < 30);
    QVERIFY(alphaAt(*frame, 495, 250) < 30);
    qInfo() << "R18 static NASA mask person/background"
            << alphaAt(*frame, 255, 100) << alphaAt(*frame, 265, 300)
            << alphaAt(*frame, 10, 10) << alphaAt(*frame, 495, 250);
}

void BackgroundTest::personEditorStill()
{
    const auto backgroundPath = QDir(dir_).filePath("person-base.png");
    QImage background(512, 512, QImage::Format_RGB32);
    background.fill(QColor(0, 0, 240));
    QVERIFY(background.save(backgroundPath));
    const auto astronautPath = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("r18-astronaut.png");
    const QImage astronaut(astronautPath);
    QVERIFY(!astronaut.isNull());
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(backgroundPath), QUrl::fromLocalFile(astronautPath)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(512, 512, 30, 1, false));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    const auto v2 = QString::fromStdString(editor.project().videoLayers[0].front().id);
    QVERIFY(editor.setBackgroundRemoval(v2, 1, "#00FF00", .5, .1));
    editor.showFilm();
    QVERIFY(editor.requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    QVERIFY2(editor.backgroundPreviewWarning().isEmpty(), qPrintable(editor.backgroundPreviewWarning()));
    const auto image = editor.previewImage();
    QVERIFY(!image.isNull());
    const auto outside = image.pixelColor(10, 10);
    const auto body = image.pixelColor(265, 300);
    const auto expected = astronaut.pixelColor(265, 300);
    QVERIFY(outside.blue() > 180 && outside.red() < 45 && outside.green() < 45);
    QVERIFY(std::abs(body.red() - expected.red()) < 35);
    QVERIFY(std::abs(body.green() - expected.green()) < 35);
    QVERIFY(std::abs(body.blue() - expected.blue()) < 35);
    qInfo() << "R18 static editor person/background sample" << body << outside;
}

void BackgroundTest::personSyntheticExport()
{
    const auto greenPath = QDir(dir_).filePath("person-empty-green.png");
    QImage green(320, 180, QImage::Format_RGB32);
    green.fill(QColor(0, 230, 0));
    QVERIFY(green.save(greenPath));
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(base_), QUrl::fromLocalFile(greenPath)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    const auto v2 = QString::fromStdString(editor.project().videoLayers[0].front().id);
    QVERIFY(editor.setBackgroundRemoval(v2, 1, "#00FF00", .5, .1));
    editor.showFilm();
    QVERIFY(editor.requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    QVERIFY2(editor.backgroundPreviewWarning().isEmpty(), qPrintable(editor.backgroundPreviewWarning()));
    const auto reference = editor.previewImage().copy();
    QVERIFY(!reference.isNull());
    const auto blue = reference.pixelColor(160, 90);
    QVERIFY(blue.blue() > 150 && blue.green() < 80);
    const auto project = editor.project();
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("person-empty.mp4");
    const auto result = exporting::RenderJob(project, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, project.profile, r); });
    QVERIFY(result.videoFrames > 0);
    QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 30) {
            const auto pixels = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(pixels.pixels.data(), pixels.width, pixels.height, pixels.stride, QImage::Format_ARGB32);
            const auto decoded = image.pixelColor(160, 90);
            QVERIFY(decoded.blue() > 140 && decoded.green() < 90);
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
}

void BackgroundTest::missingDependencyWorker()
{
    if (qEnvironmentVariableIntValue("R18_ISOLATED") == 0) QSKIP("Przypadek uruchamiany w izolowanej kopii EXE");
    QImage input(32, 32, QImage::Format_ARGB32);
    input.fill(QColor(120, 80, 30, 180));
    auto frame = frameFromImage(input);
    QVERIFY(frame);
    core::BackgroundRemoval settings;
    settings.mode = core::BackgroundMode::Person;
    const auto warning = render::applyBackgroundMask(*frame, settings, 1., 0.);
    QVERIFY(warning != nullptr);
    const auto warningText = QString::fromUtf8(warning);
    if (qEnvironmentVariableIntValue("R18_ISOLATED") == 1)
        QVERIFY(warningText.contains(QStringLiteral("Runtime"), Qt::CaseInsensitive));
    else
        QVERIFY(warningText.contains(QStringLiteral("model"), Qt::CaseInsensitive));
    QCOMPARE(alphaAt(*frame, 12, 12), 180);
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(base_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto video = std::find_if(editor.project().clips.begin(), editor.project().clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(video != editor.project().clips.end());
    const auto id = QString::fromStdString(video->id);
    QVERIFY(editor.setBackgroundRemoval(id, 1, "#00FF00", .5, .1));
    editor.showFilm();
    QVERIFY(editor.requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    QVERIFY2(!editor.backgroundPreviewWarning().isEmpty(), "Brak komunikatu o niedostępnej segmentacji");
    qInfo().noquote() << "R18 missing dependency preview:" << editor.backgroundPreviewWarning();
    const auto project = editor.project();
    exporting::RenderSettings renderSettings;
    renderSettings.mode = exporting::RenderMode::FullRender;
    renderSettings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("missing-model.mp4");
    bool failed = false;
    try {
        (void)exporting::RenderJob(project, renderSettings).run(std::filesystem::path(output.toStdWString()),
            [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, project.profile, r); });
    } catch (const std::exception &error) {
        const auto text = QString::fromUtf8(error.what());
        failed = text.contains(QStringLiteral("tła"), Qt::CaseInsensitive)
              || text.contains(QStringLiteral("segment"), Qt::CaseInsensitive)
              || text.contains(QStringLiteral("model"), Qt::CaseInsensitive)
              || text.contains(QStringLiteral("Runtime"), Qt::CaseInsensitive);
        qInfo().noquote() << "R18 missing dependency export:" << error.what();
    }
    QVERIFY2(failed, "Eksport powinien odmówić zapisu przy błędzie segmentacji");
    QVERIFY(!QFile::exists(output));
}

void BackgroundTest::missingDependency()
{
    for (int mode : {1, 2}) {
        const auto isolated = QDir(dir_).filePath(QStringLiteral("isolated-%1").arg(mode));
        QVERIFY(QDir().mkpath(isolated));
        const auto exe = QDir(isolated).filePath("tst_background.exe");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), exe));
        QVERIFY(!QDir(isolated).exists("segmentation"));
        if (mode == 2) {
            QVERIFY(QDir().mkpath(QDir(isolated).filePath("segmentation")));
            QVERIFY(QFile::copy(QDir(QCoreApplication::applicationDirPath()).filePath("segmentation/onnxruntime.dll"),
                                QDir(isolated).filePath("segmentation/onnxruntime.dll")));
        }
        QProcess child;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("R18_ISOLATED", QString::number(mode));
        child.setProcessEnvironment(env);
        child.start(exe, {"missingDependencyWorker", "-o", QDir(isolated).filePath("missing-ctest.txt,txt")});
        QVERIFY(child.waitForFinished(60000));
        QVERIFY2(child.exitCode() == 0, child.readAllStandardError().constData());
    }
}

void BackgroundTest::editing()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(base_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto it = std::find_if(editor.project().clips.begin(), editor.project().clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(it != editor.project().clips.end());
    const auto id = QString::fromStdString(it->id);
    QVERIFY(editor.selectClip(id));
    const auto before = editor.project();
    QVERIFY(!editor.setBackgroundRemoval(id, 3, "#00FF00", .1, .1));
    QVERIFY(!editor.setBackgroundRemoval(id, 2, "zielony", .1, .1));
    QVERIFY(!editor.setBackgroundRemoval(id, 2, "#00FF00", std::numeric_limits<double>::quiet_NaN(), .1));
    QVERIFY(!editor.setBackgroundRemoval(id, 2, "#00FF00", .1, 1.1));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.setBackgroundRemoval(id, 2, "#00ff00", .1, .2));
    const auto changed = editor.project();
    QCOMPARE(editor.selectedVideoClip().value("backgroundMode").toInt(), 2);
    QCOMPARE(editor.selectedVideoClip().value("backgroundColor").toString(), QStringLiteral("#00FF00"));
    QCOMPARE(editor.selectedVideoClip().value("backgroundThreshold").toDouble(), .1);
    QCOMPARE(editor.selectedVideoClip().value("backgroundSoftness").toDouble(), .2);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == changed);
    QVERIFY(editor.setBackgroundRemoval(id, 0, "#00FF00", .1, .2));
    QCOMPARE(editor.selectedVideoClip().value("backgroundMode").toInt(), 0);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == changed);
    const auto path = QDir(dir_).filePath("background.montaz");
    document.saveFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY(QFile::exists(path));
    app::EditorController reopened;
    app::DocumentController reopenedDocument;
    reopenedDocument.setEditor(&reopened);
    reopenedDocument.openFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopened.project() == changed, 30000);
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 3, 0));
    for (int layer : {2, 3}) {
        const auto layerId = QString::fromStdString(editor.project().videoLayers[layer - 2].front().id);
        QVERIFY(editor.setBackgroundRemoval(layerId, 2, "#00ff00", .15, .12));
        QCOMPARE(editor.project().videoLayers[layer - 2].front().backgroundRemoval.mode, core::BackgroundMode::Color);
    }
}

static void checkLayeredExport(const QString &dir, const QString &base, const QString &video,
                               const QString &overlay, bool nvenc)
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(base), QUrl::fromLocalFile(video), QUrl::fromLocalFile(overlay)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 3);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 2), 3, 0));
    const auto v2 = QString::fromStdString(editor.project().videoLayers[0].front().id);
    const auto v3 = QString::fromStdString(editor.project().videoLayers[1].front().id);
    QVERIFY(editor.setBackgroundRemoval(v2, 2, "#00FF00", .1, .1));
    QVERIFY(editor.setBackgroundRemoval(v3, 2, "#00FF00", .1, .1));
    QVERIFY(editor.setVideoTransform(v2, 0., 0., .8, 0.));
    editor.showFilm();
    QVERIFY(editor.requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    const auto reference = editor.previewImage().copy();
    QVERIFY(!reference.isNull());
    const auto blue = reference.pixelColor(10, 10);
    const auto red = reference.pixelColor(100, 80);
    const auto alpha = reference.pixelColor(250, 40);
    QVERIFY2(blue.blue() > 160 && blue.green() < 70, qPrintable(blue.name()));
    QVERIFY2(red.red() > 140 && red.green() < 80, qPrintable(red.name()));
    QVERIFY2(alpha.red() > 70 && alpha.green() > 70 && alpha.blue() > 70, qPrintable(alpha.name()));
    const auto project = editor.project();
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = nvenc ? exporting::EncoderPreference::Nvidia : exporting::EncoderPreference::Cpu;
    settings.tryD3D11Nvenc = nvenc;
    const auto output = QDir(dir).filePath(nvenc ? "layered-nvenc.mp4" : "layered-cpu.mp4");
    const auto result = exporting::RenderJob(project, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, project.profile, r); });
    QCOMPARE(result.videoEncoder.route, nvenc ? exporting::VideoEncodeRoute::NvencRam : exporting::VideoEncodeRoute::Cpu);
    QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 30) {
            const auto rendered = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(rendered.pixels.data(), rendered.width, rendered.height, rendered.stride, QImage::Format_ARGB32);
            for (const QPoint point : {QPoint(10, 10), QPoint(100, 80), QPoint(250, 40)}) {
                const auto a = reference.pixelColor(point), b = image.pixelColor(point);
                QVERIFY(std::abs(a.red() - b.red()) <= 30);
                QVERIFY(std::abs(a.green() - b.green()) <= 30);
                QVERIFY(std::abs(a.blue() - b.blue()) <= 30);
            }
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
    QVERIFY(count >= 60);
    qInfo() << "R18 route" << int(result.videoEncoder.route) << "frames" << count
            << "preview blue/red/alpha" << blue << red << alpha;
}

void BackgroundTest::layeredExport()
{
    checkLayeredExport(dir_, base_, video_, overlay_, false);
}

void BackgroundTest::mainTrackExport()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto video = std::find_if(editor.project().clips.begin(), editor.project().clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(video != editor.project().clips.end());
    const auto id = QString::fromStdString(video->id);
    QVERIFY(editor.setBackgroundRemoval(id, 2, "#00FF00", .1, .1));
    editor.showFilm();
    QVERIFY(editor.requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    const auto preview = editor.previewImage().copy();
    QVERIFY(!preview.isNull());
    const auto black = preview.pixelColor(10, 10), red = preview.pixelColor(100, 80);
    QVERIFY(black.red() < 30 && black.green() < 30 && black.blue() < 30);
    QVERIFY(red.red() > 140 && red.green() < 80);
    const auto project = editor.project();
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("main-track.mp4");
    const auto result = exporting::RenderJob(project, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, project.profile, r); });
    QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 30) {
            const auto rendered = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(rendered.pixels.data(), rendered.width, rendered.height, rendered.stride, QImage::Format_ARGB32);
            const auto bg = image.pixelColor(10, 10), fg = image.pixelColor(100, 80);
            QVERIFY(bg.red() < 35 && bg.green() < 35 && bg.blue() < 35);
            QVERIFY(fg.red() > 120 && fg.green() < 90);
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
    QCOMPARE(count, qint64(60));
}

void BackgroundTest::nvencExport()
{
    if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
        QSKIP("Próba NVENC wymaga MONTAZ_TEST_RTX=1");
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    QVERIFY(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    bool found = false;
    for (UINT index = 0;; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        QVERIFY(SUCCEEDED(adapter->GetDesc1(&desc)));
        if (desc.VendorId == 0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            && QString::fromWCharArray(desc.Description).contains("RTX", Qt::CaseInsensitive)) {
            found = true;
            qInfo() << "R18 RTX" << QString::fromWCharArray(desc.Description)
                    << "LUID" << desc.AdapterLuid.HighPart << desc.AdapterLuid.LowPart;
            break;
        }
    }
    QVERIFY(found);
    checkLayeredExport(dir_, base_, video_, overlay_, true);
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *result = visibleItem(child, name)) return result;
    return nullptr;
}

void BackgroundTest::windowWorkflow()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *editor = window->findChild<app::EditorController *>();
    QVERIFY(editor);
    editor->importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QVERIFY(editor->appendSource(sourceId(*editor, 0)));
    const auto video = std::find_if(editor->project().clips.begin(), editor->project().clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(video != editor->project().clips.end());
    const auto id = QString::fromStdString(video->id);
    QVERIFY(editor->selectClip(id));
    const auto before = editor->project();
    auto item = [&](const QString &name) { return visibleItem(window->contentItem(), name); };
    auto click = [&](const QString &name) {
        QQuickItem *control = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((control = item(name)) && control->isEnabled(), 5000);
        if (testui::scrollViewport(control)) QVERIFY(testui::scrollIntoView(window, control));
        const auto center = control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseMove(window, center);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
    };
    click(QStringLiteral("backgroundButton"));
    QTRY_VERIFY_WITH_TIMEOUT(item(QStringLiteral("backgroundMode")), 5000);
    auto *mode = item(QStringLiteral("backgroundMode"));
    mode->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_End);
    QCOMPARE(mode->property("currentIndex").toInt(), 2);
    QVERIFY(item(QStringLiteral("backgroundColor")));
    auto *threshold = item(QStringLiteral("backgroundThreshold"));
    QVERIFY(threshold);
    threshold->forceActiveFocus();
    const auto previous = threshold->property("value").toDouble();
    QTest::keyClick(window, Qt::Key_Right);
    QVERIFY(threshold->property("value").toDouble() > previous);
    const auto imagePath = QDir(dir_).filePath(QStringLiteral("R18-background-%1.png")
                                                  .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(imagePath));
    qInfo().noquote() << "R18 screenshot" << imagePath;
    QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedVideoClip().value("backgroundMode").toInt(), 2, 5000);
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
}

QTEST_MAIN(BackgroundTest)
#include "tst_background.moc"
