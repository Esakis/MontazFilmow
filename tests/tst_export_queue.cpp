#include "ExportTestSupport.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/SourceModel.h"
#include "app/DocumentController.h"
#include "cache/CacheStore.h"
#include "preview/TimelineMedia.h"
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <windows.h>

using namespace montaz;
using app::EditorController;
using app::ExportController;

namespace {
QString testDir()
{
    const auto dir = QDir(QString::fromUtf8(QUEUE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    need(QDir().mkpath(dir), QStringLiteral("Nie można utworzyć katalogu testu"));
    return dir;
}
QString sourceId(EditorController &editor, int row)
{
    return editor.sourceModel()->data(editor.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
}
QString videoId(const core::Project &project)
{
    for (const auto &clip : project.clips)
        if (clip.track == core::TrackKind::Video) return QString::fromStdString(clip.id);
    return {};
}
void setup(EditorController &editor, const QString &dir)
{
    cache::CacheStore::Options cache;
    cache.directory = QDir(dir).filePath("cache");
    cache.limitBytes = 500000000;
    editor.timelineMedia()->configureDiskCache(cache, false);
    const auto a = QDir(dir).filePath("A.mp4");
    const auto b = QDir(dir).filePath("B.mp4");
    QVERIFY(QFile::copy(fixture("A.mp4"), a));
    QVERIFY(QFile::copy(fixture("B.mp4"), b));
    editor.importUrls({QUrl::fromLocalFile(a), QUrl::fromLocalFile(b)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 2);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
}
QString stateAt(const ExportController &exporter, int row)
{
    const auto items = exporter.queueItems();
    return row >= 0 && row < items.size() ? items[row].toMap().value("state").toString() : QString();
}
QUrl destinationAt(const ExportController &exporter, int row)
{
    const auto items = exporter.queueItems();
    return row >= 0 && row < items.size() ? items[row].toMap().value("destination").toUrl() : QUrl();
}
void noPartials(const QString &dir)
{
    const auto partials = QDir(dir).entryList({"*.partial*"}, QDir::Files | QDir::Hidden);
    QVERIFY2(partials.isEmpty(), qPrintable(partials.join(',')));
}
QJsonObject probeFile(const QString &file, const QString &log)
{
    const auto data = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-count_frames", "-show_streams",
        "-show_format", "-of", "json", file}, log);
    const auto doc = QJsonDocument::fromJson(data);
    need(doc.isObject(), QStringLiteral("Błędny wynik ffprobe"));
    return doc.object();
}
void inspectOutput(const QString &file, const QString &base, const QString &codec, int frames, int seconds)
{
    const auto metadata = probeFile(file, base + "-probe.txt");
    int video = 0, audio = 0;
    for (const auto &item : metadata.value("streams").toArray()) {
        const auto stream = item.toObject();
        if (stream.value("codec_type").toString() == "video") {
            ++video;
            need(stream.value("codec_name").toString() == codec, QStringLiteral("Błędny kodek migawki"));
            need(stream.value("nb_read_frames").toString().toInt() == frames, QStringLiteral("Błędna liczba klatek"));
            need(std::abs(stream.value("duration").toString().toDouble() - seconds) < .02, QStringLiteral("Błędny czas obrazu"));
        } else if (stream.value("codec_type").toString() == "audio") {
            ++audio;
            need(stream.value("codec_name").toString() == "aac", QStringLiteral("Brak AAC"));
            need(std::abs(stream.value("duration").toString().toDouble() - seconds) < .05, QStringLiteral("Błędny czas audio"));
        }
    }
    need(video == 1 && audio == 1, QStringLiteral("Błędne strumienie"));
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", file,
        "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, base + "-decode.txt");
}
QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *found = visibleItem(child, name)) return found;
    return nullptr;
}
bool click(QQuickWindow *window, QQuickItem *item)
{
    if (!item || !item->isEnabled() || !item->isVisible()) return false;
    const auto pos = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    if (!QRect(QPoint(), window->size()).contains(pos)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pos);
    return true;
}
bool acceptOwnedSaveDialog(const QString &target)
{
    struct Search { DWORD pid; HWND dialog = nullptr; } search{GetCurrentProcessId()};
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto &value = *reinterpret_cast<Search *>(parameter);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid != value.pid) return TRUE;
        wchar_t cls[64]{}, title[256]{};
        GetClassNameW(window, cls, 64);
        GetWindowTextW(window, title, 256);
        if (IsWindowVisible(window) && QString::fromWCharArray(cls) == QStringLiteral("#32770")
            && QString::fromWCharArray(title).startsWith(QStringLiteral("Wybierz"))) {
            value.dialog = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    if (!search.dialog) return false;
    struct Edits { HWND item = nullptr; LONG bottom = std::numeric_limits<LONG>::min(); } edits;
    EnumChildWindows(search.dialog, [](HWND window, LPARAM parameter) -> BOOL {
        auto &value = *reinterpret_cast<Edits *>(parameter);
        wchar_t cls[64]{}; RECT rect{};
        GetClassNameW(window, cls, 64);
        if (IsWindowVisible(window) && IsWindowEnabled(window) && QString::fromWCharArray(cls) == QStringLiteral("Edit")
            && GetWindowRect(window, &rect) && rect.bottom > value.bottom) {
            value.item = window;
            value.bottom = rect.bottom;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&edits));
    if (!edits.item) return false;
    const auto native = QDir::toNativeSeparators(target).toStdWString();
    DWORD_PTR accepted = 0;
    if (!SendMessageTimeoutW(edits.item, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(native.c_str()),
                             SMTO_ABORTIFHUNG, 2000, &accepted) || !accepted) return false;
    const auto ok = GetDlgItem(search.dialog, IDOK);
    return ok && PostMessageW(ok, BM_CLICK, 0, 0);
}
}

class ExportQueueTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void snapshotsAndOrder();
    void pauseAndResume();
    void cancelCurrentAndAll();
    void errorsAndCollisions();
    void windowWorkflow();
    void closeWithQueue();
};

