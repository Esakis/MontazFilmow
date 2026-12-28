#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "core/Project.h"
#include "core/TransformAnimation.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <filesystem>

using namespace montaz;

class TrackingTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void trackingAccuracy();
    void applyOverlayAndExport();
    void cancellationAndNewDocument();
    void occlusion();
    void existingAnimation();
    void holdSelf();
    void vfrTrimRateReverse();
    void ambiguous();
    void v3Overlay();
    void windowWorkflow();
private:
    QString dir_, video_, vfr_, lost_, ambiguous_, overlay_;
};

static QString sourceId(app::EditorController &editor, int row)
{
    return editor.sourceModel()->data(editor.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
}

static QString videoId(const core::Project &project)
{
    const auto it = std::find_if(project.clips.begin(), project.clips.end(),
                                 [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    return it == project.clips.end() ? QString() : QString::fromStdString(it->id);
}

static bool runProcess(const QStringList &arguments)
{
    QProcess process;
    process.start(QString::fromUtf8(FFMPEG_PATH), arguments);
    if (!process.waitForFinished(60000)) {
        process.kill();
        process.waitForFinished();
        return false;
    }
    if (process.exitCode() != 0) qWarning().noquote() << process.readAllStandardError();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

static QPoint expectedCenter(int frame)
{
    return QPoint(64 + frame, 90 + frame / 3);
}

static QPointF greenCenter(const QImage &image)
{
    double xSum = 0, ySum = 0;
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const auto color = image.pixelColor(x, y);
            if (color.green() > 170 && color.green() > color.red() * 2 && color.green() > color.blue() * 2) {
                xSum += x;
                ySum += y;
                ++count;
            }
        }
    }
    return count < 10 ? QPointF(-1, -1) : QPointF(xSum / count, ySum / count);
}

static QPointF redCenter(const QImage &image)
{
    double xSum = 0, ySum = 0;
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const auto color = image.pixelColor(x, y);
            if (color.red() > 100 && color.red() > color.green() * 1.5 && color.red() > color.blue() * 1.5) {
                xSum += x;
                ySum += y;
                ++count;
            }
        }
    }
    return count < 10 ? QPointF(-1, -1) : QPointF(xSum / count, ySum / count);
}

void TrackingTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(TRACKING_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    QVERIFY(QDir().mkpath(QDir(dir_).filePath("normal")));
    QVERIFY(QDir().mkpath(QDir(dir_).filePath("lost")));
    QImage background(320, 180, QImage::Format_RGB32);
    QRandomGenerator noise(0x1919u);
    for (int y = 0; y < 180; ++y)
        for (int x = 0; x < 320; ++x) {
            const int gray = 25 + int(noise.bounded(35u));
            background.setPixelColor(x, y, QColor(gray, gray, gray));
        }
    QImage object(48, 40, QImage::Format_RGB32);
    QRandomGenerator texture(0x190019u);
    for (int y = 0; y < object.height(); ++y)
        for (int x = 0; x < object.width(); ++x)
            object.setPixelColor(x, y, QColor(100 + int(texture.bounded(150u)),
                                              20 + int(texture.bounded(65u)), 20 + int(texture.bounded(80u))));
    for (int n = 0; n < 90; ++n) {
        for (const bool lost : {false, true}) {
            QImage frame = background.copy();
            if (!lost || n < 50) {
                QPainter painter(&frame);
                painter.drawImage(expectedCenter(n) - QPoint(24, 20), object);
            }
            const auto name = QStringLiteral("frame-%1.png").arg(n, 4, 10, QLatin1Char('0'));
            QVERIFY(frame.save(QDir(dir_).filePath(QStringLiteral("%1/%2").arg(lost ? "lost" : "normal", name))));
        }
    }
    overlay_ = QDir(dir_).filePath("marker.png");
    QImage marker(320, 180, QImage::Format_ARGB32);
    marker.fill(Qt::transparent);
    { QPainter painter(&marker); painter.fillRect(QRect(156, 86, 9, 9), QColor(0, 255, 0)); }
    QVERIFY(marker.save(overlay_));
    const auto videoOnly = QDir(dir_).filePath("tracking-video.mp4");
    video_ = QDir(dir_).filePath("tracking.mov");
    lost_ = QDir(dir_).filePath("occluded.mp4");
    vfr_ = QDir(dir_).filePath("tracking-vfr.mp4");
    ambiguous_ = QDir(dir_).filePath("uniform.mp4");
    for (const auto &pair : {std::pair{QStringLiteral("normal"), videoOnly}, std::pair{QStringLiteral("lost"), lost_}})
        QVERIFY(runProcess({"-v", "error", "-nostdin", "-framerate", "30", "-i", QDir(dir_).filePath(pair.first + "/frame-%04d.png"),
                            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8", "-pix_fmt", "yuv420p", pair.second}));
    const auto tone = QDir(dir_).filePath("tone.wav");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=3",
                        "-c:a", "pcm_s16le", tone}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", videoOnly, "-i", tone,
                        "-c:v", "copy", "-c:a", "pcm_s16le", video_}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", videoOnly, "-vf", "select=not(eq(mod(n\\,3)\\,1))",
                        "-fps_mode", "vfr", "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8", vfr_}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "color=c=gray:s=320x180:r=30:d=3",
                        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", ambiguous_}));
}

