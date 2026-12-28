#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "audio/AudioReader.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>

using namespace montaz;

class SilenceTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void thresholdPaddingAndPhase();
    void applyAndHistory();
    void validationAndCancel();
    void pairedVideoExport();
    void edgeSilence();
    void trimmedAtSpeed();
    void protectedLayersAndCaptions();
    void newDocumentDuringAnalysis();
    void windowWorkflow();
private:
    QString dir_;
    QString source_;
    QString silent_;
    QString video_;
    QString edges_;
};

static bool writeWave(const QString &path, bool silence, bool edges = false)
{
    constexpr int sampleRate = 48000;
    constexpr int count = 6 * sampleRate;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + count * 4);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(2) << quint32(sampleRate)
        << quint32(sampleRate * 4) << quint16(4) << quint16(16);
    out.writeRawData("data", 4);
    out << quint32(count * 4);
    for (int i = 0; i < count; ++i) {
        const double t = double(i) / sampleRate;
        const bool quiet = silence || (edges ? (t < 1.0 || t >= 5.0) : ((t >= 1.0 && t < 2.0) || (t >= 3.0 && t < 4.0)));
        const bool impulse = !silence && !edges && t >= 3.48 && t < 3.49;
        const auto value = qint16((!quiet || impulse) ? std::sin(2.0 * 3.141592653589793 * 440.0 * t) * 12000 : 0);
        out << value << qint16(-value);
    }
    return out.status() == QDataStream::Ok;
}

static QString sourceId(app::EditorController &editor, int row)
{
    return editor.sourceModel()->data(editor.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
}

void SilenceTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(SILENCE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    source_ = QDir(dir_).filePath("antiphase.wav");
    silent_ = QDir(dir_).filePath("silent.wav");
    edges_ = QDir(dir_).filePath("edges.wav");
    QVERIFY(writeWave(source_, false));
    QVERIFY(writeWave(silent_, true));
    QVERIFY(writeWave(edges_, false, true));
    const auto videoOnly = QDir(dir_).filePath("video-only.mp4");
    video_ = QDir(dir_).filePath("paired.mov");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-f", "lavfi", "-i",
        "testsrc2=s=320x180:r=30:d=6", "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", videoOnly});
    QVERIFY(ffmpeg.waitForFinished(60000));
    QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-i", videoOnly,
        "-i", source_, "-c:v", "copy", "-c:a", "pcm_s16le", video_});
    QVERIFY(ffmpeg.waitForFinished(60000));
    QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
}

