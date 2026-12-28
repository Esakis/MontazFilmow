#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "audio/AudioReader.h"
#include "core/CueAnchor.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QDir>
#include <QImage>
#include <QFileInfo>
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
#include <set>

using namespace montaz;

class SceneTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void detection();
    void vfrDetection();
    void splitHistoryAndExport();
    void cancellationAndNewDocument();
    void trimmedRateAndReverse();
    void multiCutAnchoredCaption();
    void longIndexedTail();
    void windowWorkflow();
private:
    QString dir_, cfr_, vfr_;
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

void SceneTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(SCENES_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    for (int n = 0; n < 180; ++n) {
        QImage image(320, 180, QImage::Format_RGB32);
        QColor color = n < 60 ? QColor(185, 45, 45) : n < 120 ? QColor(45, 86, 45) : QColor(45, 45, 185);
        if (n == 86) color = Qt::white;
        if (n >= 130) {
            const int delta = (n - 130) / 3;
            color = QColor(std::min(255, color.red() + delta), std::min(255, color.green() + delta), std::min(255, color.blue() + delta));
        }
        image.fill(color);
        QPainter painter(&image);
        if (n < 60) {
            painter.setBrush(QColor(220, 180, 90));
            painter.setPen(Qt::NoPen);
            painter.drawRect(20 + n, 35, 40, 100);
        }
        painter.end();
        QVERIFY(image.save(QDir(dir_).filePath(QStringLiteral("frame-%1.png").arg(n, 4, 10, QLatin1Char('0')))));
    }
    const auto raw = QDir(dir_).filePath("cfr-video.mp4");
    cfr_ = QDir(dir_).filePath("cfr-paired.mov");
    vfr_ = QDir(dir_).filePath("vfr.mp4");
    const auto pattern = QDir(dir_).filePath("frame-%04d.png");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-framerate", "30", "-i", pattern,
                        "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8", "-pix_fmt", "yuv420p", raw}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=6",
                        "-c:a", "pcm_s16le", QDir(dir_).filePath("tone.wav")}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-i", QDir(dir_).filePath("tone.wav"),
                        "-c:v", "copy", "-c:a", "pcm_s16le", cfr_}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-vf", "select=not(eq(mod(n\\,3)\\,1))",
                        "-fps_mode", "vfr", "-c:v", "libx264", "-preset", "ultrafast", "-crf", "8", vfr_}));
}

static bool nearCut(const QVariantList &cuts, qint64 expected, qint64 tolerance)
{
    for (const auto &entry : cuts)
        if (std::abs(entry.toMap().value("timeUs").toLongLong() - expected) <= tolerance) return true;
    return false;
}

