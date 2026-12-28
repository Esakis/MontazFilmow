#include "export/VerifyOutput.h"
#include "app/ExportController.h"
#include "ExportTestSupport.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QCryptographicHash>

using namespace montaz::exporting;

namespace {
QString caseDirectory()
{
    const auto dir = QDir(QString::fromUtf8(ENCODER_CHOICE_OUTPUT_PATH))
        .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    need(QDir().mkpath(dir), QStringLiteral("Nie można utworzyć katalogu próby"));
    qInfo().noquote() << "Dowody:" << dir;
    return dir;
}

void noPartial(const QString& dir)
{
    need(QDir(dir).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty(),
         QStringLiteral("Pozostał plik tymczasowy"));
}

void renderCut(const QString& dir, const QString& name, EncoderSettings encoder,
               const char* expectedEncoder, bool expectFallback, bool integerRate = false)
{
    auto project = rangeProject(30, 89);
    project.profile.fpsNum = integerRate ? 30 : 30000;
    project.profile.fpsDen = integerRate ? 1 : 1001;
    const QString target = dir + '/' + name + ".mp4";
    RenderSettings settings;
    settings.mode = RenderMode::FullRender;
    settings.encoder = encoder;
    bool verified = false;
    const auto result = RenderJob(project, settings).run(path(target),
        [&](const fs::path& partial, const RenderResult& r) {
            need(!QFileInfo::exists(target), QStringLiteral("Cel przed zatwierdzeniem"));
            need(r.videoFrames == 60 && r.audioSamples == 96000, QStringLiteral("Błędne liczniki A/V"));
            inspect(partial, 60, 96000, 31, false, false, nullptr, integerRate ? 30 : 30000, integerRate ? 1 : 1001);
            verified = verifyOutput(partial, project.profile, r);
            return verified;
        });
    need(verified && QFileInfo::exists(target), QStringLiteral("Brak weryfikacji lub pliku"));
    need(result.videoEncoder.name == expectedEncoder, QStringLiteral("Nieoczekiwany koder: ")
         + QString::fromStdString(result.videoEncoder.name));
    need(result.videoEncoder.encodedFrames == 60 && result.videoEncoderCalls == 60,
         QStringLiteral("Nie zakodowano 60 klatek"));
    need(!result.videoEncoder.parameters.empty(), QStringLiteral("Brak parametrów kodera"));
    need(expectFallback == !result.videoEncoder.fallbackReason.empty(), QStringLiteral("Błędny powód fallbacku"));
    need(result.videoCopiedPackets == 0, QStringLiteral("Render zastąpiono kopiowaniem"));
    QByteArray images;
    inspect(path(target), 60, 96000, 31, false, false, &images, integerRate ? 30 : 30000, integerRate ? 1 : 1001);
    save(dir + '/' + name + "-obrazy.csv", images);
    const auto report = QByteArray("koder: ") + QByteArray::fromStdString(result.videoEncoder.name)
        + "\nparametry: " + QByteArray::fromStdString(result.videoEncoder.parameters)
        + "\npowód fallbacku: " + QByteArray::fromStdString(result.videoEncoder.fallbackReason)
        + "\nplan obrazu: " + QByteArray::fromStdString(result.plan.video.reason)
        + "\nplan audio: " + QByteArray::fromStdString(result.plan.audio.reason)
        + "\nklatki kodera: " + QByteArray::number(result.videoEncoder.encodedFrames)
        + "\nwywołania kodera: " + QByteArray::number(result.videoEncoderCalls)
        + "\npróbki audio: " + QByteArray::number(result.audioSamples) + '\n';
    save(dir + '/' + name + "-plan.txt", report);
    qInfo().noquote() << report;
    const auto base = dir + '/' + name;
    independent(target, base, 60, 96000, {}, QStringLiteral("io-31-90"));
    if (integerRate) {
        const auto frames = process(QString::fromUtf8(FFPROBE_PATH),
            {"-v", "error", "-select_streams", "v:0", "-show_entries", "frame=pict_type", "-of", "csv=p=0", target},
            base + "-typy-klatek.txt");
        int bframes = 0;
        for (const auto& line : frames.split('\n')) if (line.trimmed().startsWith('B')) ++bframes;
        need(bframes > 0, QStringLiteral("RTX 30 fps nie wygenerował B-frames"));
        qInfo() << "RTX 30 fps B-frames:" << bframes;
    }
    need(QFile::remove(base + "-decoded.f32le"), QStringLiteral("Nie usunięto własnego surowego PCM"));
    audio::AudioReader original, output;
    need(bool(original.open(path(fixture("t17-numbered-30.mp4")))) && bool(output.open(path(target))),
         QStringLiteral("Nie otwarto audio do porównania"));
    const auto ref = original.read(48000, 96000);
    const auto actual = output.read(0, 96000);
    need(bool(ref) && bool(actual) && ref.samples.size() == 192000 && actual.samples.size() == 192000,
         QStringLiteral("Niepełne PCM"));
    for (int start : {12000, 36000, 60000, 84000}) for (int channel = 0; channel < 2; ++channel) {
        const double hz = 400.0 + 100.0 * (1.0 + (start + 480.0) / 48000.0);
        const auto a = amplitude(ref.samples, start, 960, channel, hz);
        const auto b = amplitude(actual.samples, start, 960, channel, hz);
        need(a > 0.02 && b > a * 0.5 && b < a * 2.0, QStringLiteral("Niezgodny dźwięk po cięciu"));
    }
    noPartial(dir);
}
}