void SilenceTest::edgeSilence()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(edges_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 1000000));
    const auto id = QString::fromStdString(editor.project().clips.back().id);
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    const auto ranges = editor.silenceRanges();
    QCOMPARE(ranges.size(), 2);
    const auto first = ranges.front().toMap();
    const auto last = ranges.back().toMap();
    QVERIFY(std::abs(first.value("startUs").toLongLong() - 1100000) <= 50000);
    QVERIFY(std::abs(first.value("endUs").toLongLong() - 1900000) <= 50000);
    QVERIFY(std::abs(last.value("startUs").toLongLong() - 6100000) <= 50000);
    QVERIFY(std::abs(last.value("endUs").toLongLong() - 6900000) <= 50000);
    QVERIFY(editor.detectSilence(id, -40, 350, 0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    const auto fullEdges = editor.silenceRanges();
    QCOMPARE(fullEdges.size(), 2);
    QVERIFY(std::abs(fullEdges.front().toMap().value("startUs").toLongLong() - 1000000) <= 10000);
    QVERIFY(std::abs(fullEdges.back().toMap().value("endUs").toLongLong() - 7000000) <= 10000);
    const auto before = editor.project();
    QVERIFY(editor.applySilenceCuts({0, 1}, true));
    qint64 remainingUs = 0;
    for (const auto &clip : editor.project().clips)
        if (clip.track == core::TrackKind::Voice)
            remainingUs += core::clipEndTime(clip).wholeUs - clip.startUs;
    QVERIFY(std::abs(remainingUs - 4000000) <= 20000);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
}

void SilenceTest::thresholdPaddingAndPhase()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(source_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 2000000));
    const auto original = editor.project();
    const auto id = QString::fromStdString(original.clips.back().id);
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    const auto ranges = editor.silenceRanges();
    QVERIFY(ranges.size() >= 2);
    const auto first = ranges.front().toMap();
    QVERIFY(std::abs(first.value("startUs").toLongLong() - 3100000) <= 50000);
    QVERIFY(std::abs(first.value("endUs").toLongLong() - 3900000) <= 50000);
    for (const auto &entry : ranges) {
        const auto range = entry.toMap();
        QVERIFY(range.value("endUs").toLongLong() > range.value("startUs").toLongLong());
        QVERIFY(range.value("startUs").toLongLong() >= 2000000);
        QVERIFY(range.value("endUs").toLongLong() <= 8000000);
        const auto start = range.value("startUs").toLongLong();
        const auto end = range.value("endUs").toLongLong();
        QVERIFY2(end <= 5480000 || start >= 5490000, "Zakres ciszy obejmuje impuls 10 ms");
    }
    QVERIFY(editor.project() == original);
    editor.discardSilence();
    QVERIFY(editor.silenceRanges().isEmpty());
    QVERIFY(editor.project() == original);
    QVERIFY(editor.detectSilence(id, -40, 1100, 0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    QVERIFY(editor.silenceRanges().isEmpty());
    QVERIFY(editor.detectSilence(id, -40, 350, 0));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(!editor.silenceRanges().isEmpty());
    const auto unpadded = editor.silenceRanges().front().toMap();
    QVERIFY(std::abs(unpadded.value("startUs").toLongLong() - 3000000) <= 50000);
    QVERIFY(std::abs(unpadded.value("endUs").toLongLong() - 4000000) <= 50000);
    QVERIFY(editor.detectSilence(id, -6, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(!editor.silenceError().isEmpty());
    QVERIFY(editor.silenceRanges().isEmpty());
    QVERIFY(editor.project() == original);
}

void SilenceTest::applyAndHistory()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(source_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 0));
    const auto id = QString::fromStdString(editor.project().clips.back().id);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 8000000));
    const auto before = editor.project();
    const auto laterId = before.clips.back().id;
    const auto laterStart = before.clips.back().startUs;
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    QVERIFY(editor.silenceRanges().size() >= 2);
    QVERIFY(!editor.applySilenceCuts({}, false));
    QVERIFY(!editor.applySilenceCuts({0, 0}, false));
    QVERIFY(!editor.applySilenceCuts({999}, false));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.applySilenceCuts({0}, false));
    const auto after = editor.project();
    QVERIFY(after != before);
    const auto later = std::find_if(after.clips.begin(), after.clips.end(), [&](const auto &clip) { return clip.id == laterId; });
    QVERIFY(later != after.clips.end());
    QCOMPARE(later->startUs, laterStart);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == after);
}

