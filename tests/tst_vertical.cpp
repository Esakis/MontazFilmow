#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "audio/AudioReader.h"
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
#include <array>
#include <cmath>
#include <filesystem>

using namespace montaz;

class VerticalTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void fixedCenterAndSizes();
    void automaticAndExport();
    void validationAndCancellation();
    void vfrTrimRateReverse();
    void trackingAfterVerticalCover();
    void stationaryStability();
    void windowWorkflow();
private:
    QString dir_, video_, vfr_, stationary_;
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

static QPointF objectCenter(const QImage &image)
{
    double sumX = 0, sumY = 0;
    int count = 0;
    for (int y = 0; y < image.height(); y += 2) {
        for (int x = 0; x < image.width(); x += 2) {
            const auto color = image.pixelColor(x, y);
            if (color.red() > 145 && color.red() > color.green() * 1.55 && color.red() > color.blue() * 1.55) {
                sumX += x;
                sumY += y;
                ++count;
            }
        }
    }
    return count < 30 ? QPointF(-1, -1) : QPointF(sumX / count, sumY / count);
}

static QRect objectBounds(const QImage &image)
{
    int left = image.width(), right = -1, top = image.height(), bottom = -1;
    for (int y = 0; y < image.height(); y += 2) {
        for (int x = 0; x < image.width(); x += 2) {
            const auto color = image.pixelColor(x, y);
            if (color.red() > 145 && color.red() > color.green() * 1.55 && color.red() > color.blue() * 1.55) {
                left = std::min(left, x); right = std::max(right, x);
                top = std::min(top, y); bottom = std::max(bottom, y);
            }
        }
    }
    return right < left ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

static QPointF markerCenter(const QImage &image)
{
    double sumX = 0, sumY = 0;
    int count = 0;
    for (int y = 0; y < image.height(); y += 2)
        for (int x = 0; x < image.width(); x += 2) {
            const auto color = image.pixelColor(x, y);
            if (color.green() > 170 && color.green() > color.red() * 2 && color.green() > color.blue() * 2) {
                sumX += x; sumY += y; ++count;
            }
        }
    return count < 8 ? QPointF(-1, -1) : QPointF(sumX / count, sumY / count);
}

static bool brightBorder(const QImage &image)
{
    if (image.isNull()) return false;
    const auto bright = [&](int x, int y) {
        const auto color = image.pixelColor(x, y);
        return std::max({color.red(), color.green(), color.blue()}) >= 25;
    };
    for (int x = 0; x < image.width(); ++x)
        if (!bright(x, 0) || !bright(x, image.height() - 1)) return false;
    for (int y = 0; y < image.height(); ++y)
        if (!bright(0, y) || !bright(image.width() - 1, y)) return false;
    return true;
}

void VerticalTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(VERTICAL_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    QImage background(320, 180, QImage::Format_RGB32);
    QRandomGenerator noise(0x20baccu);
    for (int y = 0; y < background.height(); ++y)
        for (int x = 0; x < background.width(); ++x) {
            const int v = int(noise.bounded(12u));
            background.setPixelColor(x, y, QColor(100 + v, 110 + v, 120 + v));
        }
    QImage object(42, 42, QImage::Format_RGB32);
    QRandomGenerator texture(0x200020u);
    for (int y = 0; y < object.height(); ++y)
        for (int x = 0; x < object.width(); ++x)
            object.setPixelColor(x, y, QColor(170 + int(texture.bounded(80u)),
                                              20 + int(texture.bounded(55u)), 20 + int(texture.bounded(55u))));
    for (int n = 0; n < 90; ++n) {
        QImage frame = background.copy();
        const int center = 40 + int(std::lround(240.0 * n / 89.0));
        QPainter painter(&frame);
        painter.drawImage(QPoint(center - 21, 69), object);
        painter.end();
        QVERIFY(frame.save(QDir(dir_).filePath(QStringLiteral("frame-%1.png").arg(n, 4, 10, QLatin1Char('0')))));
    }
    const auto raw = QDir(dir_).filePath("video-only.mp4");
    video_ = QDir(dir_).filePath("moving-object.mov");
    vfr_ = QDir(dir_).filePath("moving-vfr.mp4");
    stationary_ = QDir(dir_).filePath("stationary.mp4");
    const auto tone = QDir(dir_).filePath("tone.wav");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-framerate", "30", "-i", QDir(dir_).filePath("frame-%04d.png"),
                        "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8", "-pix_fmt", "yuv420p", raw}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=3",
                        "-c:a", "pcm_s16le", tone}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-i", tone, "-c:v", "copy", "-c:a", "pcm_s16le", video_}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-vf", "select=not(eq(mod(n\\,3)\\,1))",
                        "-fps_mode", "vfr", "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8", vfr_}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-loop", "1", "-framerate", "30", "-i",
                        QDir(dir_).filePath("frame-0045.png"), "-frames:v", "90", "-c:v", "libx264",
                        "-preset", "ultrafast", "-crf", "8", "-pix_fmt", "yuv420p", stationary_}));
}

