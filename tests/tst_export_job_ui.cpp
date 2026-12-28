#include "app/EditorController.h"
#include "app/ExportController.h"
#include "audio/AudioReader.h"
#include "core/Append.h"
#include "export/RenderJob.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <windows.h>

#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <limits>
#include <numbers>
#include <stdexcept>

using namespace montaz;
namespace {
namespace fs = std::filesystem;
using app::EditorController;
using app::ExportController;

void need(bool condition, const QString &message) {
    if (!condition) throw std::runtime_error(message.toUtf8().constData());
}
fs::path path(const QString &s) { return fs::path(s.toStdWString()); }
QString tempDir() {
    const auto dir = QDir(QString::fromUtf8(EXPORT_JOB_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    need(QDir().mkpath(dir), QStringLiteral("Nie mozna utworzyc katalogu proby"));
    return dir;
}
QByteArray hash(const QString &name) {
    QFile f(name); need(f.open(QIODevice::ReadOnly), QStringLiteral("Nie mozna odczytac ") + name);
    QCryptographicHash h(QCryptographicHash::Sha256);
    need(h.addData(&f), QStringLiteral("Nie mozna obliczyc sumy"));
    return h.result();
}
QByteArray process(const QString &exe, const QStringList &args, const QString &log) {
    QProcess p; p.start(exe, args);
    need(p.waitForStarted(30000), QStringLiteral("Nie uruchomiono procesu ") + exe);
    if (!p.waitForFinished(300000)) { p.kill(); p.waitForFinished(); throw std::runtime_error("Przekroczono czas procesu"); }
    const auto out = p.readAllStandardOutput(), err = p.readAllStandardError();
    QFile f(log); need(f.open(QIODevice::WriteOnly | QIODevice::NewOnly), QStringLiteral("Nie mozna zapisac logu"));
    f.write("stdout:\n"); f.write(out); f.write("\nstderr:\n"); f.write(err); f.write("\nexit:"); f.write(QByteArray::number(p.exitCode()));
    need(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0, QStringLiteral("Blad procesu: ") + QString::fromUtf8(err));
    return out;
}
QQuickItem *findItem(QQuickItem *root, const std::function<bool(QQuickItem *)> &predicate) {
    if (!root) return nullptr;
    if (predicate(root)) return root;
    for (auto *child : root->childItems()) if (auto *found = findItem(child, predicate)) return found;
    return nullptr;
}
QQuickItem *named(QQuickWindow *window, const char *name) {
    return findItem(window->contentItem(), [&](QQuickItem *item) { return item->objectName() == QLatin1String(name); });
}
bool click(QQuickWindow *window, QQuickItem *item) {
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    const auto p = item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint();
    if (!QRect(QPoint(0, 0), window->size()).contains(p)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, p); return true;
}
// Operate only the Save dialog belonging to this test process. The filename
// edit is the lowest visible Edit in that dialog, below the navigation bar.
bool acceptNativeSave(const QString &target) {
    struct Search { DWORD pid; HWND dialog = nullptr; } search{GetCurrentProcessId()};
    EnumWindows([](HWND h, LPARAM arg) -> BOOL {
        auto &s = *reinterpret_cast<Search *>(arg); DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != s.pid) return TRUE;
        wchar_t cls[64]{}, title[256]{}; GetClassNameW(h, cls, 64); GetWindowTextW(h, title, 256);
        if (IsWindowVisible(h) && QString::fromWCharArray(cls) == QStringLiteral("#32770")
            && QString::fromWCharArray(title).startsWith(QStringLiteral("Wybierz"))) { s.dialog = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    if (!search.dialog) return false;
    struct EditSearch { HWND edit = nullptr; LONG bottom = std::numeric_limits<LONG>::min(); } edits;
    EnumChildWindows(search.dialog, [](HWND h, LPARAM arg) -> BOOL {
        auto &s = *reinterpret_cast<EditSearch *>(arg); wchar_t cls[64]{}; RECT rect{};
        GetClassNameW(h, cls, 64);
        if (IsWindowVisible(h) && IsWindowEnabled(h) && QString::fromWCharArray(cls) == QStringLiteral("Edit")
            && GetWindowRect(h, &rect) && rect.bottom > s.bottom) { s.edit = h; s.bottom = rect.bottom; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&edits));
    if (!edits.edit) { qInfo() << "Natywny dialog: brak widocznego pola nazwy"; return false; }
    const auto value = QDir::toNativeSeparators(target).toStdWString();
    DWORD_PTR accepted = 0;
    if (!SendMessageTimeoutW(edits.edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(value.c_str()),
                             SMTO_ABORTIFHUNG, 2000, &accepted) || !accepted) return false;
    HWND ok = GetDlgItem(search.dialog, IDOK);
    if (!ok) { qInfo() << "Natywny dialog: brak przycisku zatwierdzenia"; return false; }
    return PostMessageW(ok, BM_CLICK, 0, 0) != FALSE;
}
void screenshot(QQuickWindow *window, const QString &file) {
    QTest::qWait(150); const QImage image = window->grabWindow();
    need(!image.isNull() && image.save(file), QStringLiteral("Nie mozna zapisac zrzutu okna"));
}
void noPartial(const QString &dir) {
    need(QDir(dir).entryList({QStringLiteral("*.partial.mp4")}, QDir::Files | QDir::Hidden | QDir::System).isEmpty(),
         QStringLiteral("Pozostal plik partial"));
}
core::Project append(core::Project p, const core::Source &source) {
    p.sources.push_back(source); const auto result = core::appendSource(p, source.id);
    need(result.ok(), QString::fromStdString(result.error)); p = *result.project;
    p.profile.width = 640; p.profile.height = 360; return p;
}
double amplitude(const std::vector<float> &pcm, int first, int count, int channel, int frequency) {
    double re = 0, im = 0;
    for (int i = 0; i < count; ++i) {
        const double phase = 2 * std::numbers::pi * frequency * i / 48000;
        const float sample = pcm[static_cast<std::size_t>((first+i)*2+channel)];
        re += sample*std::cos(phase); im -= sample*std::sin(phase);
    }
    return 2 * std::hypot(re, im) / count;
}
void verifyAB(const QString &file, const QString &dir) {
    const auto probe = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-count_frames", "-show_streams", "-show_format", "-of", "json", file}, dir + "/ui-ffprobe.txt");
    const auto streams = QJsonDocument::fromJson(probe).object().value("streams").toArray();
    int video = 0, sound = 0;
    for (const auto &v : streams) {
        const auto s = v.toObject();
        if (s.value("codec_type").toString() == "video") {
            ++video; need(s.value("codec_name").toString() == "h264" && s.value("nb_read_frames").toString().toInt() == 300, QStringLiteral("Niepoprawna liczba obrazow migawki"));
        } else if (s.value("codec_type").toString() == "audio") {
            ++sound; need(s.value("codec_name").toString() == "aac" && s.value("sample_rate").toString().toInt() == 48000 && s.value("channels").toInt() == 2, QStringLiteral("Niepoprawne audio migawki"));
        }
    }
    need(video == 1 && sound == 1, QStringLiteral("Niepoprawna liczba strumieni"));
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-nostdin", "-i", file, "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, dir + "/ui-ffmpeg.txt");
    media::VideoReader reader; const auto opened = reader.open(path(file)); need(bool(opened), QString::fromStdString(opened.error));
    for (int index : {0, 149, 150, 299}) {
        const auto frame = reader.seekByIndex(index); need(bool(frame.frame), QStringLiteral("Brak obrazu"));
        const auto image = render::renderCpuFrame(*frame.frame, 640, 360);
        const auto offset = static_cast<std::size_t>(180 * image.stride + 320 * 4);
        const int b = image.pixels[offset], g = image.pixels[offset+1], r = image.pixels[offset+2];
        need(index < 150 ? (r > 160 && g < 90 && b < 90) : (b > 160 && g < 90 && r < 90), QStringLiteral("Zly kolor migawki"));
    }
    audio::AudioReader audio; const auto openedAudio = audio.open(path(file));
    need(bool(openedAudio) && audio.hasAudio(), QStringLiteral("Brak dzwieku migawki"));
    const auto block = audio.read(0, 480000); need(bool(block) && block.samples.size() == 960000, QStringLiteral("Niepelne PCM"));
    for (int ch = 0; ch < 2; ++ch) {
        const double a = amplitude(block.samples, 238400, 1600, ch, 440), ar = amplitude(block.samples, 238400, 1600, ch, 880);
        const double b = amplitude(block.samples, 240000, 1600, ch, 880), br = amplitude(block.samples, 240000, 1600, ch, 440);
        qInfo() << "Migawka kanal" << ch << "440 przed:" << a << "880 przed:" << ar << "880 po:" << b << "440 po:" << br;
        need(a > .02 && a > 3*ar && b > .02 && b > 3*br, QStringLiteral("Zly dzwiek przy cieciu"));
    }
}
}

class ExportJobUiTest : public QObject {
    Q_OBJECT
private slots:
    void windowAcceptance();
    void commitConflict();
};

void ExportJobUiTest::windowAcceptance() try {
    const auto dir = tempDir();
    const QString a = dir + "/A.mp4", b = dir + "/B.mp4";
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4")), a));
    QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("B.mp4")), b));
    const auto hashA = hash(a), hashB = hash(b);
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *editor = window->findChild<EditorController *>();
    auto *exporter = window->findChild<ExportController *>(QStringLiteral("exportController"));
    QVERIFY(editor && exporter);
    editor->importUrls({QUrl::fromLocalFile(a), QUrl::fromLocalFile(b)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    auto *model = editor->sourceModel(); QCOMPARE(model->rowCount(), 2);
    const auto idA = model->data(model->index(0, 0), app::SourceModel::SourceIdRole).toString();
    const auto idB = model->data(model->index(1, 0), app::SourceModel::SourceIdRole).toString();
    QVERIFY(!QUuid(idA).isNull() && !QUuid(idB).isNull() && idA != idB);
    const auto appendByUi = [&](const QString &id) {
        auto *row = findItem(window->contentItem(), [&](QQuickItem *item) {
            return item->objectName() == QLatin1String("sourceRow") && item->property("sourceId").toString() == id && item->isVisible();
        });
        auto *appendButton = named(window, "appendButton");
        if (!click(window, row)) return false;
        if (!QTest::qWaitFor([&] { return editor->selectedSourceId() == id; }, 5000)) return false;
        const auto revision = editor->documentRevision();
        if (!click(window, appendButton)) return false;
        return QTest::qWaitFor([&] { return editor->documentRevision() > revision; }, 5000);
    };
    QVERIFY(appendByUi(idA)); QVERIFY(appendByUi(idB));
    QCOMPARE(editor->timelineDurationUs(), qint64(10000000));
    auto *button = named(window, "exportButton"); QVERIFY(button);
    auto *dialog = window->findChild<QObject *>(QStringLiteral("exportFileDialog")); QVERIFY(dialog);
    screenshot(window, dir + "/normalna-praca.png");
    const auto startFromUi = [&](const QString &target) {
        if (!click(window, button)) return false;
        if (!QTest::qWaitFor([&] { return dialog->property("visible").toBool(); }, 5000)) return false;
        if (!QTest::qWaitFor([&] { return acceptNativeSave(target); }, 5000)) {
            QMetaObject::invokeMethod(dialog, "reject", Qt::DirectConnection);
            return false;
        }
        return QTest::qWaitFor([&] {
            return exporter->destination() == QUrl::fromLocalFile(target)
                && (exporter->busy() || exporter->state() == ExportController::Failed);
        }, 5000);
    };
    struct Trace { bool premature100 = false; bool missingAt100 = false; QList<int> progress; QList<int> states; };
    const auto trace = std::make_shared<Trace>();
    QObject::connect(exporter, &ExportController::changed, window, [trace, exporter] {
        trace->states.push_back(int(exporter->state())); trace->progress.push_back(exporter->progress());
        if (exporter->progress() == 100) {
            trace->premature100 |= exporter->state() != ExportController::Succeeded;
            trace->missingAt100 |= !QFileInfo::exists(exporter->destination().toLocalFile());
        }
    });
    const QString firstTarget = dir + "/migawka.mp4";
    QVERIFY2(startFromUi(firstTarget), "Nie udalo sie wybrac celu przez FileDialog i rozpoczac eksportu");
    QCOMPARE(exporter->destination(), QUrl::fromLocalFile(firstTarget));
    QVERIFY(exporter->busy()); QVERIFY(appendByUi(idA));
    QCOMPARE(editor->timelineDurationUs(), qint64(15000000));
    QVERIFY(exporter->busy()); screenshot(window, dir + "/eksport-w-toku.png");
    QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 180000);
    QCOMPARE(exporter->state(), ExportController::Succeeded); QCOMPARE(exporter->progress(), 100);
    QVERIFY(!trace->premature100 && !trace->missingAt100 && QFileInfo::exists(firstTarget));
    auto *progressBar = named(window, "exportProgress"); QVERIFY(progressBar);
    QTRY_VERIFY_WITH_TIMEOUT(progressBar->isVisible() && progressBar->property("value").toReal() == 100.0, 5000);
    QVERIFY(trace->states.contains(int(ExportController::Rendering)));
    QVERIFY(trace->states.contains(int(ExportController::Verifying)));
    QVERIFY(trace->states.contains(int(ExportController::Succeeded)));
    for (qsizetype i = 1; i < trace->progress.size(); ++i) QVERIFY(trace->progress[i] >= trace->progress[i-1]);
    QVERIFY(!exporter->message().isEmpty()); screenshot(window, dir + "/sukces.png");
    verifyAB(firstTarget, dir); noPartial(dir);
    qInfo() << "Stany eksportu:" << trace->states << "postep:" << trace->progress;

    // Dłuższy projekt pozwala przerwać faktyczne zapisy, również na szybkim CPU.
    for (int i = 0; i < 6; ++i) QVERIFY(appendByUi(idB));
    const QString cancelled = dir + "/anulowany.mp4";
    QVERIFY(startFromUi(cancelled)); QVERIFY(exporter->busy());
    QVERIFY(appendByUi(idB)); const auto changedRevision = editor->documentRevision();
    QVERIFY(QTest::qWaitFor([&] {
        return exporter->progress() > 0 || !QDir(dir).entryList({QStringLiteral("*.partial.mp4")}, QDir::Files | QDir::Hidden | QDir::System).isEmpty();
    }, 10000));
    QVERIFY(exporter->busy());
    auto *cancel = named(window, "cancelExportButton"); QTRY_VERIFY_WITH_TIMEOUT(cancel && cancel->isVisible(), 5000);
    QVERIFY(click(window, cancel)); QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 30000);
    QCOMPARE(exporter->state(), ExportController::Cancelled); QVERIFY(exporter->progress() < 100);
    QCOMPARE(editor->documentRevision(), changedRevision); QVERIFY(!QFileInfo::exists(cancelled)); noPartial(dir);
    screenshot(window, dir + "/anulowano.png");
    QCOMPARE(hash(a), hashA); QCOMPARE(hash(b), hashB);

    QVERIFY(!exporter->start(editor, QUrl())); QCOMPARE(exporter->state(), ExportController::Failed);
    QVERIFY(!exporter->message().isEmpty()); QVERIFY(exporter->progress() < 100);
    const QString existing = dir + "/istniejacy.mp4"; const QByteArray protectedBytes("istniejacy wynik");
    { QFile f(existing); QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::NewOnly)); QCOMPARE(f.write(protectedBytes), qint64(protectedBytes.size())); }
    QVERIFY(exporter->start(editor, QUrl::fromLocalFile(existing)));
    QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 30000); QCOMPARE(exporter->state(), ExportController::Failed);
    QVERIFY(!exporter->message().isEmpty());
    auto *visibleMessage = named(window, "exportMessage"); QVERIFY(visibleMessage);
    QTRY_VERIFY_WITH_TIMEOUT(visibleMessage->isVisible() && visibleMessage->property("text").toString() == exporter->message(), 5000);
    QVERIFY(visibleMessage->width() > 0 && visibleMessage->height() > 0);
    { QFile f(existing); QVERIFY(f.open(QIODevice::ReadOnly)); QCOMPARE(f.readAll(), protectedBytes); }
    screenshot(window, dir + "/blad.png");
    QVERIFY(exporter->start(editor, QUrl::fromLocalFile(a)));
    QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 30000); QCOMPARE(exporter->state(), ExportController::Failed);
    QVERIFY(!exporter->message().isEmpty()); QCOMPARE(hash(a), hashA); QCOMPARE(hash(b), hashB); noPartial(dir);

    const QString closing = dir + "/zamkniety.mp4";
    QVERIFY(startFromUi(closing)); QVERIFY(exporter->busy());
    QVERIFY(QTest::qWaitFor([&] {
        return exporter->progress() > 0 || !QDir(dir).entryList({QStringLiteral("*.partial.mp4")}, QDir::Files | QDir::Hidden | QDir::System).isEmpty();
    }, 10000));
    QVERIFY(exporter->busy());
    window->close();
    QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(!window->isVisible(), 30000);
    QCOMPARE(exporter->state(), ExportController::Cancelled); QVERIFY(!QFileInfo::exists(closing)); noPartial(dir);
    QCOMPARE(hash(a), hashA); QCOMPARE(hash(b), hashB);
    qInfo().noquote() << "Dowody okna T27:" << dir;
} catch (const std::exception &e) { QFAIL(e.what()); }

