#include "app/EditorController.h"
#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/SourceModel.h"
#include "audio/Transcription.h"
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>
#include <algorithm>

using namespace montaz;

class TranscriptionTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void narrationAndUndo();
    void cancellation();
    void missingAudio();
    void missingDependencies();
    void conflictAndDiscard();
    void pairedVideoRateAndTrim();
    void isolatedSilentTrack();
    void newDocumentDuringAnalysis();
    void windowWorkflow();
private:
    QString dir_;
    QString wav_;
};

void TranscriptionTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(TRANSCRIPTION_OUTPUT_PATH))
               .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    const auto tempDir = QDir(dir_).filePath("temp");
    QVERIFY(QDir().mkpath(tempDir));
    qputenv("TEMP", QDir::toNativeSeparators(tempDir).toLocal8Bit());
    qputenv("TMP", QDir::toNativeSeparators(tempDir).toLocal8Bit());
    QCOMPARE(QDir::cleanPath(QDir::tempPath()), QDir::cleanPath(tempDir));
    wav_ = QDir(dir_).filePath("paulina.wav");
    QFile script(QDir(dir_).filePath("voice.ps1"));
    QVERIFY(script.open(QIODevice::WriteOnly));
    const QString code = QStringLiteral(
        "Add-Type -AssemblyName System.Speech\n"
        "$s=New-Object System.Speech.Synthesis.SpeechSynthesizer\n"
        "$s.SelectVoice('Microsoft Paulina Desktop')\n"
        "$f=New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(16000,"
        "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,"
        "[System.Speech.AudioFormat.AudioChannel]::Mono)\n"
        "$s.SetOutputToWaveFile($args[0],$f)\n"
        "$s.Speak('Dzie\u0144 dobry, dzisiaj nagrywamy kr\u00f3tki film. "
        "Za chwil\u0119 pojawi\u0105 si\u0119 polskie napisy.')\n"
        "$s.SetOutputToNull()\n"
        "$s.SetOutputToWaveFile($args[1],$f)\n"
        "$s.SpeakSsml('<speak version=\"1.0\" xml:lang=\"pl-PL\"><break time=\"1000ms\"/>Dzie\u0144 dobry, dzisiaj nagrywamy kr\u00f3tki film. Za chwil\u0119 pojawi\u0105 si\u0119 polskie napisy.</speak>')\n"
        "$s.Dispose()\n");
    script.write("\xef\xbb\xbf", 3);
    script.write(code.toUtf8());
    script.close();
    QProcess speech;
    speech.start("powershell.exe", {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script.fileName(), wav_, QDir(dir_).filePath("paulina-delayed.wav")});
    QVERIFY(speech.waitForFinished(30000));
    QVERIFY2(speech.exitCode() == 0, speech.readAllStandardError().constData());
    QVERIFY(QFile::exists(wav_));
}

void TranscriptionTest::narrationAndUndo()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 1);
    const auto sourceId = editor.sourceModel()->data(editor.sourceModel()->index(0, 0),
                                                    app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.addAudioSource(sourceId, int(app::ClipModel::Voice), 2000000));
    const auto before = editor.project();
    QVERIFY(!before.clips.empty());
    const auto id = QString::fromStdString(before.clips.back().id);
    QVERIFY(editor.transcribeClip(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.transcribing(), 300000);
    QVERIFY2(editor.transcriptionError().isEmpty(), qPrintable(editor.transcriptionError()));
    const auto draft = editor.transcriptionDraft();
    QVERIFY(!draft.isEmpty());
    QString text;
    for (const auto &entry : draft) {
        const auto cue = entry.toMap();
        QVERIFY(cue.value("startUs").toLongLong() >= 2000000);
        QVERIFY(cue.value("endUs").toLongLong() > cue.value("startUs").toLongLong());
        text += cue.value("text").toString();
    }
    QVERIFY2(text.contains(QStringLiteral("Dzie\u0144"), Qt::CaseInsensitive), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("napisy"), Qt::CaseInsensitive), qPrintable(text));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.acceptTranscription());
    QVERIFY(!editor.project().cues.empty());
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
    QVERIFY(editor.redo());
    QVERIFY(!editor.project().cues.empty());
    QVERIFY(QDir(QDir::tempPath()).entryList({"MontazWhisper-*"}, QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    const auto srtPath = QDir(dir_).filePath("recognized.srt");
    QVERIFY(editor.saveSrt(QUrl::fromLocalFile(srtPath)));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.srtBusy(), 30000);
    QFile srt(srtPath);
    QVERIFY(srt.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(srt.readAll()).contains(QStringLiteral("Dzie\u0144"), Qt::CaseInsensitive));
}

