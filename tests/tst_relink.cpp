#include "storage/Relink.h"
#include "storage/ProjectJson.h"
#include "media/Probe.h"
#include "core/Append.h"
#include "core/Trim.h"
#include "core/Evaluate.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/DocumentController.h"
#include "audio/AudioMixer.h"
#include "media/VideoReader.h"
#include "media/FrameIndex.h"
#include "render/CpuFrame.h"

#include <algorithm>
#include <cmath>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <limits>
#include <windows.h>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTest>
#include <QUuid>

using namespace montaz;

namespace {
std::filesystem::path path(const QString& p) { return std::filesystem::path(p.toStdWString()); }
QString directory()
{
    const auto dir = QDir(QString::fromUtf8(RELINK_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char* name) { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)); }
QQuickItem* named(QQuickItem* root,const QString& name) {
    if(root->objectName()==name && root->isVisible()) return root;
    for(auto* child:root->childItems()) if(auto* found=named(child,name)) return found;
    return nullptr;
}
int countNamed(QQuickItem* root, const QString& name) {
    int count = root->objectName() == name && root->isVisible() ? 1 : 0;
    for (auto* child : root->childItems()) count += countNamed(child, name);
    return count;
}
bool click(QQuickWindow* w,QQuickItem* item) {
    if(!item || !item->isVisible() || !item->isEnabled()) return false;
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint()); return true;
}
bool acceptNative(const QString& title,const QString& target) {
    struct Search { DWORD pid; QString title; HWND window=nullptr; } search{GetCurrentProcessId(),title};
    EnumWindows([](HWND h,LPARAM p)->BOOL { auto& s=*reinterpret_cast<Search*>(p); DWORD pid=0; GetWindowThreadProcessId(h,&pid); if(pid!=s.pid) return TRUE;
        wchar_t cls[64]{},name[256]{}; GetClassNameW(h,cls,64); GetWindowTextW(h,name,256);
        if(IsWindowVisible(h) && QString::fromWCharArray(cls)==QStringLiteral("#32770")) {
            static bool reported=false; if(!reported) {qInfo()<<"Dialog procesu:"<<QString::fromWCharArray(name); reported=true;}
            if(QString::fromWCharArray(name)==s.title) {s.window=h; return FALSE;}
        } return TRUE; },reinterpret_cast<LPARAM>(&search));
    if(!search.window) return false;
    struct Edits { HWND item=nullptr; LONG bottom=std::numeric_limits<LONG>::min(); } edits;
    EnumChildWindows(search.window,[](HWND h,LPARAM p)->BOOL {auto& s=*reinterpret_cast<Edits*>(p); wchar_t cls[64]{}; RECT r{}; GetClassNameW(h,cls,64);
        if(IsWindowVisible(h) && IsWindowEnabled(h) && QString::fromWCharArray(cls)==QStringLiteral("Edit") && GetWindowRect(h,&r) && r.bottom>s.bottom){s.item=h;s.bottom=r.bottom;} return TRUE;},reinterpret_cast<LPARAM>(&edits));
    if(!edits.item) return false; const auto path=QDir::toNativeSeparators(target).toStdWString(); DWORD_PTR accepted=0;
    if(!SendMessageTimeoutW(edits.item,WM_SETTEXT,0,reinterpret_cast<LPARAM>(path.c_str()),SMTO_ABORTIFHUNG,2000,&accepted) || !accepted) return false;
    const HWND ok=GetDlgItem(search.window,IDOK); return ok && PostMessageW(ok,BM_CLICK,0,0);
}
bool cancelNative(const QString& title) {
    struct Search { DWORD pid; QString title; HWND window = nullptr; } search{GetCurrentProcessId(), title};
    EnumWindows([](HWND h, LPARAM p)->BOOL { auto& s=*reinterpret_cast<Search*>(p); DWORD pid=0;
        GetWindowThreadProcessId(h,&pid); if(pid!=s.pid) return TRUE;
        wchar_t cls[64]{}, name[256]{}; GetClassNameW(h,cls,64); GetWindowTextW(h,name,256);
        if(IsWindowVisible(h) && QString::fromWCharArray(cls)==QStringLiteral("#32770") && QString::fromWCharArray(name)==s.title) {s.window=h; return FALSE;} return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    return search.window && PostMessageW(search.window,WM_CLOSE,0,0);
}
}

class RelinkTest : public QObject {
    Q_OBJECT
private slots:
    void inspectAndReplace();
    void controllerComposition();
    void unusedMissingExport();
    void staleResponse();
    void replaceCachedPreview();
    void windowWorkflow();
    void trimmedRange();
};

void RelinkTest::inspectAndReplace()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T39 dane:" << dir;
    const auto original = QDir(dir).filePath("A.mp4");
    const auto moved = QDir(dir).filePath("przeniesiony.mp4");
    const auto silent = QDir(dir).filePath("silent.mp4");
    const auto shortFile = QDir(dir).filePath("krotki.mp4");
    QVERIFY(QFile::copy(fixture("A.mp4"), original));
    QVERIFY(QFile::copy(fixture("silent.mp4"), silent));
    const auto probe = media::probe(path(original)); QVERIFY2(bool(probe), probe.error.c_str());
    core::Project project; project.sources.push_back(probe.source);
    const auto id = probe.source.id;
    for (int i = 0; i < 2; ++i) {
        const auto result = core::appendSource(project, id);
        QVERIFY2(result.ok(), result.error.c_str()); project = *result.project;
    }
    const auto before = project;
    const auto projectFile = QDir(dir).filePath("projekt.montaz");
    const auto saved = storage::ProjectJson::save(project, projectFile); QVERIFY2(bool(saved), qPrintable(saved.error));
    QVERIFY(QFile::rename(original, moved));
    const auto loaded = storage::ProjectJson::load(projectFile); QVERIFY2(bool(loaded), qPrintable(loaded.error));
    QVERIFY(loaded.project); QVERIFY(loaded.project->clips == before.clips);
    QCOMPARE(loaded.availability.size(), size_t(1));
    QVERIFY(loaded.availability[0] == core::SourceAvailability::Missing);
    project = *loaded.project; const auto missing = project;

    const auto bad = storage::Relink::inspect(project, id, path(QDir(dir).filePath("nie-istnieje.mp4")));
    QVERIFY(!bad); QString error;
    QVERIFY(!storage::Relink::replace(project, id, bad, &error)); QVERIFY(project == missing);
    const auto noAudio = storage::Relink::inspect(project, id, path(silent));
    QVERIFY(!noAudio); QVERIFY(!storage::Relink::replace(project, id, noAudio, &error)); QVERIFY(project == missing);

    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-hide_banner", "-loglevel", "error", "-nostdin", "-n", "-i", moved,
        "-t", "0.5", "-c", "copy", shortFile});
    QVERIFY(ffmpeg.waitForFinished(30000)); QCOMPARE(ffmpeg.exitStatus(), QProcess::NormalExit); QCOMPARE(ffmpeg.exitCode(), 0);
    const auto shortResult = storage::Relink::inspect(project, id, path(shortFile));
    QVERIFY(!shortResult); QVERIFY(!storage::Relink::replace(project, id, shortResult, &error)); QVERIFY(project == missing);

    const auto valid = storage::Relink::inspect(project, id, path(moved));
    QVERIFY2(bool(valid), qPrintable(valid.error));
    QVERIFY2(storage::Relink::replace(project, id, valid, &error), qPrintable(error));
    QCOMPARE(project.sources.size(), size_t(1)); QVERIFY(project.sources[0].id == id);
    QVERIFY(project.sources[0].path == path(moved));
    auto expected = missing; expected.sources[0] = project.sources[0]; QVERIFY(project == expected);
    qInfo() << "Klipy:" << project.clips.size() << "koniec us:" << core::projectEndUs(project);
}