void ExportQueueTest::snapshotsAndOrder()
{
    try {
        const auto dir = testDir();
        EditorController editor;
        setup(editor, dir);
        if (QTest::currentTestFailed()) return;
        const auto firstClip = videoId(editor.project());
        QVERIFY(!firstClip.isEmpty());
        QVERIFY(editor.setClipColorEffects(firstClip, .8, 1.1, .05));
        QVERIFY(editor.addCue("Pierwszy", "1", "3"));
        ExportController exporter;
        exporter.setEncoderChoice(ExportController::Cpu);
        exporter.setCodecChoice(ExportController::H264);
        exporter.setCaptionMode(ExportController::BurnIn);
        const auto first = QUrl::fromLocalFile(QDir(dir).filePath("first-h264.mp4"));
        QVERIFY(exporter.enqueue(&editor, first, {}, {}));
        const auto firstCodec = exporter.queueItems()[0].toMap().value("codec");
        QVERIFY(firstCodec.isValid());

        QVERIFY(editor.setClipColorEffects(firstClip, 0., 1., 0.));
        QVERIFY(editor.appendSource(sourceId(editor, 1)));
        QVERIFY(editor.addCue("Drugi", "6", "8"));
        exporter.setCodecChoice(ExportController::Hevc);
        const auto second = QUrl::fromLocalFile(QDir(dir).filePath("second-hevc.mp4"));
        QVERIFY(exporter.enqueue(&editor, second, {}, {}));

        exporter.setCodecChoice(ExportController::Av1);
        exporter.setCaptionMode(ExportController::SeparateSrt);
        const auto third = QUrl::fromLocalFile(QDir(dir).filePath("third-av1.mp4"));
        QVERIFY(exporter.enqueue(&editor, third, {}, {}));
        QCOMPARE(exporter.queueItems().size(), 3);
        QCOMPARE(exporter.queueItems()[0].toMap().value("codec"), firstCodec);
        QVERIFY(exporter.queueItems()[1].toMap().value("codec") != firstCodec);
        QVERIFY(exporter.queueItems()[2].toMap().value("codec") != firstCodec);
        QVERIFY(exporter.queueItems()[2].toMap().value("codec") != exporter.queueItems()[1].toMap().value("codec"));
        for (int i = 0; i < 3; ++i) QCOMPARE(stateAt(exporter, i), QStringLiteral("pending"));
        QVERIFY(exporter.moveQueued(2, 1));
        QCOMPARE(destinationAt(exporter, 0), first);
        QCOMPARE(destinationAt(exporter, 1), third);
        QCOMPARE(destinationAt(exporter, 2), second);
        QVERIFY(editor.setClipColorEffects(firstClip, 1., 1., 0.));
        exporter.setCodecChoice(ExportController::H264);
        exporter.setCaptionMode(ExportController::Omit);

        QStringList starts;
        bool concurrent = false;
        QObject::connect(&exporter, &ExportController::queueChanged, &exporter, [&] {
            int running = 0;
            const auto items = exporter.queueItems();
            for (const auto &entry : items) {
                const auto item = entry.toMap();
                if (item.value("state").toString() != "running") continue;
                ++running;
                const auto name = item.value("destination").toUrl().toLocalFile();
                if (!starts.contains(name)) starts << name;
            }
            concurrent |= running > 1;
        });
        exporter.startQueue();
        QTRY_VERIFY_WITH_TIMEOUT(!exporter.queueRunning() && stateAt(exporter, 0) == "succeeded"
            && stateAt(exporter, 1) == "succeeded" && stateAt(exporter, 2) == "succeeded", 300000);
        QVERIFY(!concurrent);
        QCOMPARE(starts, QStringList({first.toLocalFile(), third.toLocalFile(), second.toLocalFile()}));
        inspectOutput(first.toLocalFile(), QDir(dir).filePath("first"), "h264", 150, 5);
        inspectOutput(second.toLocalFile(), QDir(dir).filePath("second"), "hevc", 300, 10);
        inspectOutput(third.toLocalFile(), QDir(dir).filePath("third"), "av1", 300, 10);
        const auto srtPath = QDir(dir).filePath("third-av1.srt");
        QFile srt(srtPath); QVERIFY(srt.open(QIODevice::ReadOnly));
        const auto text = srt.readAll();
        QVERIFY(text.contains("Pierwszy") && text.contains("Drugi"));
        QVERIFY(!QFile::exists(QDir(dir).filePath("first-h264.srt")));
        QVERIFY(!QFile::exists(QDir(dir).filePath("second-hevc.srt")));
        media::VideoReader firstReader, secondReader;
        QVERIFY(bool(firstReader.open(path(first.toLocalFile()))));
        QVERIFY(bool(secondReader.open(path(second.toLocalFile()))));
        const auto a = firstReader.seek(500000), b = secondReader.seek(500000);
        QVERIFY(a.frame && b.frame);
        const auto filtered = render::renderCpuFrame(*a.frame, 640, 360);
        const auto unfiltered = render::renderCpuFrame(*b.frame, 640, 360);
        const auto pos = std::size_t(180 * filtered.stride + 320 * 4);
        int diff = 0;
        for (int ch = 0; ch < 3; ++ch) diff += std::abs(int(filtered.pixels[pos + ch]) - int(unfiltered.pixels[pos + ch]));
        QVERIFY2(diff > 30, "Zmiana efektu po dodaniu nie może zmienić pierwszej migawki");
        noPartials(dir);
        qInfo() << "R26 queue order" << starts << "effect pixel difference" << diff;
        qInfo().noquote() << "R26 snapshot evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void ExportQueueTest::pauseAndResume()
{
    try {
        const auto dir = testDir();
        EditorController editor;
        setup(editor, dir);
        if (QTest::currentTestFailed()) return;
        QVERIFY(editor.setProjectProfile(1920, 1080, 30, 1, false));
        QVERIFY(editor.setClipColorEffects(videoId(editor.project()), .6, 1.1, .05));
        QVERIFY(editor.appendSource(sourceId(editor, 0)));
        QVERIFY(editor.appendSource(sourceId(editor, 0)));
        const auto shortDir = QDir(dir).filePath("short");
        QVERIFY(QDir().mkpath(shortDir));
        EditorController shortEditor;
        setup(shortEditor, shortDir);
        if (QTest::currentTestFailed()) return;
        ExportController exporter;
        exporter.setEncoderChoice(ExportController::Cpu);
        const auto first = QUrl::fromLocalFile(QDir(dir).filePath("pause-first.mp4"));
        const auto second = QUrl::fromLocalFile(QDir(dir).filePath("pause-second.mp4"));
        QVERIFY(exporter.enqueue(&editor, first, {}, {}));
        QVERIFY(exporter.enqueue(&editor, second, {}, {}));
        exporter.startQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("running"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(exporter.queueItems()[0].toMap().value("progress").toInt() > 0, 120000);
        exporter.setCodecChoice(ExportController::Av1);
        const auto third = QUrl::fromLocalFile(QDir(dir).filePath("added-during-run.mp4"));
        QVERIFY(exporter.enqueue(&shortEditor, third, {}, {}));
        exporter.setCodecChoice(ExportController::H264);
        QVERIFY(!exporter.start(&editor, QUrl::fromLocalFile(QDir(dir).filePath("concurrent.mp4"))));
        QCOMPARE(stateAt(exporter, 0), QStringLiteral("running"));
        QVERIFY(!QFile::exists(QDir(dir).filePath("concurrent.mp4")));
        QVERIFY(!exporter.removeQueued(0));
        QVERIFY(!exporter.moveQueued(0, 1));
        exporter.clearFinished();
        QCOMPARE(exporter.queueItems().size(), 3);
        exporter.pauseQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("succeeded"), 300000);
        QCOMPARE(stateAt(exporter, 1), QStringLiteral("pending"));
        QCOMPARE(stateAt(exporter, 2), QStringLiteral("pending"));
        QVERIFY(!QFile::exists(second.toLocalFile()));
        QTest::qWait(500);
        QCOMPARE(stateAt(exporter, 1), QStringLiteral("pending"));
        exporter.startQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 1), QStringLiteral("succeeded"), 300000);
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 2), QStringLiteral("succeeded"), 180000);
        QTRY_VERIFY_WITH_TIMEOUT(!exporter.queueRunning(), 10000);
        inspectOutput(first.toLocalFile(), QDir(dir).filePath("paused-first"), "h264", 450, 15);
        inspectOutput(second.toLocalFile(), QDir(dir).filePath("resumed-second"), "h264", 450, 15);
        inspectOutput(third.toLocalFile(), QDir(dir).filePath("added-during-run"), "av1", 150, 5);
        noPartials(dir);
        qInfo().noquote() << "R26 pause/resume evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void ExportQueueTest::cancelCurrentAndAll()
{
    try {
        const auto dir = testDir();
        EditorController editor;
        setup(editor, dir);
        if (QTest::currentTestFailed()) return;
        QVERIFY(editor.setProjectProfile(1920, 1080, 30, 1, false));
        QVERIFY(editor.setClipColorEffects(videoId(editor.project()), .6, 1.1, .05));
        QVERIFY(editor.appendSource(sourceId(editor, 0)));
        QVERIFY(editor.appendSource(sourceId(editor, 0)));
        ExportController exporter;
        exporter.setEncoderChoice(ExportController::Cpu);
        for (int i = 0; i < 3; ++i)
            QVERIFY(exporter.enqueue(&editor, QUrl::fromLocalFile(QDir(dir).filePath(QStringLiteral("cancel-%1.mp4").arg(i))), {}, {}));
        exporter.startQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("running"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(exporter.queueItems()[0].toMap().value("progress").toInt() > 0, 120000);
        exporter.cancelCurrent();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("cancelled"), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 1), QStringLiteral("running"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(exporter.queueItems()[1].toMap().value("progress").toInt() > 0, 120000);
        exporter.cancelQueue();
        QTRY_VERIFY_WITH_TIMEOUT(!exporter.queueRunning() && stateAt(exporter, 1) == "cancelled", 30000);
        QCOMPARE(stateAt(exporter, 2), QStringLiteral("cancelled"));
        for (int i = 0; i < 3; ++i) QVERIFY(!QFile::exists(QDir(dir).filePath(QStringLiteral("cancel-%1.mp4").arg(i))));
        noPartials(dir);
        exporter.clearFinished();
        QVERIFY(exporter.queueItems().isEmpty());
        qInfo().noquote() << "R26 cancellation evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void ExportQueueTest::errorsAndCollisions()
{
    try {
        const auto dir = testDir();
        const auto badDir = QDir(dir).filePath("bad");
        const auto goodDir = QDir(dir).filePath("good");
        QVERIFY(QDir().mkpath(badDir));
        QVERIFY(QDir().mkpath(goodDir));
        EditorController badEditor, goodEditor;
        setup(badEditor, badDir);
        if (QTest::currentTestFailed()) return;
        setup(goodEditor, goodDir);
        if (QTest::currentTestFailed()) return;
        ExportController exporter;
        exporter.setEncoderChoice(ExportController::Cpu);
        const auto badOutput = QUrl::fromLocalFile(QDir(dir).filePath("changed-source.mp4"));
        const auto goodOutput = QUrl::fromLocalFile(QDir(dir).filePath("later-success.mp4"));
        const auto removedOutput = QUrl::fromLocalFile(QDir(dir).filePath("removed.mp4"));
        QVERIFY(exporter.enqueue(&badEditor, badOutput, {}, {}));
        QVERIFY(exporter.enqueue(&goodEditor, goodOutput, {}, {}));
        QVERIFY(exporter.enqueue(&goodEditor, removedOutput, {}, {}));
        QVERIFY(exporter.moveQueued(2, 1));
        QVERIFY(exporter.removeQueued(1));
        QCOMPARE(exporter.queueItems().size(), 2);
        QCOMPARE(destinationAt(exporter, 1), goodOutput);
        const auto caseCollision = QUrl::fromLocalFile(QDir(dir).filePath("LATER-SUCCESS.MP4"));
        QVERIFY(!exporter.enqueue(&goodEditor, caseCollision, {}, {}));
        QVERIFY(!exporter.queueError().isEmpty());
        QFile altered(QDir(badDir).filePath("A.mp4"));
        QVERIFY(altered.open(QIODevice::Append));
        QCOMPARE(altered.write("R26", 3), qint64(3));
        altered.close();
        exporter.startQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("failed"), 120000);
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 1), QStringLiteral("succeeded"), 180000);
        QTRY_VERIFY_WITH_TIMEOUT(!exporter.queueRunning(), 10000);
        QVERIFY(!exporter.queueItems()[0].toMap().value("message").toString().isEmpty());
        QVERIFY(!QFile::exists(badOutput.toLocalFile()));
        QVERIFY(!QFile::exists(removedOutput.toLocalFile()));
        inspectOutput(goodOutput.toLocalFile(), QDir(dir).filePath("later"), "h264", 150, 5);
        noPartials(dir);
        exporter.clearFinished();
        QVERIFY(exporter.queueItems().isEmpty());

        const auto protectedSource = QDir(goodDir).filePath("A.mp4");
        QFile sourceBefore(protectedSource); QVERIFY(sourceBefore.open(QIODevice::ReadOnly));
        const auto hashBefore = QCryptographicHash::hash(sourceBefore.readAll(), QCryptographicHash::Sha256);
        sourceBefore.close();
        const bool accepted = exporter.enqueue(&goodEditor, QUrl::fromLocalFile(protectedSource), {}, {});
        if (accepted) {
            exporter.startQueue();
            QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("failed"), 120000);
        } else {
            QVERIFY(!exporter.queueError().isEmpty());
        }
        QFile sourceAfter(protectedSource); QVERIFY(sourceAfter.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(sourceAfter.readAll(), QCryptographicHash::Sha256), hashBefore);
        sourceAfter.close();
        exporter.clearFinished();
        QVERIFY(goodEditor.addCue("Zachowany napis", "1", "3"));
        exporter.setCaptionMode(ExportController::SeparateSrt);
        const auto videoOutput = QUrl::fromLocalFile(QDir(dir).filePath("collision.mp4"));
        const auto sidecarOutput = QUrl::fromLocalFile(QDir(dir).filePath("collision.srt"));
        QVERIFY(exporter.enqueue(&goodEditor, videoOutput, {}, {}));
        exporter.setCaptionMode(ExportController::Omit);
        const auto afterCollision = QUrl::fromLocalFile(QDir(dir).filePath("after-collision.mp4"));
        QVERIFY(exporter.enqueue(&goodEditor, afterCollision, {}, {}));
        const QByteArray protectedBytes("Obcy plik SRT: nie nadpisuj.\r\n");
        QFile sidecar(sidecarOutput.toLocalFile());
        QVERIFY(sidecar.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(sidecar.write(protectedBytes), qint64(protectedBytes.size()));
        sidecar.close();
        exporter.startQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 0), QStringLiteral("failed"), 180000);
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(exporter, 1), QStringLiteral("succeeded"), 180000);
        QTRY_VERIFY_WITH_TIMEOUT(!exporter.queueRunning(), 10000);
        QVERIFY(!QFile::exists(videoOutput.toLocalFile()));
        QVERIFY(sidecar.open(QIODevice::ReadOnly));
        QCOMPARE(sidecar.readAll(), protectedBytes);
        sidecar.close();
        inspectOutput(afterCollision.toLocalFile(), QDir(dir).filePath("after-collision"), "h264", 150, 5);
        noPartials(dir);
        qInfo().noquote() << "R26 errors/collisions evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void ExportQueueTest::windowWorkflow()
{
    try {
        const auto dir = testDir();
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
        auto *editor = window->findChild<EditorController *>();
        auto *exporter = window->findChild<ExportController *>(QStringLiteral("exportController"));
        QVERIFY(editor && exporter);
        setup(*editor, dir);
        if (QTest::currentTestFailed()) return;
        QVERIFY(editor->setProjectProfile(1920, 1080, 30, 1, false));
        QVERIFY(editor->setClipColorEffects(videoId(editor->project()), .6, 1.1, .05));
        QVERIFY(editor->appendSource(sourceId(*editor, 0)));
        QVERIFY(editor->appendSource(sourceId(*editor, 0)));
        exporter->setEncoderChoice(ExportController::Cpu);
        editor->showFilm();
        QVERIFY(editor->requestPreview(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
            && editor->frameGeneration() == editor->requestGeneration(), 30000);
        auto item = [&](const char *name) { return visibleItem(window->contentItem(), QString::fromLatin1(name)); };
        auto *timeline = item("timeline");
        QVERIFY(timeline);
        timeline->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier | Qt::ShiftModifier);
        auto *dialog = window->findChild<QObject *>(QStringLiteral("exportQueueDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 5000);
        auto *add = item("queueAdd");
        QVERIFY(add && add->isEnabled());
        QVERIFY(click(window, add));
        auto *fileDialog = window->findChild<QObject *>(QStringLiteral("queueFileDialog"));
        QVERIFY(fileDialog);
        QTRY_VERIFY_WITH_TIMEOUT(fileDialog->property("visible").toBool(), 5000);
        const auto output = QDir(dir).filePath("ui-queue.mp4");
        bool accepted = false;
        QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted = acceptOwnedSaveDialog(output)), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(exporter->queueItems().size(), 1, 30000);
        QCOMPARE(stateAt(*exporter, 0), QStringLiteral("pending"));
        const auto second = QUrl::fromLocalFile(QDir(dir).filePath("ui-queue-second.mp4"));
        QVERIFY(exporter->enqueue(editor, second, {}, {}));
        auto *message = window->findChild<QObject *>(QStringLiteral("queueMessage"));
        QVERIFY(message);
        QTRY_VERIFY_WITH_TIMEOUT(QDir::fromNativeSeparators(message->property("text").toString()).contains(QDir::fromNativeSeparators(output)), 5000);
        qInfo().noquote() << "R26 queue full destination:" << output;
        const auto screenshot = QDir(dir).filePath(QStringLiteral("R26-queue-%1.png")
            .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(screenshot));
        qInfo().noquote() << "R26 queue screenshot:" << screenshot;
        auto *start = item("queueStart");
        QVERIFY(start && start->isEnabled());
        start->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(*exporter, 0), QStringLiteral("running"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(exporter->queueItems()[0].toMap().value("progress").toInt() > 0, 120000);
        auto *pause = item("queuePause");
        QVERIFY(pause && pause->isEnabled());
        QVERIFY(click(window, pause));
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(*exporter, 0), QStringLiteral("succeeded"), 180000);
        QCOMPARE(stateAt(*exporter, 1), QStringLiteral("pending"));
        QVERIFY(!QFile::exists(second.toLocalFile()));
        start = item("queueStart");
        QVERIFY(start && start->isEnabled());
        QVERIFY(click(window, start));
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(*exporter, 1), QStringLiteral("succeeded"), 180000);
        inspectOutput(output, QDir(dir).filePath("ui"), "h264", 450, 15);
        inspectOutput(second.toLocalFile(), QDir(dir).filePath("ui-second"), "h264", 450, 15);
        auto *clear = item("queueClear");
        QVERIFY(clear && clear->isEnabled());
        QVERIFY(click(window, clear));
        QTRY_VERIFY_WITH_TIMEOUT(exporter->queueItems().isEmpty(), 5000);
        QVERIFY(click(window, item("queueClose")));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(), 5000);
        QVERIFY(editor->requestPreview(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
            && editor->frameGeneration() == editor->requestGeneration(), 30000);
        QTest::qWait(500);
        noPartials(dir);
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void ExportQueueTest::closeWithQueue()
{
    try {
        const auto dir = testDir();
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{QStringLiteral("confirmUnsavedOnClose"), true}});
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
        auto *editor = window->findChild<EditorController *>();
        auto *exporter = window->findChild<ExportController *>(QStringLiteral("exportController"));
        auto *document = window->findChild<app::DocumentController *>(QStringLiteral("documentController"));
        QVERIFY(editor && exporter && document);
        setup(*editor, dir);
        if (QTest::currentTestFailed()) return;
        QVERIFY(editor->setProjectProfile(1920, 1080, 30, 1, false));
        QVERIFY(editor->appendSource(sourceId(*editor, 0)));
        QVERIFY(editor->appendSource(sourceId(*editor, 0)));
        const auto projectFile = QDir(dir).filePath("queue-project.montaz");
        document->saveFile(QUrl::fromLocalFile(projectFile));
        QTRY_VERIFY_WITH_TIMEOUT(!document->busy() && QFile::exists(projectFile), 30000);
        QVERIFY(editor->setClipColorEffects(videoId(editor->project()), .7, 1.1, .05));
        const auto savedSnapshot = editor->project();
        QVERIFY(document->dirty());
        exporter->setEncoderChoice(ExportController::Cpu);
        const auto first = QUrl::fromLocalFile(QDir(dir).filePath("closing-0.mp4"));
        const auto second = QUrl::fromLocalFile(QDir(dir).filePath("closing-1.mp4"));
        QVERIFY(exporter->enqueue(editor, first, QUrl::fromLocalFile(projectFile), {}));
        QVERIFY(exporter->enqueue(editor, second, QUrl::fromLocalFile(projectFile), {}));
        exporter->startQueue();
        QTRY_COMPARE_WITH_TIMEOUT(stateAt(*exporter, 0), QStringLiteral("running"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(exporter->queueItems()[0].toMap().value("progress").toInt() > 0, 120000);
        auto item = [&](const char *name) { return visibleItem(window->contentItem(), QString::fromLatin1(name)); };
        auto *confirm = window->findChild<QObject *>(QStringLiteral("queueCloseConfirmation"));
        auto *unsaved = window->findChild<QObject *>(QStringLiteral("unsavedChangesDialog"));
        QVERIFY(confirm && unsaved);
        window->close();
        QTRY_VERIFY_WITH_TIMEOUT(confirm->property("visible").toBool(), 5000);
        QVERIFY(click(window, item("queueStayOpen")));
        QTRY_VERIFY_WITH_TIMEOUT(!confirm->property("visible").toBool(), 5000);
        QVERIFY(window->isVisible());
        QVERIFY(document->dirty());
        QCOMPARE(stateAt(*exporter, 1), QStringLiteral("pending"));
        window->close();
        QTRY_VERIFY_WITH_TIMEOUT(confirm->property("visible").toBool(), 5000);
        QVERIFY(click(window, item("queueConfirmClose")));
        QTRY_VERIFY_WITH_TIMEOUT(unsaved->property("visible").toBool(), 10000);
        QVERIFY(click(window, item("unsavedSaveButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!window->isVisible() && !exporter->busy() && !exporter->queueRunning(), 120000);
        QVERIFY(!QFile::exists(first.toLocalFile()));
        QVERIFY(!QFile::exists(second.toLocalFile()));
        noPartials(dir);
        EditorController reopened;
        app::DocumentController reopenedDocument;
        reopenedDocument.setEditor(&reopened);
        reopenedDocument.openFile(QUrl::fromLocalFile(projectFile));
        QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopened.project() == savedSnapshot, 30000);
        qInfo().noquote() << "R26 close with queue saved project:" << projectFile;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

QTEST_MAIN(ExportQueueTest)
#include "tst_export_queue.moc"