void SilenceTest::validationAndCancel()
{
    app::EditorController editor;
    QVERIFY(!editor.detectSilence(QString(), -40, 500, 100));
    editor.importUrls({QUrl::fromLocalFile(silent_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 0));
    const auto before = editor.project();
    const auto id = QString::fromStdString(before.clips.back().id);
    QVERIFY(!editor.detectSilence(id, 10, 500, 100));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(!editor.silenceError().isEmpty());
    QVERIFY(editor.silenceRanges().isEmpty());
    QVERIFY(editor.project() == before);
    editor.discardSilence();
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    editor.cancelSilence();
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(editor.silenceRanges().isEmpty());
    QVERIFY(editor.project() == before);
}

void SilenceTest::pairedVideoExport()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    const auto source = sourceId(editor, 0);
    QVERIFY(editor.appendSource(source));
    QVERIFY(editor.appendSource(source));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto original = editor.project();
    const auto firstVideo = std::find_if(original.clips.begin(), original.clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(firstVideo != original.clips.end());
    const auto id = QString::fromStdString(firstVideo->id);
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    const auto ranges = editor.silenceRanges();
    QVERIFY(!ranges.isEmpty());
    const auto cut = ranges.front().toMap();
    const auto cutLength = cut.value("endUs").toLongLong() - cut.value("startUs").toLongLong();
    QVERIFY(editor.applySilenceCuts({0}, true));
    const auto changed = editor.project();
    QVERIFY(changed != original);
    const auto lastVideo = std::find_if(original.clips.rbegin(), original.clips.rend(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(lastVideo != original.clips.rend());
    const auto moved = std::find_if(changed.clips.begin(), changed.clips.end(),
        [&](const auto &clip) { return clip.id == lastVideo->id; });
    QVERIFY(moved != changed.clips.end());
    QVERIFY(std::abs(moved->startUs - (lastVideo->startUs - cutLength)) <= 40000);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == original);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == changed);
    editor.showFilm();
    QVERIFY(editor.requestPreview(2400000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision()
        && editor.frameGeneration() == editor.requestGeneration(), 30000);
    const auto preview = editor.previewImage().copy();
    QVERIFY(!preview.isNull());
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto output = QDir(dir_).filePath("silence-cut.mp4");
    const auto result = exporting::RenderJob(changed, settings).run(
        std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
            return exporting::verifyOutput(file, changed.profile, r);
        });
    QVERIFY(result.videoFrames > 0);
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        if (count == 72) {
            const auto rendered = render::renderCpuFrame(*frame.frame, 320, 180);
            const QImage image(rendered.pixels.data(), rendered.width, rendered.height, rendered.stride, QImage::Format_ARGB32);
            const auto a = preview.pixelColor(80, 80);
            const auto b = image.pixelColor(80, 80);
            QVERIFY(std::abs(a.red() - b.red()) < 25);
            QVERIFY(std::abs(a.green() - b.green()) < 25);
            QVERIFY(std::abs(a.blue() - b.blue()) < 25);
        }
        ++count;
    }
    QCOMPARE(count, result.videoFrames);
    audio::AudioReader audio;
    QVERIFY(bool(audio.open(std::filesystem::path(output.toStdWString()))));
    QVERIFY(audio.hasAudio());
    const auto loud = audio.read(48000 * 14 / 10, 4800);
    const auto quiet = audio.read(48000 * 24 / 10, 4800);
    QVERIFY(bool(loud));
    QVERIFY(bool(quiet));
    const auto peak = [](const auto &samples) {
        float result = 0;
        for (const auto sample : samples) result = std::max(result, std::abs(sample));
        return result;
    };
    QVERIFY(peak(loud.samples) > .05f);
    QVERIFY(peak(quiet.samples) < .02f);
    QProcess decode;
    decode.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", output,
                                                  "-map", "0:a:0", "-f", "null", "-"});
    QVERIFY(decode.waitForFinished(120000));
    QVERIFY2(decode.exitCode() == 0, decode.readAllStandardError().constData());
}

void SilenceTest::trimmedAtSpeed()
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
    QVERIFY(editor.selectClip(id));
    QVERIFY(editor.beginTrim(id, app::EditorController::TrimStart));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
    QVERIFY(editor.dragTrim(500000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value("loading").toBool(), 30000);
    QVERIFY(editor.commitTrim());
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
    QVERIFY(editor.setClipRate(id, 5, 4));
    const auto before = editor.project();
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY2(editor.silenceError().isEmpty(), qPrintable(editor.silenceError()));
    const auto ranges = editor.silenceRanges();
    QVERIFY(!ranges.isEmpty());
    const auto first = ranges.front().toMap();
    QVERIFY(std::abs(first.value("startUs").toLongLong() - 1000000) <= 80000);
    QVERIFY(std::abs(first.value("endUs").toLongLong() - 1600000) <= 80000);
    QVERIFY(editor.project() == before);
}