void RelinkTest::controllerComposition()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T39 kontroler:" << dir;
    const auto original = QDir(dir).filePath("A.mp4"), moved = QDir(dir).filePath("nowy.mp4");
    QVERIFY(QFile::copy(fixture("A.mp4"), original));
    const auto probe = media::probe(path(original)); QVERIFY2(bool(probe), probe.error.c_str());
    core::Project project; project.sources.push_back(probe.source);
    for (int i = 0; i < 2; ++i) { const auto r = core::appendSource(project, probe.source.id); QVERIFY2(r.ok(), r.error.c_str()); project = *r.project; }
    const auto projectFile = QDir(dir).filePath("projekt.montaz");
    const auto saved = storage::ProjectJson::save(project, projectFile); QVERIFY2(bool(saved), qPrintable(saved.error));
    QVERIFY(QFile::rename(original, moved));
    const auto loaded = storage::ProjectJson::load(projectFile); QVERIFY2(bool(loaded), qPrintable(loaded.error)); QVERIFY(loaded.project);
    app::EditorController editor; app::DocumentController document; document.setEditor(&editor);
    document.openFile(QUrl::fromLocalFile(projectFile));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
    QVERIFY(!document.dirty());
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
    const auto before = editor.project(); const auto id = QString::fromStdString(probe.source.id);
    app::ExportController exporter; const auto output = QUrl::fromLocalFile(QDir(dir).filePath("wynik.mp4"));
    const bool started = exporter.start(&editor, output);
    if (started) { QTRY_VERIFY_WITH_TIMEOUT(!exporter.busy(), 120000); }
    QVERIFY(exporter.state() != app::ExportController::Succeeded); QVERIFY(!QFile::exists(output.toLocalFile()));
    QVERIFY(editor.canRelinkSource(id));
    const auto silent = QDir(dir).filePath("silent.mp4"), shortFile = QDir(dir).filePath("krotki.mp4");
    QVERIFY(QFile::copy(fixture("silent.mp4"), silent));
    QProcess ffmpeg; ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-hide_banner", "-loglevel", "error", "-nostdin", "-n", "-i", moved, "-t", "0.5", "-c", "copy", shortFile});
    QVERIFY(ffmpeg.waitForFinished(30000)); QCOMPARE(ffmpeg.exitStatus(), QProcess::NormalExit); QCOMPARE(ffmpeg.exitCode(), 0);
    for (const auto& invalid : {QDir(dir).filePath("brak.mp4"), silent, shortFile}) {
        QVERIFY(editor.relinkSource(id, QUrl::fromLocalFile(invalid)));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.relinking(), 30000);
        QVERIFY(!editor.relinkError().isEmpty()); QVERIFY(editor.project() == before);
        QVERIFY(!editor.canUndo()); QVERIFY(!document.dirty());
        qInfo().noquote() << "Odrzucono" << invalid << editor.relinkError();
    }
    QVERIFY(editor.relinkSource(id, QUrl::fromLocalFile(moved)));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.relinking(), 30000);
    QVERIFY2(editor.relinkError().isEmpty(), qPrintable(editor.relinkError()));
    QCOMPARE(editor.project().sources.size(), size_t(1));
    QVERIFY(editor.project().sources[0].path == path(moved)); QVERIFY(editor.project().clips == before.clips);
    QVERIFY(document.dirty());
    const auto restored = editor.project();
    for (qint64 time : {1000000LL, 6000000LL}) {
        QVERIFY(editor.requestPreview(time));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision() && editor.frameGeneration() == editor.requestGeneration() && qAbs(editor.frameTimeUs() - time) <= 33334, 30000);
        const auto image = editor.previewImage(); QVERIFY(!image.isNull());
        const auto pixel = image.pixelColor(image.width()/2, image.height()/2);
        QVERIFY2(pixel.red() > pixel.blue() + 60, qPrintable(pixel.name()));
        qInfo() << "Obraz osi" << time << pixel << "czas" << editor.frameTimeUs() << "generacja" << editor.frameGeneration() << "rewizja" << editor.frameRevision();
    }
    audio::AudioMixer mixer(restored);
    const auto first = mixer.read(48000, 4096), second = mixer.read(288000, 4096);
    QVERIFY2(bool(first), first.error.c_str()); QVERIFY2(bool(second), second.error.c_str());
    QCOMPARE(first.samples.size(), size_t(8192)); QCOMPARE(first.samples, second.samples);
    float peaks[2] = {0, 0};
    for (size_t i = 0; i < first.samples.size(); ++i) peaks[i % 2] = std::max(peaks[i % 2], std::abs(first.samples[i]));
    QVERIFY(peaks[0] > 0.01f); QVERIFY(peaks[1] > 0.01f);
    qInfo() << "PCM stereo: 4096 ramek na obu pozycjach, szczyty" << peaks[0] << peaks[1];
    QVERIFY(editor.undo()); QVERIFY(editor.project() == before); QVERIFY(!document.dirty());
    QVERIFY(editor.redo()); QVERIFY(editor.project() == restored); QVERIFY(document.dirty());
    exporter.setEncoderChoice(app::ExportController::Cpu);
    const auto restoredOutput = QDir(dir).filePath("przywrocony.mp4");
    QVERIFY2(exporter.start(&editor, QUrl::fromLocalFile(restoredOutput)), qPrintable(exporter.message()));
    QTRY_VERIFY_WITH_TIMEOUT(!exporter.busy(), 120000);
    QCOMPARE(exporter.state(), app::ExportController::Succeeded);
    media::VideoReader exported; QVERIFY(bool(exported.open(path(restoredOutput))));
    for (int n : {30, 180}) {
        const auto frame = exported.seekByIndex(n); QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        const auto pixels = render::renderCpuFrame(*frame.frame, 640, 360);
        const QImage image(pixels.pixels.data(), pixels.width, pixels.height, pixels.stride, QImage::Format_ARGB32);
        const auto pixel = image.pixelColor(320,180); QVERIFY(pixel.red() > pixel.blue() + 60);
        qInfo() << "Eksport przywrocony, klatka" << n << pixel;
    }
    audio::AudioReader exportedAudio; QVERIFY(bool(exportedAudio.open(path(restoredOutput)))); QVERIFY(exportedAudio.hasAudio());
    for (qint64 pos : {48000LL, 288000LL}) {
        const auto block = exportedAudio.read(pos, 4096); QVERIFY2(bool(block), block.error.c_str());
        QCOMPARE(block.samples.size(), size_t(8192)); float peaks[2] = {0, 0};
        for (size_t i = 0; i < block.samples.size(); ++i) peaks[i % 2] = std::max(peaks[i % 2], std::abs(block.samples[i]));
        QVERIFY(peaks[0] > 0.01f); QVERIFY(peaks[1] > 0.01f);
        qInfo() << "Eksport PCM:" << pos << peaks[0] << peaks[1];
    }
    document.save(); QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY2(document.error().isEmpty(), qPrintable(document.error())); QVERIFY(!document.dirty());
    document.newDocument(); QVERIFY(editor.project().sources.empty());
    document.openFile(QUrl::fromLocalFile(projectFile)); QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
    auto reopened = editor.project(), durable = restored;
    for (auto& source : reopened.sources) source.fileStamp.reset();
    for (auto& source : durable.sources) source.fileStamp.reset();
    QVERIFY(reopened == durable); QVERIFY(!document.dirty());
}