static void seek(app::EditorController &editor, qint64 time)
{
    QVERIFY(editor.requestPreview(time));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    QVERIFY(!editor.previewImage().isNull());
}

void VerticalTest::fixedCenterAndSizes()
{
    for (const int width : {720, 1080, 2160}) {
        app::EditorController editor;
        editor.importUrls({QUrl::fromLocalFile(video_)});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
        QVERIFY(editor.appendSource(sourceId(editor, 0)));
        QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
        const auto before = editor.project();
        const auto id = videoId(before);
        QVERIFY(editor.analyzeVertical(id, width, false));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 120000);
        QVERIFY2(editor.verticalError().isEmpty(), qPrintable(editor.verticalError()));
        QVERIFY(!editor.verticalPreview().isEmpty());
        QVERIFY(editor.project() == before);
        QVERIFY(editor.applyVertical());
        const auto changed = editor.project();
        QCOMPARE(changed.profile.width, width);
        QCOMPARE(changed.profile.height, width * 16 / 9);
        if (width == 720) {
            editor.showFilm();
            seek(editor, 0);
            const auto first = editor.previewImage().copy();
            QVERIFY(brightBorder(first));
            QVERIFY(objectCenter(first).x() < 0);
            seek(editor, 1500000);
            const auto middle = editor.previewImage().copy();
            QVERIFY(brightBorder(middle));
            QVERIFY(objectCenter(middle).x() >= 0);
            seek(editor, core::frameStartUs(89, core::Rate(30, 1)));
            const auto last = editor.previewImage().copy();
            QVERIFY(brightBorder(last));
            QVERIFY(objectCenter(last).x() < 0);
        }
        QVERIFY(editor.undo());
        QVERIFY(editor.project() == before);
        QVERIFY(editor.redo());
        QVERIFY(editor.project() == changed);
    }
}