void ExportJobUiTest::commitConflict() try {
    const auto dir = tempDir();
    const auto input = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4"));
    const auto meta = media::probe(path(input)); QVERIFY2(bool(meta), meta.error.c_str());
    const auto project = append(core::Project{}, meta.source);
    const QString target = dir + "/konflikt.mp4"; const QByteArray foreign("cudzy wynik bez zmian");
    bool verifierCalled = false, conflict = false;
    try {
        exporting::RenderJob job(project);
        static_cast<void>(job.run(path(target), [&](const fs::path &, const exporting::RenderResult &) {
            verifierCalled = true; QFile f(target);
            need(f.open(QIODevice::WriteOnly | QIODevice::NewOnly) && f.write(foreign) == foreign.size(), QStringLiteral("Nie mozna utworzyc konfliktu"));
            return true;
        }));
    } catch (const exporting::OutputError &e) { conflict = e.windowsCode() == 183; qInfo() << "Konflikt Windows:" << e.windowsCode() << e.what(); }
    QVERIFY(verifierCalled && conflict); QFile f(target); QVERIFY(f.open(QIODevice::ReadOnly)); QCOMPARE(f.readAll(), foreign);
    noPartial(dir); qInfo().noquote() << "Dowod konfliktu:" << dir;
} catch (const std::exception &e) { QFAIL(e.what()); }

QTEST_MAIN(ExportJobUiTest)
#include "tst_export_job_ui.moc"