class EncoderChoiceTest : public QObject {
    Q_OBJECT
private slots:
    void controlled() { try {
        const auto dir = caseDirectory();
        renderCut(dir, "auto-bez-nvenc", {EncoderPreference::Auto, false}, "libx264", true);
        renderCut(dir, "cpu-bez-nvenc", {EncoderPreference::Cpu, false}, "libx264", false);
        const auto project = rangeProject(30, 89);
        RenderSettings settings; settings.mode = RenderMode::FullRender;
        settings.encoder = {EncoderPreference::Nvidia, false};
        const auto target = dir + "/nvidia-niedostepna.mp4";
        bool verified = false, failed = false;
        try {
            static_cast<void>(RenderJob(project, settings).run(path(target), [&](const fs::path&, const RenderResult&) {
                verified = true; return true;
            }));
        } catch (const NvidiaEncoderInitializationError& e) {
            failed = true; need(*e.what() != '\0', QStringLiteral("Pusty błąd NVIDIA"));
            qInfo() << "Wymuszony błąd NVIDIA:" << e.what();
        }
        QVERIFY(failed); QVERIFY(!verified); QVERIFY(!QFileInfo::exists(target)); noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }

    void hardware() { try {
        const auto dir = caseDirectory();
        renderCut(dir, "nvidia-rtx", {EncoderPreference::Nvidia, true}, "h264_nvenc", false);
        renderCut(dir, "nvidia-rtx-30", {EncoderPreference::Nvidia, true}, "h264_nvenc", false, true);
        renderCut(dir, "auto-rtx", {EncoderPreference::Auto, true}, "h264_nvenc", false);
        renderCut(dir, "cpu-rtx", {EncoderPreference::Cpu, true}, "libx264", false);
    } catch (const std::exception& e) { QFAIL(e.what()); } }

    void ioFailure() { try {
        const auto dir = caseDirectory();
        const auto project = rangeProject(30, 89);
        QFile input(fixture("t17-numbered-30.mp4"));
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto inputHash = QCryptographicHash::hash(input.readAll(), QCryptographicHash::Sha256);
        input.close();
        RenderSettings settings; settings.mode = RenderMode::FullRender;
        settings.encoder = qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1
            ? EncoderSettings{EncoderPreference::Nvidia, true}
            : EncoderSettings{EncoderPreference::Auto, false};
        OutputOptions options; options.failAfterBytes = 100;
        bool verified = false, failed = false;
        int opened = 0, plans = 0;
        try {
            static_cast<void>(RenderJob(project, settings).run(path(dir + "/blad.mp4"),
                [&](const fs::path&, const RenderResult&) { verified = true; return true; }, {}, options, {}, {},
                [&](const ExportPlan&, const std::string&) { ++plans; },
                [&](const EncoderReport&) { ++opened; }));
        } catch (const OutputError& e) {
            failed = true; QCOMPARE(e.windowsCode(), 112UL); qInfo() << "Błąd I/O:" << e.what() << e.windowsCode();
        }
        QVERIFY(failed); QVERIFY(!verified); QCOMPARE(opened, 1); QCOMPARE(plans, 1);
        QVERIFY(!QFileInfo::exists(dir + "/blad.mp4")); noPartial(dir);
        QVERIFY(input.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(input.readAll(), QCryptographicHash::Sha256), inputHash);
    } catch (const std::exception& e) { QFAIL(e.what()); } }

    void copyDoesNotOpenEncoder() { try {
        const auto dir = caseDirectory();
        const auto project = append(core::Project{}, source(fixture("A.mp4")));
        RenderSettings settings; settings.mode = RenderMode::Automatic;
        settings.encoder = {EncoderPreference::Nvidia, false};
        const auto target = dir + "/kopia.mp4";
        bool verified = false;
        const auto result = RenderJob(project, settings).run(path(target),
            [&](const fs::path& partial, const RenderResult& r) {
                verified = verifyOutput(partial, project.profile, r); return verified;
            });
        QVERIFY(verified); QVERIFY(result.plan.video.canCopy());
        QCOMPARE(result.videoEncoderCalls, std::uint64_t(0));
        QVERIFY(result.videoCopiedPackets > 0); QVERIFY(result.videoEncoder.name.empty());
        independent(target, dir + "/kopia", 150, 240000);
        QVERIFY(QFile::remove(dir + "/kopia-decoded.f32le")); noPartial(dir);
    } catch (const std::exception& e) { QFAIL(e.what()); } }

    void window() { try {
        const auto dir = caseDirectory();
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(window); window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
        auto* controller = window->findChild<app::ExportController*>(QStringLiteral("exportController"));
        QVERIFY(controller);
        const auto find = [](QQuickItem* root, const QString& name, const auto& self) -> QQuickItem* {
            if (!root) return nullptr;
            if (root->objectName() == name) return root;
            for (auto* child : root->childItems()) if (auto* item = self(child, name, self)) return item;
            return nullptr;
        };
        auto* selector = find(window->contentItem(), QStringLiteral("exportEncoderSelector"), find);
        QVERIFY(selector && selector->isVisible() && selector->isEnabled());
        auto project = rangeProject(30, 89); project.profile.fpsNum = 30000; project.profile.fpsDen = 1001;
        for (int choice : {0, 1, 2}) {
            const auto click = selector->mapToScene(QPointF(selector->width()/2, selector->height()/2)).toPoint();
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, click);
            QTRY_VERIFY_WITH_TIMEOUT(selector->hasActiveFocus(), 5000);
            QTest::qWait(100);
            QVERIFY(window->grabWindow().save(dir + QStringLiteral("/lista-%1.png").arg(choice)));
            QTest::keyClick(window, Qt::Key_Home);
            for (int i = 0; i < choice; ++i) QTest::keyClick(window, Qt::Key_Down);
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(int(controller->encoderChoice()), choice, 5000);
            QTest::qWait(100);
            QVERIFY(window->grabWindow().save(dir + QStringLiteral("/wybor-%1.png").arg(choice)));
            const auto target = dir + QStringLiteral("/okno-%1.mp4").arg(choice);
            QVERIFY(controller->startSnapshot(project, QUrl::fromLocalFile(target), {}, controller->encoderChoice()));
            QTRY_VERIFY_WITH_TIMEOUT(!controller->busy(), 300000);
            if (choice == 1 && qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1
                && controller->state() == app::ExportController::Failed) {
                QVERIFY(!controller->message().trimmed().isEmpty());
                QVERIFY(!QFileInfo::exists(target)); noPartial(dir); continue;
            }
            QCOMPARE(controller->state(), app::ExportController::Succeeded);
            if (choice == 0 && qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1
                && controller->videoEncoderName() == QStringLiteral("libx264")) {
                QVERIFY(!controller->encoderFallbackReason().trimmed().isEmpty());
            } else {
                QCOMPARE(controller->videoEncoderName(), choice == 2 ? QStringLiteral("libx264") : QStringLiteral("h264_nvenc"));
            }
            QVERIFY(!controller->videoEncoderParameters().isEmpty());
            QCOMPARE(controller->progress(), 100);
            auto* button = find(window->contentItem(), QStringLiteral("exportDetailsButton"), find);
            QVERIFY(button && button->isVisible());
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                button->mapToScene(QPointF(button->width()/2, button->height()/2)).toPoint());
            auto* details = find(window->contentItem(), QStringLiteral("exportDetailsText"), find);
            QVERIFY(details);
            QTRY_VERIFY_WITH_TIMEOUT(details->isVisible(), 5000);
            QVERIFY(details->property("text").toString().contains(controller->videoEncoderName()));
            QTest::qWait(100);
            QVERIFY(window->grabWindow().save(dir + QStringLiteral("/wynik-%1.png").arg(choice)));
            QTest::keyClick(window, Qt::Key_Escape);
            QByteArray images;
            inspect(path(target), 60, 96000, 31, false, false, &images, 30000, 1001);
            save(dir + QStringLiteral("/okno-%1-obrazy.csv").arg(choice), images);
            independent(target, dir + QStringLiteral("/okno-%1-audyt").arg(choice), 60, 96000, {}, QStringLiteral("io-31-90"));
            noPartial(dir);
            qInfo() << "Wybor" << choice << "koder" << controller->videoEncoderName() << "plik" << target;
        }
    } catch (const std::exception& e) { QFAIL(e.what()); } }
};

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("hardware")) && qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1) {
        qInfo("Próba RTX pominięta: ustaw MONTAZ_TEST_RTX=1; brak odbioru GPU");
        return 77;
    }
    EncoderChoiceTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_encoder_choice.moc"