void TrackingTest::trackingAccuracy()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto before = editor.project();
    const auto id = videoId(before);
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(!editor.trackObject(id, -.1, .2, .2, .2));
    QVERIFY(!editor.trackObject(id, .9, .2, .2, .2));
    QVERIFY(!editor.trackObject(id, .2, .2, 0., .2));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    const auto points = editor.trackingPoints();
    qInfo() << "R19 tracking count" << points.size() << "lostAt" << editor.trackingLostAtUs();
    QCOMPARE(points.size(), 90);
    QCOMPARE(editor.trackingLostAtUs(), qint64(-1));
    double maxError = 0;
    for (const auto &entry : points) {
        const auto point = entry.toMap();
        const auto time = point.value("timeUs").toLongLong();
        const int frame = std::clamp(int(std::llround(time * 30. / 1000000.)), 0, 89);
        const auto expected = expectedCenter(frame);
        const double x = point.value("x").toDouble() * 320;
        const double y = point.value("y").toDouble() * 180;
        const auto confidence = point.value("confidence").toDouble();
        QVERIFY(std::isfinite(confidence) && confidence >= 0. && confidence <= 1.);
        maxError = std::max(maxError, std::hypot(x - expected.x(), y - expected.y()));
    }
    qInfo() << "R19 tracking points" << points.size() << "max error px" << maxError;
    QVERIFY2(maxError <= 5., qPrintable(QString::number(maxError)));
    QVERIFY(editor.project() == before);
    editor.discardTracking();
    QVERIFY(editor.trackingPoints().isEmpty());
    QVERIFY(editor.project() == before);
}

void TrackingTest::applyOverlayAndExport()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(overlay_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    const auto id = videoId(editor.project());
    const auto overlayId = QString::fromStdString(editor.project().videoLayers[0].front().id);
    QVERIFY(editor.setStillDuration(overlayId, 3000000));
    QVERIFY(editor.setVideoTransform(overlayId, -.3, 0., 1., 0.));
    const auto before = editor.project();
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QVERIFY(!editor.trackingPoints().isEmpty());
    QVERIFY(editor.applyTracking(overlayId));
    const auto after = editor.project();
    QVERIFY(after != before);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == after);
    const auto saved = QDir(dir_).filePath("tracking.montaz");
    document.saveFile(QUrl::fromLocalFile(saved));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY(QFile::exists(saved));
    app::EditorController reopened;
    app::DocumentController reopenedDocument;
    reopenedDocument.setEditor(&reopened);
    reopenedDocument.openFile(QUrl::fromLocalFile(saved));
    QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopened.project() == after, 30000);
    editor.showFilm();
    for (const int frame : {0, 30, 60}) {
        const auto time = core::frameStartUs(frame, core::Rate(30, 1));
        QVERIFY(editor.requestPreview(time));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
            && editor.frameGeneration() == editor.requestGeneration(), 30000);
        const auto position = greenCenter(editor.previewImage());
        const auto expected = expectedCenter(frame);
        const auto error = std::hypot(position.x() - expected.x(), position.y() - expected.y());
        qInfo() << "R19 preview frame" << frame << "position" << position << "error px" << error;
        QVERIFY(error <= 7.);
    }
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("tracked-overlay.mp4");
    const auto result = exporting::RenderJob(after, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, after.profile, r); });
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 0 || count == 30 || count == 60) {
            const auto pixels = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(pixels.pixels.data(), pixels.width, pixels.height, pixels.stride, QImage::Format_ARGB32);
            const auto position = greenCenter(image);
            const auto expected = expectedCenter(int(count));
            const auto error = std::hypot(position.x() - expected.x(), position.y() - expected.y());
            qInfo() << "R19 export frame" << count << "position" << position << "error px" << error;
            QVERIFY(error <= 8.);
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
    QVERIFY(count >= 90);
    QVERIFY(runProcess({"-v", "error", "-xerror", "-i", output, "-map", "0:a:0", "-f", "null", "-"}));
}