void TranscriptionTest::cancellation()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    const auto sourceId = editor.sourceModel()->data(editor.sourceModel()->index(0, 0),
                                                    app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.addAudioSource(sourceId, int(app::ClipModel::Voice), 0));
    const auto before = editor.project();
    QVERIFY(editor.transcribeClip(QString::fromStdString(before.clips.back().id)));
    QTRY_VERIFY_WITH_TIMEOUT(editor.transcriptionProgress() >= 40, 30000);
    editor.cancelTranscription();
    QTRY_VERIFY_WITH_TIMEOUT(!editor.transcribing(), 30000);
    QVERIFY(editor.transcriptionDraft().isEmpty());
    QVERIFY(editor.project() == before);
    QVERIFY(!editor.acceptTranscription());
    editor.discardTranscription();
    QVERIFY(editor.transcriptionError().isEmpty());
    QVERIFY(QDir(QDir::tempPath()).entryList({"MontazWhisper-*"}, QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
}

void TranscriptionTest::missingAudio()
{
    app::EditorController editor;
    const auto before = editor.project();
    QVERIFY(!editor.transcribeClip(QString()));
    QVERIFY(!editor.transcriptionError().isEmpty());
    QVERIFY(editor.project() == before);
}

void TranscriptionTest::missingDependencies()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    const auto sourceId = editor.sourceModel()->data(editor.sourceModel()->index(0, 0),
                                                    app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.addAudioSource(sourceId, int(app::ClipModel::Voice), 0));
    const auto before = editor.project();
    const auto emptyRuntime = QDir(dir_).filePath("missing-runtime");
    QVERIFY(QDir().mkpath(emptyRuntime));
    const auto result = audio::transcribeAudio(before.profile, before.clips.back(), before.sources.front(),
                                               emptyRuntime, {}, [](int) {});
    QVERIFY(!result.error.isEmpty());
    QVERIFY(result.cues.empty());
    QVERIFY(editor.project() == before);
    const auto exe = QDir(QCoreApplication::applicationDirPath()).filePath("whisper/whisper-cli.exe");
    QVERIFY(QFile::copy(exe, QDir(emptyRuntime).filePath("whisper-cli.exe")));
    const auto withoutModel = audio::transcribeAudio(before.profile, before.clips.back(), before.sources.front(),
                                                     emptyRuntime, {}, [](int) {});
    QVERIFY(withoutModel.error.contains(QStringLiteral("model"), Qt::CaseInsensitive));
    QVERIFY(withoutModel.cues.empty());
    QVERIFY(editor.project() == before);
}

void TranscriptionTest::conflictAndDiscard()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    const auto sourceId = editor.sourceModel()->data(editor.sourceModel()->index(0, 0),
                                                    app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.addAudioSource(sourceId, int(app::ClipModel::Voice), 0));
    const auto id = QString::fromStdString(editor.project().clips.back().id);
    QVERIFY(editor.addCue(QStringLiteral("Istniej\u0105cy napis"), QStringLiteral("0"), QStringLiteral("2")));
    const auto before = editor.project();
    QVERIFY(editor.transcribeClip(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.transcribing(), 300000);
    QVERIFY2(editor.transcriptionError().isEmpty(), qPrintable(editor.transcriptionError()));
    QVERIFY(!editor.transcriptionDraft().isEmpty());
    QVERIFY(!editor.acceptTranscription());
    QVERIFY(!editor.transcriptionError().isEmpty());
    QVERIFY(editor.project() == before);
    editor.discardTranscription();
    QVERIFY(editor.transcriptionDraft().isEmpty());
    QVERIFY(editor.project() == before);
}

void TranscriptionTest::pairedVideoRateAndTrim()
{
    const auto silentVideo = QDir(dir_).filePath("silent-video.mp4");
    const auto video = QDir(dir_).filePath("speech-video.mov");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH),
                 {"-v", "error", "-nostdin", "-f", "lavfi", "-i", "color=c=blue:s=320x180:r=30:d=7.4",
                  "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", silentVideo});
    QVERIFY(ffmpeg.waitForFinished(60000));
    QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH),
                 {"-v", "error", "-nostdin", "-i", silentVideo, "-i", QDir(dir_).filePath("paulina-delayed.wav"),
                  "-c:v", "copy", "-c:a", "pcm_s16le", video});
    QVERIFY(ffmpeg.waitForFinished(60000));
    QVERIFY2(ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(video), QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 2);
    const auto videoSource = editor.sourceModel()->data(editor.sourceModel()->index(0, 0),
                                                       app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.appendSource(videoSource));
    const auto videoClip = std::find_if(editor.project().clips.begin(), editor.project().clips.end(),
        [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(videoClip != editor.project().clips.end());
    const auto id = QString::fromStdString(videoClip->id);
    QVERIFY(editor.selectClip(id));
    QVERIFY(editor.beginTrim(id, app::EditorController::TrimStart));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value(QStringLiteral("loading")).toBool(), 30000);
    QVERIFY(editor.dragTrim(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimState().value(QStringLiteral("loading")).toBool(), 30000);
    QVERIFY(editor.commitTrim());
    QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(), 30000);
    QVERIFY(editor.setClipRate(id, 5, 4));
    const auto before = editor.project();
    const auto selected = std::find_if(before.clips.begin(), before.clips.end(),
        [&](const auto &clip) { return clip.id == id.toStdString(); });
    QVERIFY(selected != before.clips.end());
    QVERIFY(selected->startUs >= 900000);
    const auto audio = std::find_if(before.clips.begin(), before.clips.end(),
        [&](const auto &clip) { return selected->linkId && clip.linkId == selected->linkId && clip.track == core::TrackKind::Original; });
    QVERIFY(audio != before.clips.end());
    const auto endUs = core::clipEndTime(*audio).wholeUs;
    QVERIFY(editor.transcribeClip(id));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.transcribing(), 300000);
    QVERIFY2(editor.transcriptionError().isEmpty(), qPrintable(editor.transcriptionError()));
    const auto draft = editor.transcriptionDraft();
    QVERIFY(!draft.isEmpty());
    QString recognized;
    for (const auto &item : draft) {
        const auto cue = item.toMap();
        QVERIFY(cue.value("startUs").toLongLong() >= audio->startUs);
        QVERIFY(cue.value("endUs").toLongLong() <= endUs);
        recognized += cue.value("text").toString();
    }
    QVERIFY2(recognized.contains(QStringLiteral("napisy"), Qt::CaseInsensitive), qPrintable(recognized));
    QVERIFY(editor.project() == before);
    editor.discardTranscription();
}