void VerticalTest::automaticAndExport()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto before = editor.project();
    const auto id = videoId(before);
    QVERIFY(editor.analyzeVertical(id, 720, true));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 180000);
    QVERIFY2(editor.verticalError().isEmpty(), qPrintable(editor.verticalError()));
    const auto draft = editor.verticalPreview();
    QVERIFY(draft.size() >= 2);
    const auto firstX = draft.front().toMap().value("x").toDouble();
    const auto lastX = draft.back().toMap().value("x").toDouble();
    qInfo() << "R20 automatic preview samples" << draft.size() << "center x" << firstX << "->" << lastX;
    QVERIFY(firstX >= 0. && firstX <= 1. && lastX >= 0. && lastX <= 1.);
    QVERIFY(lastX > firstX + .25);
    QVERIFY(editor.project() == before);
    QVERIFY(editor.applyVertical());
    const auto after = editor.project();
    QCOMPARE(after.profile.width, 720);
    QCOMPARE(after.profile.height, 1280);
    QCOMPARE(after.profile.fpsNum, before.profile.fpsNum);
    QCOMPARE(after.profile.fpsDen, before.profile.fpsDen);
    const auto beforeVideo = std::find_if(before.clips.begin(), before.clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    const auto afterVideo = std::find_if(after.clips.begin(), after.clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    const auto beforeAudio = std::find_if(before.clips.begin(), before.clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Original; });
    const auto afterAudio = std::find_if(after.clips.begin(), after.clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Original; });
    QVERIFY(beforeVideo != before.clips.end() && afterVideo != after.clips.end());
    QVERIFY(beforeAudio != before.clips.end() && afterAudio != after.clips.end());
    QVERIFY(!afterVideo->transformKeyframes.empty());
    QCOMPARE(afterVideo->startUs, beforeVideo->startUs);
    QCOMPARE(afterAudio->startUs, beforeAudio->startUs);
    QVERIFY(core::clipEndTime(*afterVideo) == core::clipEndTime(*beforeVideo));
    QVERIFY(core::clipEndTime(*afterAudio) == core::clipEndTime(*beforeAudio));
    QVERIFY(afterVideo->linkId == afterAudio->linkId);
    std::vector<double> deltas;
    for (int n = 12; n <= 77; ++n) {
        const auto now = core::frameStartUs(n, core::Rate(30, 1)) - afterVideo->startUs;
        const auto next = core::frameStartUs(n + 1, core::Rate(30, 1)) - afterVideo->startUs;
        const auto a = core::evaluateTransform(*afterVideo, now);
        const auto b = core::evaluateTransform(*afterVideo, next);
        deltas.push_back((b.x - a.x) * after.profile.width);
    }
    int stopped = 0;
    double maximumJump = 0, maximumSecondDifference = 0;
    std::vector<double> magnitudes;
    for (std::size_t i = 0; i < deltas.size(); ++i) {
        const auto magnitude = std::abs(deltas[i]);
        if (magnitude < .1) ++stopped;
        maximumJump = std::max(maximumJump, magnitude);
        magnitudes.push_back(magnitude);
        if (i) maximumSecondDifference = std::max(maximumSecondDifference, std::abs(deltas[i] - deltas[i - 1]));
    }
    std::sort(magnitudes.begin(), magnitudes.end());
    qInfo() << "R20 movement frames 12-77 stopped" << stopped << "of" << deltas.size()
            << "max jump px" << maximumJump << "median px" << magnitudes[magnitudes.size() / 2]
            << "max second difference px" << maximumSecondDifference;
    QCOMPARE(stopped, 0);
    QVERIFY(maximumSecondDifference < 10.);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == after);
    const auto path = QDir(dir_).filePath("vertical.montaz");
    document.saveFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY(QFile::exists(path));
    app::EditorController reopened;
    app::DocumentController reopenedDocument;
    reopenedDocument.setEditor(&reopened);
    reopenedDocument.openFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopened.project() == after, 30000);
    editor.showFilm();
    std::array<QPointF, 3> positions;
    const std::array<int, 3> selected{0, 45, 89};
    for (std::size_t i = 0; i < selected.size(); ++i) {
        seek(editor, core::frameStartUs(selected[i], core::Rate(30, 1)));
        const auto image = editor.previewImage().copy();
        QVERIFY(brightBorder(image));
        const auto center = objectCenter(image);
        QVERIFY(center.x() > 0 && center.x() < image.width());
        const auto bounds = objectBounds(image);
        QVERIFY(bounds.width() > image.width() / 4);
        QVERIFY(bounds.left() > 0 && bounds.right() < image.width() - 2);
        positions[i] = QPointF(center.x() * 720. / image.width(), center.y() * 1280. / image.height());
        qInfo() << "R20 auto preview frame" << selected[i] << "object px" << positions[i] << "size" << image.size();
    }
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("vertical-auto.mp4");
    const auto result = exporting::RenderJob(after, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, after.profile, r); });
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        const auto it = std::find(selected.begin(), selected.end(), int(count));
        if (it != selected.end()) {
            const auto pixels = render::renderCpuFrame(*frame.frame, 720, 1280);
            const QImage image(pixels.pixels.data(), pixels.width, pixels.height, pixels.stride, QImage::Format_ARGB32);
            QVERIFY(brightBorder(image));
            const auto actual = objectCenter(image);
            const auto bounds = objectBounds(image);
            QVERIFY(bounds.width() > image.width() / 4);
            QVERIFY(bounds.left() > 0 && bounds.right() < image.width() - 2);
            const auto expected = positions[std::distance(selected.begin(), it)];
            const double error = std::hypot(actual.x() - expected.x(), actual.y() - expected.y());
            qInfo() << "R20 auto export frame" << count << "object px" << actual << "preview delta px" << error;
            QVERIFY(actual.x() >= 0 && error <= 35.);
        }
        ++count;
    }
    QCOMPARE(count, qint64(90));
    QCOMPARE(count, result.videoFrames);
    audio::AudioReader audio;
    QVERIFY(bool(audio.open(std::filesystem::path(output.toStdWString()))));
    QVERIFY(audio.hasAudio());
    const auto timeline = audio::AudioReader::inspectTimeline(std::filesystem::path(output.toStdWString()), 1);
    QVERIFY2(bool(timeline), timeline.error.c_str());
    QVERIFY(std::abs((timeline.endSample - timeline.firstSample) - 144000) <= 2048);
    for (const auto time : {48000 / 2, 48000 * 5 / 2}) {
        const auto block = audio.read(time, 4800);
        QVERIFY(bool(block));
        float peak = 0;
        for (const auto sample : block.samples) peak = std::max(peak, std::abs(sample));
        QVERIFY(peak > .02f);
    }
    QVERIFY(runProcess({"-v", "error", "-xerror", "-i", output, "-map", "0:a:0", "-f", "null", "-"}));
}