void TrackingTest::cancellationAndNewDocument()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto before = editor.project();
    const auto id = videoId(before);
    QVERIFY(!editor.trackObject(id, -1., 0., .1, .1));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    editor.cancelTracking();
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY(editor.project() == before);
    QVERIFY(editor.trackingPoints().isEmpty());
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    document.newDocument();
    document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY(editor.project().clips.empty());
    QVERIFY(editor.trackingPoints().isEmpty());
}

void TrackingTest::occlusion()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(lost_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto before = editor.project();
    const auto id = videoId(before);
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    const auto points = editor.trackingPoints();
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QVERIFY(points.size() >= 20);
    const auto lost = editor.trackingLostAtUs();
    const auto last = points.back().toMap().value("timeUs").toLongLong();
    qInfo() << "R19 occlusion points" << points.size() << "last" << last << "lostAt" << lost;
    QVERIFY(lost >= 1600000 && lost <= 1850000);
    QVERIFY(last < lost);
    QVERIFY(editor.project() == before);
    QVERIFY(editor.applyTracking(id));
    const auto after = editor.project();
    const auto clip = std::find_if(after.clips.begin(), after.clips.end(), [&](const auto &item) {
        return item.track == core::TrackKind::Video && item.id == id.toStdString();
    });
    QVERIFY(clip != after.clips.end());
    const auto held = core::evaluateTransform(*clip, last - clip->startUs);
    const auto later = core::evaluateTransform(*clip, lost + 300000 - clip->startUs);
    QVERIFY(std::abs(held.x - later.x) < 1e-9);
    QVERIFY(std::abs(held.y - later.y) < 1e-9);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
}

void TrackingTest::existingAnimation()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(overlay_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    const auto target = QString::fromStdString(editor.project().videoLayers[0].front().id);
    QVERIFY(editor.setStillDuration(target, 3000000));
    QVERIFY(editor.setTransformKeyframe(target, 0, .1, .1, 1., 0.));
    const auto before = editor.project();
    const auto source = videoId(before);
    QVERIFY(editor.prepareTracking(source));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(source, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QVERIFY(!editor.applyTracking(target));
    QVERIFY(editor.project() == before);
}

void TrackingTest::holdSelf()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto id = videoId(editor.project());
    const auto before = editor.project();
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QVERIFY(editor.applyTracking(id));
    const auto after = editor.project();
    editor.showFilm();
    QPointF first;
    for (int n : {0, 30, 60}) {
        QVERIFY(editor.requestPreview(core::frameStartUs(n, core::Rate(30, 1))));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
            && editor.frameGeneration() == editor.requestGeneration(), 30000);
        const auto center = redCenter(editor.previewImage());
        QVERIFY(center.x() >= 0);
        if (n == 0) first = center;
        const auto displacement = std::hypot(center.x() - first.x(), center.y() - first.y());
        qInfo() << "R19 self hold frame" << n << "displacement px" << displacement;
        QVERIFY(displacement <= 7.);
    }
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("self-hold.mp4");
    const auto result = exporting::RenderJob(after, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, after.profile, r); });
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 0 || count == 30 || count == 60) {
            const auto pixels = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(pixels.pixels.data(), pixels.width, pixels.height, pixels.stride, QImage::Format_ARGB32);
            const auto center = redCenter(image);
            const auto displacement = std::hypot(center.x() - first.x(), center.y() - first.y());
            qInfo() << "R19 self export frame" << count << "displacement px" << displacement;
            QVERIFY(center.x() >= 0 && displacement <= 8.);
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
    QVERIFY(runProcess({"-v", "error", "-xerror", "-i", output, "-map", "0:a:0", "-f", "null", "-"}));
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == after);
}