void SceneTest::detection()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(cfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto before = editor.project();
    QCOMPARE(before.profile.fpsNum, 30);
    QCOMPARE(before.profile.fpsDen, 1);
    const auto id = videoId(before);
    QVERIFY(!id.isEmpty());
    QVERIFY(editor.detectScenes(id, 50, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    const auto cuts = editor.sceneCuts();
    QCOMPARE(cuts.size(), 2);
    QCOMPARE(cuts[0].toMap().value("timeUs").toLongLong(), qint64(2000000));
    QCOMPARE(cuts[1].toMap().value("timeUs").toLongLong(), qint64(4000000));
    const auto thumbnail = [](const QVariant &entry, const char *key) {
        const auto url = entry.toMap().value(QLatin1String(key)).toString();
        const QString prefix = QStringLiteral("data:image/png;base64,");
        return url.startsWith(prefix) ? QImage::fromData(QByteArray::fromBase64(url.mid(prefix.size()).toLatin1()), "PNG") : QImage();
    };
    const auto previousImage = thumbnail(cuts[0], "beforeImage");
    const auto nextImage = thumbnail(cuts[0], "afterImage");
    QVERIFY(!previousImage.isNull());
    QVERIFY(!nextImage.isNull());
    QVERIFY(previousImage.pixelColor(1, 1).red() > previousImage.pixelColor(1, 1).green());
    QVERIFY(nextImage.pixelColor(1, 1).green() > nextImage.pixelColor(1, 1).red());
    QVERIFY2(!nearCut(cuts, 2866667, 80000), "Jednoklatkowy błysk uznano za cięcie");
    for (const auto &entry : cuts) {
        const auto cut = entry.toMap();
        QVERIFY(cut.value("timeUs").toLongLong() > 0);
        QVERIFY(cut.value("timeUs").toLongLong() < 6000000);
        QVERIFY(std::isfinite(cut.value("score").toDouble()));
    }
    QVERIFY(editor.project() == before);
    editor.discardScenes();
    QVERIFY(editor.sceneCuts().isEmpty());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.detectScenes(id, 50, 50));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    const auto shortMinimum = editor.sceneCuts();
    QCOMPARE(shortMinimum.size(), 2);
    QCOMPARE(shortMinimum[0].toMap().value("timeUs").toLongLong(), qint64(2000000));
    QCOMPARE(shortMinimum[1].toMap().value("timeUs").toLongLong(), qint64(4000000));
    QVERIFY(editor.detectScenes(id, 50, 3000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    const auto longMinimum = editor.sceneCuts();
    QVERIFY(longMinimum.size() <= 1);
    if (!longMinimum.isEmpty())
        QVERIFY(longMinimum.front().toMap().value("timeUs").toLongLong() >= 3000000);
    QVERIFY(editor.project() == before);
    QVERIFY(editor.detectScenes(id, 1, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    const auto low = editor.sceneCuts();
    QVERIFY(editor.detectScenes(id, 100, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    const auto high = editor.sceneCuts();
    for (const auto &entry : low)
        QVERIFY(nearCut(high, entry.toMap().value("timeUs").toLongLong(), 0));
    QVERIFY(high.size() >= low.size());
    QCOMPARE(high.size(), 2);
    QVERIFY(nearCut(high, 2000000, 0));
    QVERIFY(nearCut(high, 4000000, 0));
}

void SceneTest::vfrDetection()
{
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(vfr_.toStdWString()))));
    std::set<qint64> intervals;
    std::optional<qint64> previous;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        QVERIFY(frame.frame->presentationUs.has_value());
        const auto time = *frame.frame->presentationUs;
        if (previous) intervals.insert(time - *previous);
        previous = time;
    }
    QVERIFY2(!intervals.empty() && *intervals.begin() < 40000 && *intervals.rbegin() > 50000,
             "Fixture nie ma zmiennych odstępów PTS");
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(vfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto before = editor.project();
    QVERIFY(editor.detectScenes(videoId(before), 50, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    QVERIFY(nearCut(editor.sceneCuts(), 2000000, 80000));
    QVERIFY(nearCut(editor.sceneCuts(), 4000000, 80000));
    QVERIFY(!nearCut(editor.sceneCuts(), 2866667, 100000));
    QVERIFY(editor.project() == before);
}

void SceneTest::splitHistoryAndExport()
{
    const auto overlay = QDir(dir_).filePath("transparent.png");
    QImage transparent(320, 180, QImage::Format_ARGB32);
    transparent.fill(Qt::transparent);
    QVERIFY(transparent.save(overlay));
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(cfr_), QUrl::fromLocalFile(overlay)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto firstId = videoId(editor.project());
    QVERIFY(editor.setClipColorCorrection(firstId, .25, 1., 0.));
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
    QVERIFY(editor.addCue(QStringLiteral("Scena"), QStringLiteral("4.5"), QStringLiteral("5.0")));
    const auto cueId = QString::fromStdString(editor.project().cues.back().id);
    QVERIFY(editor.pinCue(cueId, firstId));
    const auto before = editor.project();
    QVERIFY(editor.detectScenes(videoId(before), 50, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    const auto cuts = editor.sceneCuts();
    int index = -1;
    for (int i = 0; i < cuts.size(); ++i)
        if (std::abs(cuts[i].toMap().value("timeUs").toLongLong() - 2000000) <= 40000) index = i;
    QVERIFY(index >= 0);
    QVERIFY(!editor.applySceneCuts({999}));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.applySceneCuts({index}));
    const auto after = editor.project();
    QVERIFY(after != before);
    QVERIFY(after.videoLayers == before.videoLayers);
    QCOMPARE(after.cues.size(), before.cues.size());
    QVERIFY(after.cues.front().anchor.has_value());
    QVERIFY(core::visibleCueRange(after, after.cues.front()) == core::visibleCueRange(before, before.cues.front()));
    int videoCount = 0, audioCount = 0;
    for (const auto &clip : after.clips) {
        if (clip.track == core::TrackKind::Video) {
            ++videoCount;
            QVERIFY(clip.linkId.has_value());
            QCOMPARE(clip.effects.exposureEv, .25);
            const auto pair = std::find_if(after.clips.begin(), after.clips.end(), [&](const auto &audio) {
                return audio.track == core::TrackKind::Original && audio.linkId == clip.linkId;
            });
            QVERIFY(pair != after.clips.end());
            QCOMPARE(pair->startUs, clip.startUs);
            QVERIFY(core::clipEndTime(*pair) == core::clipEndTime(clip));
        } else if (clip.track == core::TrackKind::Original) ++audioCount;
    }
    QCOMPARE(videoCount, 2);
    QCOMPARE(audioCount, 2);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == after);
    editor.showFilm();
    QVERIFY(editor.requestPreview(core::frameStartUs(59, core::Rate(30, 1))));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
                             && editor.frameGeneration() == editor.requestGeneration(), 30000);
    const auto previous = editor.previewImage().copy();
    QVERIFY(!previous.isNull());
    QVERIFY(previous.pixelColor(10, 10).red() > previous.pixelColor(10, 10).green());
    QVERIFY(editor.requestPreview(2000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
                             && editor.frameGeneration() == editor.requestGeneration(), 30000);
    const auto preview = editor.previewImage().copy();
    QVERIFY(!preview.isNull());
    QVERIFY(preview.pixelColor(10, 10).green() > preview.pixelColor(10, 10).red());
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("scene-export.mp4");
    const auto result = exporting::RenderJob(after, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, after.profile, r); });
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 59 || count == 60) {
            const auto rendered = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(rendered.pixels.data(), rendered.width, rendered.height, rendered.stride, QImage::Format_ARGB32);
            if (count == 59) QVERIFY(image.pixelColor(10, 10).red() > image.pixelColor(10, 10).green());
            else QVERIFY(image.pixelColor(10, 10).green() > image.pixelColor(10, 10).red());
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
    audio::AudioReader audio;
    QVERIFY(bool(audio.open(std::filesystem::path(output.toStdWString()))));
    QVERIFY(audio.hasAudio());
    const auto left = audio.read(48000 * 19 / 10, 4800);
    const auto right = audio.read(48000 * 21 / 10, 4800);
    QVERIFY(bool(left));
    QVERIFY(bool(right));
    const auto peak = [](const auto &samples) {
        float result = 0;
        for (const auto sample : samples) result = std::max(result, std::abs(sample));
        return result;
    };
    QVERIFY(peak(left.samples) > .02f);
    QVERIFY(peak(right.samples) > .02f);
    QVERIFY(runProcess({"-v", "error", "-xerror", "-i", output, "-map", "0:a:0", "-f", "null", "-"}));
}

void SceneTest::cancellationAndNewDocument()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(cfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto before = editor.project();
    const auto id = videoId(before);
    QVERIFY(!editor.detectScenes(id, -1, 500));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.detectScenes(id, 50, 500));
    editor.cancelScenes();
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY(editor.sceneCuts().isEmpty());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.detectScenes(id, 50, 500));
    document.newDocument();
    document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY(editor.project().clips.empty());
    QVERIFY(editor.sceneCuts().isEmpty());
}

void SceneTest::trimmedRateAndReverse()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(cfr_)});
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
    QVERIFY(editor.detectScenes(id, 50, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    QVERIFY(nearCut(editor.sceneCuts(), 1700000, 80000));
    QVERIFY(nearCut(editor.sceneCuts(), 3300000, 80000));
    QVERIFY(editor.project() == before);

    app::EditorController reverse;
    reverse.importUrls({QUrl::fromLocalFile(vfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.importing(), 30000);
    QVERIFY(reverse.appendSource(sourceId(reverse, 0)));
    const auto reverseId = videoId(reverse.project());
    QVERIFY(reverse.setClipReversed(reverseId, true));
    const auto reversed = reverse.project();
    QVERIFY(reverse.detectScenes(reverseId, 50, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!reverse.detectingScenes(), 60000);
    QVERIFY2(reverse.sceneError().isEmpty(), qPrintable(reverse.sceneError()));
    QCOMPARE(reverse.sceneCuts().size(), 2);
    reverse.showFilm();
    for (int index = 0; index < 2; ++index) {
        const auto reported = reverse.sceneCuts()[index].toMap().value("timeUs").toLongLong();
        qint64 firstNew = -1;
        const int center = index == 0 ? 60 : 120;
        for (int frame = center - 5; frame <= center + 5; ++frame) {
            const auto time = core::frameStartUs(frame, core::Rate(30, 1));
            QVERIFY(reverse.requestPreview(time));
            QTRY_VERIFY_WITH_TIMEOUT(!reverse.previewLoading() && reverse.frameRevision() == reverse.documentRevision()
                                     && reverse.frameGeneration() == reverse.requestGeneration(), 30000);
            const auto image = reverse.previewImage();
            QVERIFY(!image.isNull());
            const auto color = image.pixelColor(10, 10);
            const bool newScene = index == 0 ? color.green() > color.blue() : color.red() > color.green();
            if (newScene && firstNew < 0) firstNew = time;
        }
        QVERIFY(firstNew >= 0);
        QCOMPARE(reported, firstNew);
    }
    QVERIFY(reverse.project() == reversed);
}

void SceneTest::multiCutAnchoredCaption()
{
    for (const bool reversed : {false, true}) {
        app::EditorController editor;
        editor.importUrls({QUrl::fromLocalFile(cfr_)});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
        QVERIFY(editor.appendSource(sourceId(editor, 0)));
        QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
        const auto id = videoId(editor.project());
        if (reversed) QVERIFY(editor.setClipReversed(id, true));
        QVERIFY(editor.addCue(QStringLiteral("Tekst przez trzy sceny"), QStringLiteral("1"), QStringLiteral("5")));
        const auto cueId = QString::fromStdString(editor.project().cues.back().id);
        QVERIFY(editor.pinCue(cueId, id));
        const auto before = editor.project();
        QVERIFY(editor.detectScenes(id, 50, 500));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 60000);
        QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
        const auto cuts = editor.sceneCuts();
        QCOMPARE(cuts.size(), 2);
        QCOMPARE(cuts[0].toMap().value("timeUs").toLongLong(), qint64(2000000));
        QCOMPARE(cuts[1].toMap().value("timeUs").toLongLong(), qint64(4000000));
        QVERIFY(editor.applySceneCuts({0, 1}));
        const auto after = editor.project();
        int videos = 0, audios = 0;
        for (const auto &clip : after.clips) {
            if (clip.track == core::TrackKind::Original) ++audios;
            if (clip.track != core::TrackKind::Video) continue;
            ++videos;
            QVERIFY(clip.linkId.has_value());
            const auto pair = std::find_if(after.clips.begin(), after.clips.end(), [&](const auto &audio) {
                return audio.track == core::TrackKind::Original && audio.linkId == clip.linkId;
            });
            QVERIFY(pair != after.clips.end());
            QCOMPARE(pair->startUs, clip.startUs);
            QVERIFY(core::clipEndTime(*pair) == core::clipEndTime(clip));
        }
        QCOMPARE(videos, 3);
        QCOMPARE(audios, 3);
        QCOMPARE(after.cues.size(), size_t(3));
        std::vector<std::pair<qint64, qint64>> coverage;
        for (const auto &cue : after.cues) {
            QCOMPARE(QString::fromStdString(cue.text), QStringLiteral("Tekst przez trzy sceny"));
            QVERIFY(cue.anchor.has_value());
            const auto clip = std::find_if(after.clips.begin(), after.clips.end(), [&](const auto &item) {
                return item.track == core::TrackKind::Video && item.id == cue.anchor->clipId;
            });
            QVERIFY(clip != after.clips.end());
            const auto range = core::visibleCueRange(after, cue);
            QVERIFY(range.has_value());
            coverage.emplace_back(range->start.wholeUs, range->end.wholeUs);
        }
        std::sort(coverage.begin(), coverage.end());
        QCOMPARE(coverage[0].first, qint64(1000000));
        QCOMPARE(coverage[0].second, qint64(2000000));
        QCOMPARE(coverage[1].first, qint64(2000000));
        QCOMPARE(coverage[1].second, qint64(4000000));
        QCOMPARE(coverage[2].first, qint64(4000000));
        QCOMPARE(coverage[2].second, qint64(5000000));
        QVERIFY(editor.undo());
        QVERIFY(editor.project() == before);
        QVERIFY(editor.redo());
        QVERIFY(editor.project() == after);
    }
}

void SceneTest::longIndexedTail()
{
    const auto source = QDir(dir_).filePath("long-100001.mp4");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "color=c=gray:s=16x16:r=60",
                        "-frames:v", "100001", "-c:v", "libx264", "-preset", "ultrafast", "-threads", "2",
                        "-g", "600", "-pix_fmt", "yuv420p", "-an", source}));
    QProcess probe;
    probe.start(QFileInfo(QString::fromUtf8(FFMPEG_PATH)).dir().filePath("ffprobe.exe"),
                {"-v", "error", "-select_streams", "v:0", "-show_entries", "stream=nb_frames",
                 "-of", "default=nw=1:nk=1", source});
    QVERIFY(probe.waitForFinished(30000));
    QCOMPARE(probe.exitCode(), 0);
    QCOMPARE(probe.readAllStandardOutput().trimmed().toLongLong(), qint64(100001));
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(source)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 60, 1, false));
    const auto id = videoId(editor.project());
    const auto original = editor.project();
    if (editor.detectScenes(id, 50, 500))
        QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 180000);
    QVERIFY2(!editor.sceneError().isEmpty(), "Pełny zakres 100001 klatek musi zostać odrzucony");
    QVERIFY2(editor.sceneError().contains(QStringLiteral("100 000")), qPrintable(editor.sceneError()));
    QVERIFY(editor.project() == original);
    QVERIFY(editor.selectClip(id));
    QVERIFY(editor.beginTrim(id, app::EditorController::TrimStart));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 120000);
    QVERIFY(editor.dragTrim(1650000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 120000);
    QVERIFY2(editor.trimState().value("error").toString().isEmpty(), qPrintable(editor.trimState().value("error").toString()));
    QVERIFY(editor.commitTrim());
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 120000);
    const auto trimmed = editor.project();
    const auto clip = std::find_if(trimmed.clips.begin(), trimmed.clips.end(), [&](const auto &item) {
        return item.id == id.toStdString();
    });
    QVERIFY(clip != trimmed.clips.end());
    QVERIFY(clip->frameRange.has_value());
    QVERIFY(clip->frameRange->in.presentationIndex >= 99000);
    qInfo() << "R17 indexed tail" << clip->frameRange->in.presentationIndex
            << "to" << clip->frameRange->out.presentationIndex;
    QVERIFY(editor.detectScenes(id, 50, 500));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingScenes(), 180000);
    QVERIFY2(editor.sceneError().isEmpty(), qPrintable(editor.sceneError()));
    QVERIFY(editor.sceneCuts().isEmpty());
    QVERIFY(editor.project() == trimmed);
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *result = visibleItem(child, name)) return result;
    return nullptr;
}