void SilenceTest::protectedLayersAndCaptions()
{
    const auto png = QDir(dir_).filePath("layer.png");
    QImage image(320, 180, QImage::Format_ARGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(png));
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(png)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    const auto original = editor.project();
    const auto shot = std::find_if(original.clips.begin(), original.clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(shot != original.clips.end());
    const auto id = QString::fromStdString(shot->id);
    QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 1000000));
    const auto withLayer = editor.project();
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(!editor.silenceRanges().isEmpty());
    QVERIFY(!editor.applySilenceCuts({0}, true));
    QVERIFY(editor.project() == withLayer);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == original);
    QVERIFY(editor.addCue(QStringLiteral("Chroniony napis"), QStringLiteral("1.2"), QStringLiteral("1.6")));
    const auto withCaption = editor.project();
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(!editor.silenceRanges().isEmpty());
    QVERIFY(!editor.applySilenceCuts({0}, true));
    QVERIFY(editor.project() == withCaption);
}

void SilenceTest::newDocumentDuringAnalysis()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(source_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 0));
    const auto id = QString::fromStdString(editor.project().clips.back().id);
    QVERIFY(editor.detectSilence(id, -40, 350, 100));
    document.newDocument();
    document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.detectingSilence(), 30000);
    QVERIFY(editor.project().clips.empty());
    QVERIFY(editor.silenceRanges().isEmpty());
    QVERIFY(!editor.applySilenceCuts({0}, false));
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *result = visibleItem(child, name)) return result;
    return nullptr;
}

void SilenceTest::windowWorkflow()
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
    editor->importUrls({QUrl::fromLocalFile(source_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QVERIFY(editor->addAudioSource(sourceId(*editor, 0), int(app::ClipModel::Voice), 0));
    const auto before = editor->project();
    QVERIFY(editor->selectClip(QString::fromStdString(before.clips.back().id)));
    auto item = [&](const QString &name) { return visibleItem(window->contentItem(), name); };
    auto click = [&](const QString &name) {
        QQuickItem *control = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((control = item(name)) && control->isEnabled(), 5000);
        const auto center = control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
    };
    click(QStringLiteral("removeMenuButton"));
    click(QStringLiteral("silenceAction"));
    QTRY_VERIFY_WITH_TIMEOUT(item(QStringLiteral("silenceMinimum")), 5000);
    click(QStringLiteral("silenceMinimum"));
    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(item(QStringLiteral("silenceMinimum"))->property("value").toInt(), 350);
    click(QStringLiteral("silenceAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->detectingSilence() && editor->silenceProgress() == 100, 30000);
    QVERIFY2(editor->silenceError().isEmpty(), qPrintable(editor->silenceError()));
    QVERIFY(editor->silenceRanges().size() >= 2);
    click(QStringLiteral("silenceMinimum"));
    QTest::keyClick(window, Qt::Key_Up);
    QCOMPARE(item(QStringLiteral("silenceMinimum"))->property("value").toInt(), 400);
    auto *oldApply = item(QStringLiteral("silenceApply"));
    QVERIFY(editor->silenceRanges().isEmpty() || !oldApply || !oldApply->isEnabled());
    QVERIFY(editor->project() == before);
    click(QStringLiteral("silenceAnalyze"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->detectingSilence() && editor->silenceProgress() == 100, 30000);
    QVERIFY2(editor->silenceError().isEmpty(), qPrintable(editor->silenceError()));
    QVERIFY(editor->silenceRanges().size() >= 2);
    auto *list = item(QStringLiteral("silenceResults"));
    QVERIFY(list);
    list->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_Space);
    auto *dialog = window->findChild<QObject *>(QStringLiteral("silenceDialog"));
    QVERIFY(dialog);
    const auto selected = dialog->property("summary").toMap().value("indices").toList();
    QCOMPARE(selected.size(), editor->silenceRanges().size() - 1);
    QVERIFY(!selected.contains(0));
    click(QStringLiteral("silenceCloseGaps"));
    QVERIFY(!item(QStringLiteral("silenceCloseGaps"))->property("checked").toBool());
    const auto imagePath = QDir(dir_).filePath(QStringLiteral("R16-silence-%1.png")
                                                  .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(imagePath));
    qInfo().noquote() << "R16 screenshot" << imagePath;
    click(QStringLiteral("silenceApply"));
    QTRY_VERIFY_WITH_TIMEOUT(editor->project() != before, 5000);
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
}

QTEST_MAIN(SilenceTest)
#include "tst_silence.moc"