void RelinkTest::unusedMissingExport()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T39 eksport:" << dir;
    const auto missing = QDir(dir).filePath("nieuzywany.mp4"), moved = QDir(dir).filePath("przeniesiony.mp4");
    QVERIFY(QFile::copy(fixture("B.mp4"), missing));
    const auto a = media::probe(path(fixture("A.mp4"))), b = media::probe(path(missing));
    QVERIFY2(bool(a), a.error.c_str()); QVERIFY2(bool(b), b.error.c_str());
    core::Project project; project.sources = {a.source, b.source};
    const auto appended = core::appendSource(project, a.source.id); QVERIFY2(appended.ok(), appended.error.c_str()); project = *appended.project;
    QVERIFY(QFile::rename(missing, moved));
    app::EditorController editor; QVERIFY(editor.replaceDocument(project));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
    app::ExportController exporter; exporter.setEncoderChoice(app::ExportController::Cpu);
    const auto output = QDir(dir).filePath("wynik.mp4");
    QVERIFY2(exporter.start(&editor, QUrl::fromLocalFile(output)), qPrintable(exporter.message()));
    QTRY_VERIFY_WITH_TIMEOUT(!exporter.busy(), 120000);
    QCOMPARE(exporter.state(), app::ExportController::Succeeded); QVERIFY(QFile::exists(output));
    media::VideoReader reader; QVERIFY(bool(reader.open(path(output))));
    const auto frame = reader.seekByIndex(30); QVERIFY2(frame.frame.has_value(), frame.error.c_str());
    const auto cpu = render::renderCpuFrame(*frame.frame, 640, 360);
    const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
    const auto pixel = image.pixelColor(320,180); QVERIFY(pixel.red() > pixel.blue() + 60);
    audio::AudioReader decodedAudio; QVERIFY(bool(decodedAudio.open(path(output)))); QVERIFY(decodedAudio.hasAudio());
    const auto pcm = decodedAudio.read(48000, 4096); QVERIFY2(bool(pcm), pcm.error.c_str());
    QCOMPARE(pcm.samples.size(), size_t(8192)); float peak = 0;
    for (float sample : pcm.samples) peak = std::max(peak, std::abs(sample));
    QVERIFY(peak > 0.01f);
    qInfo() << "Eksport mimo nieuzywanego braku:" << output << "klatka 31:" << pixel << "PCM szczyt:" << peak;
}

