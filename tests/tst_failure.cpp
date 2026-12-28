#include "media/Probe.h"
#include "media/VideoReader.h"
#include "core/Append.h"
#include "export/RenderJob.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/DocumentController.h"
#include "app/SourceModel.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QGuiApplication>
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <set>
#include <QtTest>

#include <filesystem>

namespace {
std::filesystem::path path(const QString &name) { return std::filesystem::path(name.toStdWString()); }
QByteArray digest(const QString &name) {
    QFile file(name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return hash.result();
}
}

class FailureTest : public QObject {
    Q_OBJECT
private slots:
    void badInputsAndReopen();
    void diskFullDuringExport();
    void stressCycles();
};

void FailureTest::badInputsAndReopen() {
    const QString dir = QDir(QString::fromUtf8(FAILURE_OUTPUT_PATH)).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    qInfo().noquote() << "Katalog testu:" << dir;
    const QString source = QDir(dir).filePath(QStringLiteral("source.mp4"));
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4")), source));
    const QByteArray before = digest(source);
    QCOMPARE(before.size(), 32);
    const QString broken = QDir(dir).filePath(QStringLiteral("broken.mov"));
    QFile file(broken);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write("not a valid MOV\n"), qint64(16));
    file.close();
    const auto bad = montaz::media::probe(path(broken));
    QVERIFY(!bad);
    QVERIFY(!bad.error.empty());
    const auto missing = montaz::media::probe(path(QDir(dir).filePath(QStringLiteral("missing.mov"))));
    QVERIFY(!missing);
    QVERIFY(!missing.error.empty());
    montaz::media::VideoReader reader;
    const auto failed = reader.open(path(broken));
    QVERIFY(!failed);
    const auto reopened = reader.open(path(source));
    QVERIFY2(bool(reopened), reopened.error.c_str());
    const auto frame = reader.next();
    QVERIFY(frame.status == montaz::media::VideoReadStatus::Frame);
    QVERIFY(frame.frame);
    QCOMPARE(digest(source), before);
}