void SceneTest::windowWorkflow()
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
    editor->importUrls({QUrl::fromLocalFile(cfr_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QVERIFY(editor->appendSource(sourceId(*editor, 0)));
    QVERIFY(editor->setProjectProfile(320, 180, 30, 1, false));
    const auto before = editor->project();
    QVERIFY(editor->selectClip(videoId(before)));
    auto item = [&](const QString &name) { return visibleItem(window->contentItem(), name); };
    auto click = [&](const QString &name) {
        QQuickItem *control = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((control = item(name)) && control->isEnabled(), 5000);
        const auto center = control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
    };
    click(QStringLiteral("removeMenuButton"));
    click(QStringLiteral("sceneAction"));
    click(QStringLiteral("sceneAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->detectingScenes() && editor->sceneProgress() == 100, 60000);
    QVERIFY2(editor->sceneError().isEmpty(), qPrintable(editor->sceneError()));
    QCOMPARE(editor->sceneCuts().size(), 2);
    click(QStringLiteral("sceneMinimum"));
    QTest::keyClick(window, Qt::Key_Up);
    QCOMPARE(item(QStringLiteral("sceneMinimum"))->property("value").toInt(), 550);
    auto *oldApply = item(QStringLiteral("sceneApply"));
    QVERIFY(editor->sceneCuts().isEmpty() || !oldApply || !oldApply->isEnabled());
    QVERIFY(editor->project() == before);
    click(QStringLiteral("sceneAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->detectingScenes() && editor->sceneProgress() == 100, 60000);
    QCOMPARE(editor->sceneCuts().size(), 2);
    auto *list = item(QStringLiteral("sceneResults"));
    QVERIFY(list);
    list->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    auto *dialog = window->findChild<QObject *>(QStringLiteral("sceneDialog"));
    QVERIFY(dialog);
    const auto selected = dialog->property("selectedIndices").toList();
    QCOMPARE(selected.size(), 1);
    QCOMPARE(selected.front().toInt(), 1);
    const auto imagePath = QDir(dir_).filePath(QStringLiteral("R17-scenes-%1.png")
                                                  .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(imagePath));
    qInfo().noquote() << "R17 screenshot" << imagePath;
    click(QStringLiteral("sceneApply"));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project() != before, 5000);
    int videoCount = 0;
    bool secondStart = false;
    for (const auto &clip : editor->project().clips) {
        if (clip.track != core::TrackKind::Video) continue;
        ++videoCount;
        secondStart = secondStart || clip.startUs == 4000000;
    }
    QCOMPARE(videoCount, 2);
    QVERIFY(secondStart);
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
}

QTEST_MAIN(SceneTest)
#include "tst_scenes.moc"