void RelinkTest::staleResponse()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty());
    const auto original = QDir(dir).filePath("A.mp4"), moved = QDir(dir).filePath("przeniesiony.mp4");
    QVERIFY(QFile::copy(fixture("A.mp4"), original));
    const auto probe = media::probe(path(original)); QVERIFY2(bool(probe), probe.error.c_str());
    core::Project project; project.sources.push_back(probe.source);
    const auto appended = core::appendSource(project, probe.source.id); QVERIFY2(appended.ok(), appended.error.c_str()); project = *appended.project;
    QVERIFY(QFile::rename(original, moved));
    app::EditorController editor; QVERIFY(editor.replaceDocument(project, {core::SourceAvailability::Missing}));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
    QVERIFY(editor.relinkSource(QString::fromStdString(probe.source.id), QUrl::fromLocalFile(moved)));
    core::Project replacement; const auto expected = replacement;
    QVERIFY(editor.replaceDocument(replacement));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.relinking() && !editor.checkingSources(), 30000);
    QTest::qWait(250); QVERIFY(editor.project() == expected); QVERIFY(!editor.canUndo());
}

void RelinkTest::replaceCachedPreview()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T39 cache:" << dir;
    const auto original = QDir(dir).filePath("A.mp4"), replacement = QDir(dir).filePath("B.mp4");
    QVERIFY(QFile::copy(fixture("A.mp4"), original)); QVERIFY(QFile::copy(fixture("B.mp4"), replacement));
    const auto probe = media::probe(path(original)); QVERIFY2(bool(probe), probe.error.c_str());
    core::Project project; project.sources.push_back(probe.source);
    for (int i = 0; i < 2; ++i) { const auto appended = core::appendSource(project, probe.source.id); QVERIFY2(appended.ok(), appended.error.c_str()); project = *appended.project; }
    app::EditorController editor; QVERIFY(editor.replaceDocument(project));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
    QVERIFY(editor.requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameGeneration() == editor.requestGeneration() && !editor.previewImage().isNull(), 30000);
    const auto oldPixel = editor.previewImage().pixelColor(editor.previewImage().width()/2, editor.previewImage().height()/2);
    QVERIFY(oldPixel.red() > oldPixel.blue() + 60);
    QVERIFY(editor.relinkSource(QString::fromStdString(probe.source.id), QUrl::fromLocalFile(replacement)));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.relinking(), 30000); QVERIFY2(editor.relinkError().isEmpty(), qPrintable(editor.relinkError()));
    for (qint64 time : {1000000LL, 6000000LL}) {
        QVERIFY(editor.requestPreview(time));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision() == editor.documentRevision() && editor.frameGeneration() == editor.requestGeneration() && qAbs(editor.frameTimeUs() - time) <= 33334 && !editor.previewImage().isNull(), 30000);
        const auto image = editor.previewImage(); const auto pixel = image.pixelColor(image.width()/2, image.height()/2);
        QVERIFY2(pixel.blue() > pixel.red() + 60, qPrintable(pixel.name()));
        qInfo() << "Cache obrazu:" << time << oldPixel << "->" << pixel;
    }
    audio::AudioMixer mixer(editor.project()); audio::AudioReader reference;
    QVERIFY(bool(reference.open(path(replacement)))); const auto expected = reference.read(48000, 4096);
    QVERIFY2(bool(expected), expected.error.c_str());
    for (qint64 pos : {48000LL, 288000LL}) {
        const auto actual = mixer.read(pos, 4096); QVERIFY2(bool(actual), actual.error.c_str());
        QCOMPARE(actual.samples, expected.samples);
    }
    qInfo() << "PCM po zmianie zrodla: zgodne z B w obu pozycjach";
}