void VerticalTest::validationAndCancellation()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto id = videoId(editor.project());
    const auto before = editor.project();
    QVERIFY(!editor.analyzeVertical(id, 999, false));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.analyzeVertical(id, 720, true));
    editor.cancelVertical();
    QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 120000);
    QVERIFY(editor.project() == before);
    QVERIFY(editor.verticalPreview().isEmpty());
    editor.discardVertical();
    QVERIFY(editor.analyzeVertical(id, 720, true));
    document.newDocument();
    document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 120000);
    QVERIFY(editor.project().clips.empty());
    QVERIFY(editor.verticalPreview().isEmpty());
    QVERIFY(!editor.applyVertical());

    app::EditorController protectedEditor;
    protectedEditor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!protectedEditor.importing(), 30000);
    QVERIFY(protectedEditor.appendSource(sourceId(protectedEditor, 0)));
    const auto protectedId = videoId(protectedEditor.project());
    QVERIFY(protectedEditor.setTransformKeyframe(protectedId, 0, .1, 0., 1., 0.));
    const auto protectedBefore = protectedEditor.project();
    if (protectedEditor.analyzeVertical(protectedId, 720, true)) {
        QTRY_VERIFY_WITH_TIMEOUT(!protectedEditor.analyzingVertical(), 180000);
        QVERIFY(!protectedEditor.applyVertical());
    }
    QVERIFY(!protectedEditor.verticalError().isEmpty());
    QVERIFY(protectedEditor.project() == protectedBefore);
}