void FailureTest::stressCycles() {
    using namespace montaz::app;
    QGuiApplication::setQuitOnLastWindowClosed(false);
    const int cycles = qMax(1, qEnvironmentVariableIntValue("MONTAZ_STRESS_CYCLES"));
    const QString dir = QDir(QString::fromUtf8(FAILURE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString source = QDir(dir).filePath("source.mp4");
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"), source));
    const auto original = digest(source); QCOMPARE(original.size(), 32);
    auto children = [] {
        std::set<DWORD> result; HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) throw std::runtime_error("Nie mozna wykonac snapshotu procesow");
        PROCESSENTRY32W p{}; p.dwSize = sizeof(p);
        if (!Process32FirstW(snap, &p)) { CloseHandle(snap); throw std::runtime_error("Nie mozna odczytac snapshotu procesow"); }
        do { if (p.th32ParentProcessID == GetCurrentProcessId()) result.insert(p.th32ProcessID); } while (Process32NextW(snap, &p));
        CloseHandle(snap); return result;
    };
    const auto baselineChildren = children();
    DWORD firstHandles = 0, lastHandles = 0; SIZE_T firstPrivate = 0, lastPrivate = 0;
    for (int i = 0; i < cycles; ++i) {
        {
            QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
            QCOMPARE(engine.rootObjects().size(), 1);
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
            window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
            auto *editor = window->findChild<EditorController *>();
            auto *exporter = window->findChild<ExportController *>(QStringLiteral("exportController"));
            auto *doc = window->findChild<DocumentController *>(); QVERIFY(editor && exporter && doc);
            editor->importUrls({QUrl::fromLocalFile(source)});
            QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
            QCOMPARE(editor->sourceModel()->rowCount(), 1);
            const auto id = editor->sourceModel()->data(editor->sourceModel()->index(0,0), SourceModel::SourceIdRole).toString();
            QVERIFY(editor->appendSource(id)); QVERIFY(editor->appendSource(id)); QVERIFY(editor->appendSource(id));
            const auto project = editor->project();
            for (const auto &clip : project.clips) if (clip.track == montaz::core::TrackKind::Video)
                QVERIFY(editor->setClipColorEffects(QString::fromStdString(clip.id), .5, 1., 0.));
            editor->showFilm(); QVERIFY(editor->requestPreview(1000000));
            QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision() && editor->frameGeneration() == editor->requestGeneration(), 30000);
            const auto image = editor->previewImage(); QVERIFY(!image.isNull());
            const auto color = image.pixelColor(image.width()/2, image.height()/2);
            QVERIFY(color.red() > 100 && color.red() > color.green() + 40 && color.red() > color.blue() + 40);
            if (i == 0 || i == cycles-1) QVERIFY(window->grabWindow().save(QDir(dir).filePath(QStringLiteral("cycle-%1.png").arg(i))));
            const QString target = QDir(dir).filePath(QStringLiteral("cancel-%1.mp4").arg(i));
            exporter->setEncoderChoice(ExportController::Cpu);
            QVERIFY(exporter->start(editor, QUrl::fromLocalFile(target)));
            QTRY_VERIFY_WITH_TIMEOUT(exporter->state() == ExportController::Rendering && exporter->progress() > 0 && exporter->progress() < 100, 30000);
            qInfo() << "cykl" << i+1 << "postep przed anulowaniem" << exporter->progress();
            exporter->cancel(); QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 30000);
            QCOMPARE(exporter->state(), ExportController::Cancelled);
            QVERIFY(!QFileInfo::exists(target));
            QVERIFY(QDir(dir).entryList({QStringLiteral("*.partial.mp4")}, QDir::Files | QDir::Hidden | QDir::System).isEmpty());
            doc->newDocument(); if (doc->dirty()) doc->resolveUnsaved(DocumentController::Discard);
            window->close(); QTRY_VERIFY_WITH_TIMEOUT(!window->isVisible(), 10000);
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); QTest::qWait(500);
        DWORD handles = 0; PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb = sizeof(memory);
        QVERIFY(GetProcessHandleCount(GetCurrentProcess(), &handles));
        QVERIFY(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory), sizeof(memory)));
        if (i == 0) { firstHandles = handles; firstPrivate = memory.PrivateUsage; }
        lastHandles = handles; lastPrivate = memory.PrivateUsage;
        qInfo() << "zasoby cykl" << i+1 << "uchwyty" << handles << "private" << quint64(memory.PrivateUsage) << "workingSet" << quint64(memory.WorkingSetSize);
        QCOMPARE(digest(source), original); QVERIFY(children() == baselineChildren);
    }
    qInfo() << "trend uchwyty" << qint64(lastHandles)-firstHandles << "private" << qint64(lastPrivate)-qint64(firstPrivate) << "SHA256" << original.toHex() << "katalog" << dir;
    QVERIFY2(lastHandles <= firstHandles + 80, "Podejrzany wzrost liczby uchwytow");
    QVERIFY2(lastPrivate <= firstPrivate + 256*1024*1024ULL, "Podejrzany wzrost private bytes");
}

void FailureTest::diskFullDuringExport() {
    using namespace montaz;
    using namespace montaz::exporting;
    const QString dir = QDir(QString::fromUtf8(FAILURE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString source = QDir(dir).filePath(QStringLiteral("source.mp4"));
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4")), source));
    const auto before = digest(source); QCOMPARE(before.size(), 32);
    const auto probed = media::probe(path(source)); QVERIFY2(bool(probed), probed.error.c_str());
    core::Project project; project.sources.push_back(probed.source);
    const auto added = core::appendSource(project, probed.source.id);
    QVERIFY2(added.ok(), added.error.c_str()); project = *added.project;
    project.profile.width = 640; project.profile.height = 360;
    RenderSettings settings; settings.mode = RenderMode::FullCpu;
    OutputOptions options; options.failAfterBytes = 32768;
    const auto target = path(QDir(dir).filePath(QStringLiteral("full.mp4")));
    bool caught = false, verified = false; unsigned long code = 0; int progress = -1;
    try {
        (void)RenderJob(project, settings).run(target, [&](const auto &, const auto &) { verified = true; return true; }, {}, options, {}, [&](int p) { progress = p; });
    } catch (const OutputError &e) { caught = true; code = e.windowsCode(); qInfo() << "Blad zapisu:" << e.what() << "Windows:" << code << "postep:" << progress; }
      catch (const std::exception &e) { caught = true; qInfo() << "Inny blad zapisu:" << e.what() << "postep:" << progress; }
    QVERIFY(caught); QCOMPARE(code, 112UL); QVERIFY(progress > 0); QVERIFY(!verified);
    QVERIFY(!QFileInfo::exists(QString::fromStdWString(target.native())));
    QVERIFY(QDir(dir).entryList({QStringLiteral("*.partial.mp4")}, QDir::Files | QDir::Hidden | QDir::System).isEmpty());
    QCOMPARE(digest(source), before);
}

QTEST_MAIN(FailureTest)
#include "tst_failure.moc"