void RelinkTest::windowWorkflow()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T39 okno:" << dir;
    const auto original = QDir(dir).filePath("A.mp4"), moved = QDir(dir).filePath("przeniesiony.mp4");
    const auto silent = QDir(dir).filePath("silent.mp4"), projectFile = QDir(dir).filePath("projekt.montaz");
    QVERIFY(QFile::copy(fixture("A.mp4"), original)); QVERIFY(QFile::copy(fixture("silent.mp4"), silent));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1); auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000)); window->requestActivate(); QTest::qWait(150);
    auto* editor = window->findChild<app::EditorController*>();
    auto* document = window->findChild<app::DocumentController*>(QStringLiteral("documentController")); QVERIFY(editor && document);
    editor->importUrls({QUrl::fromLocalFile(original)}); QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QCOMPARE(editor->sourceModel()->rowCount(), 1);
    const auto id = editor->sourceModel()->data(editor->sourceModel()->index(0,0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor->appendSource(id)); QVERIFY(editor->appendSource(id)); const auto composition = editor->project();
    QVERIFY(click(window, named(window->contentItem(), QStringLiteral("saveProjectButton"))));
    auto* saveDialog = window->findChild<QObject*>(QStringLiteral("projectSaveDialog")); QVERIFY(saveDialog);
    QTRY_VERIFY_WITH_TIMEOUT(saveDialog->property("visible").toBool(), 5000);
    bool savedFile = false;
    QTRY_VERIFY_WITH_TIMEOUT(savedFile || (savedFile = acceptNative(QStringLiteral("Zapisz projekt jako"), projectFile)), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(projectFile) && !document->busy() && !document->dirty(), 30000);
    QVERIFY2(document->error().isEmpty(), qPrintable(document->error()));
    document->newDocument(); QVERIFY(editor->project().sources.empty());
    bool movedCopy = false; QElapsedTimer releaseTimer; releaseTimer.start();
    QTRY_VERIFY_WITH_TIMEOUT(movedCopy || (movedCopy = QFile::rename(original, moved)), 30000);
    qInfo() << "Zwolnienie kopii A po nowym dokumencie ms:" << releaseTimer.elapsed();
    document->openFile(QUrl::fromLocalFile(projectFile)); QTRY_VERIFY_WITH_TIMEOUT(!document->busy(), 30000);
    QVERIFY2(document->error().isEmpty(), qPrintable(document->error())); QTRY_VERIFY_WITH_TIMEOUT(!editor->checkingSources(), 30000);
    auto durableOriginal = composition, durableOpened = editor->project();
    for (auto& source : durableOriginal.sources) source.fileStamp.reset();
    for (auto& source : durableOpened.sources) source.fileStamp.reset();
    QVERIFY(durableOpened == durableOriginal); QVERIFY(!document->dirty());
    const auto missingProject = editor->project();
    auto button = [&] { return named(window->contentItem(), QStringLiteral("relinkButton")); };
    QTRY_VERIFY_WITH_TIMEOUT(button(), 10000); QVERIFY(named(window->contentItem(), QStringLiteral("sourceMissing")));
    QTRY_VERIFY_WITH_TIMEOUT(countNamed(window->contentItem(), QStringLiteral("timelineClip")) >= 4, 10000);
    qInfo() << "Widoczne elementy osi:" << countNamed(window->contentItem(), QStringLiteral("timelineClip"));
    QTest::mouseMove(window, QPoint(550, 250)); QTest::qWait(500);
    QVERIFY(window->grabWindow().save(QDir(dir).filePath("brak.png")));
    auto* dialog = window->findChild<QObject*>(QStringLiteral("relinkDialog")); QVERIFY(dialog);
    QVERIFY(click(window, button())); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 5000);
    bool cancelled = false;
    QTRY_VERIFY_WITH_TIMEOUT(cancelled || (cancelled = cancelNative(QStringLiteral("Wska\u017c plik \u017ar\u00f3d\u0142a"))), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(), 5000);
    QVERIFY(editor->project() == missingProject); QVERIFY(!document->dirty()); QVERIFY(!editor->canUndo());
    QVERIFY(click(window, button())); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 5000);
    bool accepted = false;
    QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted = acceptNative(QStringLiteral("Wska\u017c plik \u017ar\u00f3d\u0142a"), silent)), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->relinking() && !editor->relinkError().isEmpty(), 30000);
    QVERIFY(editor->project() == missingProject); QVERIFY(!document->dirty()); QVERIFY(!editor->canUndo());
    QTest::mouseMove(window, QPoint(550, 250)); QTest::qWait(500);
    QVERIFY(window->grabWindow().save(QDir(dir).filePath("blad.png")));
    QVERIFY(click(window, button())); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 5000);
    accepted = false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted = acceptNative(QStringLiteral("Wska\u017c plik \u017ar\u00f3d\u0142a"), moved)), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->relinking() && editor->project().sources[0].path == path(moved), 30000);
    QVERIFY(editor->relinkError().isEmpty()); QVERIFY(document->dirty()); QVERIFY(editor->project().clips == composition.clips);
    QVERIFY(editor->requestPreview(6000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision() && editor->frameGeneration() == editor->requestGeneration() && !editor->previewImage().isNull(), 30000);
    const auto image = editor->previewImage(); const auto pixel = image.pixelColor(image.width()/2, image.height()/2);
    QVERIFY(pixel.red() > pixel.blue() + 60); QTest::mouseMove(window, QPoint(550, 250)); QTest::qWait(500);
    QVERIFY(window->grabWindow().save(QDir(dir).filePath("przywrocono.png")));
    qInfo() << "Okno" << window->size() << "skala" << window->devicePixelRatio() << "obraz" << pixel;
}