void VerticalTest::vfrTrimRateReverse()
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
    const auto clip = std::find_if(before.clips.begin(), before.clips.end(), [&](const auto &item) {
        return item.track == core::TrackKind::Video && item.id == id.toStdString();
    });
    QVERIFY(clip != before.clips.end());
    QVERIFY(clip->frameRange.has_value());
    QVERIFY(editor.analyzeVertical(id, 720, true));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 180000);
    QVERIFY2(editor.verticalError().isEmpty(), qPrintable(editor.verticalError()));
    QVERIFY(!editor.verticalPreview().isEmpty());
    QVERIFY(editor.applyVertical());
    editor.showFilm();
    for (qint64 time : {qint64(500000), qint64(1500000), qint64(2400000)}) {
        seek(editor, time);
        const auto image = editor.previewImage().copy();
        QVERIFY(brightBorder(image));
        QVERIFY(objectCenter(image).x() >= 0);
    }
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);

    app::EditorController reverse;
    reverse.importUrls({QUrl::fromLocalFile(vfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.importing(), 30000);
    QVERIFY(reverse.appendSource(sourceId(reverse, 0)));
    QVERIFY(reverse.setProjectProfile(320, 180, 30, 1, false));
    const auto reverseId = videoId(reverse.project());
    QVERIFY(reverse.setClipReversed(reverseId, true));
    const auto reversed = reverse.project();
    QVERIFY(reverse.analyzeVertical(reverseId, 720, true));
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.analyzingVertical(), 180000);
    QVERIFY2(reverse.verticalError().isEmpty(), qPrintable(reverse.verticalError()));
    const auto draft = reverse.verticalPreview();
    QVERIFY(draft.size() >= 2);
    QVERIFY(draft.front().toMap().value("x").toDouble() > draft.back().toMap().value("x").toDouble() + .25);
    QVERIFY(reverse.applyVertical());
    reverse.showFilm();
    for (int n : {0, 45, 89}) {
        seek(reverse, core::frameStartUs(n, core::Rate(30, 1)));
        const auto image = reverse.previewImage().copy();
        QVERIFY(brightBorder(image));
        QVERIFY(objectCenter(image).x() >= 0);
    }
    QVERIFY(reverse.undo());
    QVERIFY(reverse.project() == reversed);
}

void VerticalTest::trackingAfterVerticalCover()
{
    const auto markerPath = QDir(dir_).filePath("marker-portrait.png");
    QImage marker(720, 1280, QImage::Format_ARGB32);
    marker.fill(Qt::transparent);
    { QPainter painter(&marker); painter.fillRect(QRect(351, 631, 19, 19), QColor(0, 255, 0)); }
    QVERIFY(marker.save(markerPath));
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(markerPath)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, true));
    QCOMPARE(editor.project().profile.fit, core::Fit::Cover);
    const auto id = videoId(editor.project());
    QVERIFY(editor.analyzeVertical(id, 720, true));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 180000);
    QVERIFY2(editor.verticalError().isEmpty(), qPrintable(editor.verticalError()));
    QVERIFY(editor.applyVertical());
    const auto vertical = editor.project();
    const auto shot = std::find_if(vertical.clips.begin(), vertical.clips.end(), [&](const auto &clip) {
        return clip.track == core::TrackKind::Video && clip.id == id.toStdString();
    });
    QVERIFY(shot != vertical.clips.end());
    QVERIFY(shot->fitOverride.has_value());
    QCOMPARE(vertical.profile.fit, core::Fit::Cover);
    QCOMPARE(*shot->fitOverride, core::Fit::Contain);
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    const auto target = QString::fromStdString(editor.project().videoLayers[0].front().id);
    QVERIFY(editor.setStillDuration(target, 3000000));
    QVERIFY(editor.prepareTracking(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trackingImage().isEmpty(), 30000);
    QVERIFY(editor.trackObject(id, 19. / 320, 69. / 180, 42. / 320, 42. / 180));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.tracking(), 120000);
    QVERIFY2(editor.trackingError().isEmpty(), qPrintable(editor.trackingError()));
    QCOMPARE(editor.trackingLostAtUs(), qint64(-1));
    QVERIFY(editor.applyTracking(target));
    editor.showFilm();
    for (int n : {0, 45, 89}) {
        seek(editor, core::frameStartUs(n, core::Rate(30, 1)));
        const auto image = editor.previewImage().copy();
        const auto object = objectCenter(image);
        const auto markerPosition = markerCenter(image);
        QVERIFY(object.x() >= 0 && markerPosition.x() >= 0);
        const auto delta = std::hypot(object.x() - markerPosition.x(), object.y() - markerPosition.y());
        qInfo() << "R20 portrait Cover + tracking frame" << n << "object" << object << "marker" << markerPosition << "delta px" << delta;
        QVERIFY(delta <= 15.);
    }
}