void TranscriptionTest::isolatedSilentTrack()
{
    const auto silence = QDir(dir_).filePath("silence.wav");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-f", "lavfi", "-i",
        "anullsrc=r=16000:cl=mono", "-t", "6", silence});
    QVERIFY(ffmpeg.waitForFinished(30000));
    QCOMPARE(ffmpeg.exitCode(), 0);
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(silence), QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 2);
    const auto first = editor.sourceModel()->data(editor.sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
    const auto second = editor.sourceModel()->data(editor.sourceModel()->index(1, 0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.addAudioSource(first, int(app::ClipModel::Voice), 0));
    const auto silentId = QString::fromStdString(editor.project().clips.back().id);
    QVERIFY(editor.addAudioSource(second, int(app::ClipModel::Music), 0));
    const auto before = editor.project();
    QVERIFY(editor.transcribeClip(silentId));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.transcribing(), 30000);
    QVERIFY(!editor.transcriptionError().isEmpty());
    QVERIFY(editor.transcriptionDraft().isEmpty());
    QVERIFY(editor.project() == before);
}

void TranscriptionTest::newDocumentDuringAnalysis()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    const auto sourceId = editor.sourceModel()->data(editor.sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.addAudioSource(sourceId, int(app::ClipModel::Voice), 0));
    const auto id = QString::fromStdString(editor.project().clips.back().id);
    QDir temp(QDir::tempPath());
    const auto existing = temp.entryList({"MontazWhisper-*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    QVERIFY(editor.transcribeClip(id));
    document.newDocument();
    document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.transcribing(), 30000);
    QVERIFY(editor.project().clips.empty());
    QVERIFY(editor.transcriptionDraft().isEmpty());
    QVERIFY(!editor.acceptTranscription());
    const auto after = temp.entryList({"MontazWhisper-*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const auto &name : after)
        QVERIFY2(existing.contains(name), qPrintable(name));
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible())
        return root;
    for (auto *child : root->childItems())
        if (auto *item = visibleItem(child, name))
            return item;
    return nullptr;
}

void TranscriptionTest::windowWorkflow()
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
    editor->importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    const auto sourceId = editor->sourceModel()->data(editor->sourceModel()->index(0, 0),
                                                      app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor->addAudioSource(sourceId, int(app::ClipModel::Voice), 2000000));
    const auto id = QString::fromStdString(editor->project().clips.back().id);
    QVERIFY(editor->selectClip(id));
    auto click = [&](const QString &name) {
        QQuickItem *item = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((item = visibleItem(window->contentItem(), name)) && item->isEnabled(), 5000);
        const auto center = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
    };
    click(QStringLiteral("cueMenuButton"));
    click(QStringLiteral("transcribeAction"));
    QTRY_VERIFY_WITH_TIMEOUT(editor->transcribing(), 10000);
    const auto during = editor->project();
    QTest::keyClick(window, Qt::Key_S);
    QTest::keyClick(window, Qt::Key_Delete);
    QVERIFY(editor->project() == during);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->transcribing(), 300000);
    QVERIFY2(editor->transcriptionError().isEmpty(), qPrintable(editor->transcriptionError()));
    QVERIFY(!editor->transcriptionDraft().isEmpty());
    const auto imagePath = QDir(dir_).filePath(QStringLiteral("R15-transcription-%1.png")
                                                  .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(imagePath));
    qInfo().noquote() << "R15 screenshot" << imagePath;
    click(QStringLiteral("transcriptionAccept"));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->project().cues.empty(), 5000);
    const auto accepted = editor->project();
    QVERIFY(editor->selectClip(id));
    click(QStringLiteral("cueMenuButton"));
    click(QStringLiteral("transcribeAction"));
    QTRY_VERIFY_WITH_TIMEOUT(editor->transcribing(), 10000);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->transcribing(), 30000);
    QVERIFY(editor->transcriptionDraft().isEmpty());
    QVERIFY(editor->project() == accepted);
}

QTEST_MAIN(TranscriptionTest)
#include "tst_transcription.moc"