void RelinkTest::trimmedRange()
{
    const auto dir = directory(); QVERIFY(!dir.isEmpty()); qInfo().noquote() << "T39 zakres:" << dir;
    const auto original = QDir(dir).filePath("numbered.mp4"), moved = QDir(dir).filePath("moved.mp4");
    QVERIFY(QFile::copy(fixture("t17-numbered-30.mp4"), original));
    const auto metadata = media::probe(path(original)); QVERIFY2(bool(metadata), metadata.error.c_str());
    core::Project project; project.sources.push_back(metadata.source);
    const auto appended = core::appendSource(project, metadata.source.id); QVERIFY2(appended.ok(), appended.error.c_str());
    media::VideoReader reader; QVERIFY(bool(reader.open(path(original))));
    const auto first = reader.seekByIndex(30), last = reader.seekByIndex(119);
    const auto end = reader.boundaryAfter(119);
    QVERIFY(first.frame && last.frame && end.boundary && first.frame->presentationUs && last.frame->presentationUs);
    const auto point = [](const media::VideoFrame& f) { return core::SourceFramePoint{f.presentationIndex, f.pts, f.presentationPts, *f.presentationUs}; };
    const core::FrameRange range{first.frame->streamIndex, first.frame->timeBase.num, first.frame->timeBase.den,
        point(*first.frame), point(*last.frame), {end.boundary->pts, end.boundary->timeUs}};
    const auto trimmed = core::trimClip(*appended.project, appended.videoClipId, {range, true, true});
    QVERIFY2(trimmed.project, trimmed.error.c_str()); project = *trimmed.project;
    const auto video = std::find_if(project.clips.begin(), project.clips.end(), [&](const core::Clip& c) { return c.id == appended.videoClipId; });
    QVERIFY(video != project.clips.end()); QCOMPARE(video->startUs, core::TimeUs(1000000)); QVERIFY(video->trimTiming.has_value());
    const auto projectFile = QDir(dir).filePath("trim.montaz");
    const auto saved = storage::ProjectJson::save(project, projectFile); QVERIFY2(saved, qPrintable(saved.error));
    reader.close(); QVERIFY(QFile::rename(original, moved));
    const auto loaded = storage::ProjectJson::load(projectFile); QVERIFY2(loaded, qPrintable(loaded.error)); QVERIFY(loaded.project);
    app::EditorController editor; QVERIFY(editor.replaceDocument(*loaded.project, loaded.availability));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
    const auto clips = editor.project().clips;
    QVERIFY(editor.relinkSource(QString::fromStdString(metadata.source.id), QUrl::fromLocalFile(moved)));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.relinking(), 30000); QVERIFY2(editor.relinkError().isEmpty(), qPrintable(editor.relinkError()));
    QVERIFY(editor.project().clips == clips);
    core::ProjectEvaluator evaluator(editor.project()); media::VideoReader decoded; QVERIFY(bool(decoded.open(path(moved))));
    for (int n : {30, 59, 119}) {
        const auto plan = evaluator.evaluateFrame(n); QVERIFY(plan && plan->video);
        const auto frame = media::readPlannedVideoFrame(decoded, plan->video->clip); QVERIFY2(frame.frame, frame.error.c_str());
        QCOMPARE(frame.frame->presentationIndex, std::uint64_t(n));
        const auto cpu = render::renderCpuFrame(*frame.frame, 640, 360);
        const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
        int number = 0;
        for (int bit = 0; bit < 8; ++bit) {
            int sum = 0; const int x = 36 + bit * 48, y = 320;
            for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) sum += qGray(image.pixel(x + dx, y + dy));
            const int gray = sum / 9; QVERIFY(gray < 70 || gray > 180); if (gray > 180) number |= 1 << bit;
        }
        QCOMPARE(number, n + 1);
        qInfo() << "Przyciety zakres: klatka osi" << n << "indeks zrodla" << frame.frame->presentationIndex << "numer pikseli" << number;
    }
}

QTEST_MAIN(RelinkTest)
#include "tst_relink.moc"