void VerticalTest::stationaryStability()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(stationary_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto id = videoId(editor.project());
    QVERIFY(editor.analyzeVertical(id, 720, true));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.analyzingVertical(), 180000);
    QVERIFY2(editor.verticalError().isEmpty(), qPrintable(editor.verticalError()));
    QVERIFY(editor.applyVertical());
    const auto project = editor.project();
    const auto clip = std::find_if(project.clips.begin(), project.clips.end(), [&](const auto &item) {
        return item.track == core::TrackKind::Video && item.id == id.toStdString();
    });
    QVERIFY(clip != project.clips.end());
    double minX = 1e9, maxX = -1e9;
    for (int n = 0; n < 90; ++n) {
        const auto time = core::frameStartUs(n, core::Rate(30, 1)) - clip->startUs;
        const auto x = core::evaluateTransform(*clip, time).x * project.profile.width;
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
    }
    qInfo() << "R20 stationary max drift px" << maxX - minX;
    QVERIFY(maxX - minX <= 2.);
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *result = visibleItem(child, name)) return result;
    return nullptr;
}

void VerticalTest::windowWorkflow()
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
    QVERIFY(editor->setProjectProfile(320, 180, 30, 1, false));
    const auto id = videoId(editor->project());
    QVERIFY(editor->selectClip(id));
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
    click(QStringLiteral("verticalAction"));
    QTRY_VERIFY_WITH_TIMEOUT(item(QStringLiteral("verticalWidth")), 5000);
    auto *width = item(QStringLiteral("verticalWidth"));
    width->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Home);
    QCOMPARE(width->property("currentValue").toInt(), 720);
    auto *automatic = item(QStringLiteral("verticalAutomatic"));
    QVERIFY(automatic && automatic->property("checked").toBool());
    click(QStringLiteral("verticalAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->analyzingVertical() && !editor->verticalPreview().isEmpty(), 180000);
    QVERIFY2(editor->verticalError().isEmpty(), qPrintable(editor->verticalError()));
    width->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_End);
    QCOMPARE(width->property("currentValue").toInt(), 2160);
    QVERIFY(editor->verticalPreview().isEmpty());
    QVERIFY(!item(QStringLiteral("verticalApply"))->isEnabled());
    QVERIFY(editor->project() == before);
    QTest::keyClick(window, Qt::Key_Home);
    click(QStringLiteral("verticalAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->analyzingVertical() && !editor->verticalPreview().isEmpty(), 180000);
    auto *slider = item(QStringLiteral("verticalPreview"));
    QVERIFY(slider);
    slider->forceActiveFocus();
    const auto previous = slider->property("value").toDouble();
    QTest::keyClick(window, Qt::Key_Right);
    QVERIFY(slider->property("value").toDouble() > previous);
    auto *preview = item(QStringLiteral("verticalImage"));
    QVERIFY(preview);
    QTRY_COMPARE_WITH_TIMEOUT(preview->property("status").toInt(), 1, 10000);
    const auto imagePath = QDir(dir_).filePath(QStringLiteral("R20-vertical-%1.png")
                                                  .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(imagePath));
    qInfo().noquote() << "R20 screenshot" << imagePath;
    click(QStringLiteral("verticalApply"));
    QTRY_COMPARE_WITH_TIMEOUT(editor->project().profile.width, 720, 5000);
    QCOMPARE(editor->project().profile.height, 1280);
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
}

QTEST_MAIN(VerticalTest)
#include "tst_vertical.moc"