void TrackingTest::vfrTrimRateReverse()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(vfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto id = videoId(editor.project());
    QVERIFY(editor.selectClip(id));
    QVERIFY(editor.beginTrim(id, app::EditorController::TrimStart));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
    QVERIFY(editor.dragTrim(500000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
    QVERIFY(editor.commitTrim());
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
    QVERIFY(editor.setClipRate(id, 5, 4));
    const auto before = editor.project();
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 55. / 320, 75. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QVERIFY(!editor.trackingPoints().isEmpty());
    double maxError = 0;
    for (const auto &entry : editor.trackingPoints()) {
        const auto point = entry.toMap();
        const double seconds = (point.value("timeUs").toLongLong() - 500000) / 1000000.;
        const int frame = std::clamp(int(std::llround(15 + seconds * 37.5)), 0, 89);
        const auto expected = expectedCenter(frame);
        maxError = std::max(maxError, std::hypot(point.value("x").toDouble() * 320 - expected.x(),
                                                  point.value("y").toDouble() * 180 - expected.y()));
    }
    qInfo() << "R19 VFR trim/rate max error px" << maxError;
    QVERIFY(maxError <= 7.);
    QVERIFY(editor.project() == before);
    app::EditorController reverse;
    reverse.importUrls({QUrl::fromLocalFile(vfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.importing(), 30000);
    QVERIFY(reverse.appendSource(sourceId(reverse, 0)));
    QVERIFY(reverse.setProjectProfile(320, 180, 30, 1, false));
    const auto reverseId = videoId(reverse.project());
    QVERIFY(reverse.setClipReversed(reverseId, true));
    const auto reversed = reverse.project();
    QVERIFY(reverse.prepareTracking(reverseId));
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.trackingImage().isEmpty(), 30000);
    QVERIFY(reverse.trackObject(reverseId, 129. / 320, 99. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.tracking(), 120000);
    QVERIFY2(reverse.trackingError().isEmpty(), qPrintable(reverse.trackingError()));
    QVERIFY(!reverse.trackingPoints().isEmpty());
    double reverseError = 0;
    for (const auto &entry : reverse.trackingPoints()) {
        const auto point = entry.toMap();
        const int frame = std::clamp(int(std::llround(89 - point.value("timeUs").toLongLong() * 30. / 1000000.)), 0, 89);
        const auto expected = expectedCenter(frame);
        reverseError = std::max(reverseError, std::hypot(point.value("x").toDouble() * 320 - expected.x(),
                                                         point.value("y").toDouble() * 180 - expected.y()));
    }
    qInfo() << "R19 VFR reverse max error px" << reverseError;
    QVERIFY(reverseError <= 7.);
    QVERIFY(reverse.project() == reversed);
}

void TrackingTest::ambiguous()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(ambiguous_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto before = editor.project();
    const auto id = videoId(before);
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    if (editor.trackObject(id, .2, .2, .2, .2))
        QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(!editor.trackingError().isEmpty() || editor.trackingPoints().isEmpty(),
             "Jednolity obszar nie powinien dać pewnej trajektorii");
    QVERIFY(editor.project() == before);
}

void TrackingTest::v3Overlay()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(overlay_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 3, 0));
    const auto source = videoId(editor.project());
    const auto target = QString::fromStdString(editor.project().videoLayers[1].front().id);
    QVERIFY(editor.setStillDuration(target, 3000000));
    QVERIFY(editor.setVideoTransform(target, -.3, 0., 1., 0.));
    const auto before = editor.project();
    QVERIFY(editor.prepareTracking(source));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(source, 40. / 320, 70. / 180, 48. / 320, 40. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QVERIFY(editor.applyTracking(target));
    editor.showFilm();
    QVERIFY(editor.requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    const auto position = greenCenter(editor.previewImage());
    const auto expected = expectedCenter(30);
    QVERIFY(std::hypot(position.x() - expected.x(), position.y() - expected.y()) <= 7.);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *result = visibleItem(child, name)) return result;
    return nullptr;
}

void TrackingTest::windowWorkflow()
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
    editor->importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(overlay_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QVERIFY(editor->appendSource(sourceId(*editor, 0)));
    QVERIFY(editor->setProjectProfile(320, 180, 30, 1, false));
    QVERIFY(editor->addVideoLayerClip(sourceId(*editor, 1), 2, 0));
    const auto source = videoId(editor->project());
    const auto target = QString::fromStdString(editor->project().videoLayers[0].front().id);
    QVERIFY(editor->setStillDuration(target, 3000000));
    QVERIFY(editor->selectClip(source));
    const auto before = editor->project();
    auto item = [&](const QString &name) { return visibleItem(window->contentItem(), name); };
    auto click = [&](const QString &name) {
        QQuickItem *control = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((control = item(name)) && control->isEnabled(), 5000);
        const auto center = control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
    };
    click(QStringLiteral("removeMenuButton"));
    click(QStringLiteral("trackingAction"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->tracking() && !editor->trackingImage().isEmpty(), 30000);
    auto *image = item(QStringLiteral("trackingImage"));
    QVERIFY(image);
    QTRY_COMPARE_WITH_TIMEOUT(image->property("status").toInt(), 1, 10000);
    const double paintedWidth = image->property("paintedWidth").toDouble();
    const double paintedHeight = image->property("paintedHeight").toDouble();
    QVERIFY(paintedWidth > 0 && paintedHeight > 0);
    const QPointF origin((image->width() - paintedWidth) / 2, (image->height() - paintedHeight) / 2);
    const auto start = image->mapToScene(origin + QPointF(paintedWidth * 40. / 320, paintedHeight * 70. / 180)).toPoint();
    const auto end = image->mapToScene(origin + QPointF(paintedWidth * 88. / 320, paintedHeight * 110. / 180)).toPoint();
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(window, end, 100);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
    auto *dialog = window->findChild<QObject *>(QStringLiteral("trackingDialog"));
    QVERIFY(dialog);
    const auto selected = dialog->property("region").toRectF();
    QVERIFY(std::abs(selected.x() - 40. / 320) < .02);
    QVERIFY(std::abs(selected.y() - 70. / 180) < .02);
    QVERIFY(std::abs(selected.width() - 48. / 320) < .02);
    QVERIFY(std::abs(selected.height() - 40. / 180) < .02);
    QTest::keyClick(window, Qt::Key_Right);
    QVERIFY(dialog->property("region").toRectF().x() > selected.x());
    QTest::keyClick(window, Qt::Key_Left);
    QVERIFY(std::abs(dialog->property("region").toRectF().x() - selected.x()) < .001);
    const auto selectionPath = QDir(dir_).filePath(QStringLiteral("R19-selection-%1.png")
                                                      .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(selectionPath));
    qInfo().noquote() << "R19 selection screenshot" << selectionPath;
    click(QStringLiteral("trackingAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->tracking() && !editor->trackingPoints().isEmpty(), 120000);
    QVERIFY2(editor->trackingError().isEmpty(), qPrintable(editor->trackingError()));
    auto *targets = item(QStringLiteral("trackingTarget"));
    QVERIFY(targets);
    targets->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(targets->property("currentValue").toString(), target);
    const auto imagePath = QDir(dir_).filePath(QStringLiteral("R19-tracking-%1.png")
                                                  .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(imagePath));
    qInfo().noquote() << "R19 screenshot" << imagePath;
    click(QStringLiteral("trackingApply"));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project() != before, 5000);
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
}

QTEST_MAIN(TrackingTest)
#include "tst_tracking.moc"
