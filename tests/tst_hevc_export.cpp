#include "ExportTestSupport.h"
#include "core/Cue.h"
#include "export/VerifyOutput.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/SourceModel.h"
#include "preview/TimelineMedia.h"
#include "cache/CacheStore.h"
#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <dxgi1_2.h>
#include <wrl/client.h>

using namespace montaz;
using namespace montaz::exporting;
using Microsoft::WRL::ComPtr;

namespace {
std::optional<std::uint64_t> rtxLuid()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) return {};
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return {};
        if (desc.VendorId == 0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            && QString::fromWCharArray(desc.Description).contains("RTX", Qt::CaseInsensitive))
            return (std::uint64_t(std::uint32_t(desc.AdapterLuid.HighPart)) << 32) | desc.AdapterLuid.LowPart;
    }
    return {};
}

QString tempDir()
{
    const auto dir = QDir(QString::fromUtf8(HEVC_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    need(QDir().mkpath(dir), QStringLiteral("Nie można utworzyć katalogu próby"));
    return dir;
}

core::Project projectWithEffects()
{
    auto project = append(core::Project{}, source(fixture("A.mp4")));
    for (auto &clip : project.clips)
        if (clip.track == core::TrackKind::Video) {
            clip.effects.grayscaleIntensity = .6;
            clip.effects.contrast = 1.1;
            clip.effects.brightness = .05;
        }
    core::CaptionStyle style;
    style.sizeRelative = .12;
    style.outlineRelative = .006;
    const auto added = core::addCue(project, 1000000, "R24 HEVC", 2000000, style);
    need(bool(added.project), QString::fromStdString(added.error));
    return *added.project;
}

void inspectHevc(const QString &file, const QString &dir, int frames, int width, int height, int seconds)
{
    const auto bytes = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-count_frames", "-show_streams",
        "-show_format", "-of", "json", file}, dir + "/probe.txt");
    const auto doc = QJsonDocument::fromJson(bytes);
    need(doc.isObject(), QStringLiteral("Brak metadanych MP4"));
    int video = 0, audio = 0;
    for (const auto &item : doc.object().value("streams").toArray()) {
        const auto stream = item.toObject();
        if (stream.value("codec_type").toString() == "video") {
            ++video;
            need(stream.value("codec_name").toString() == "hevc", QStringLiteral("Wynik nie jest HEVC"));
            const auto tag = stream.value("codec_tag_string").toString();
            need(tag == "hvc1", QStringLiteral("Nieprawidłowy tag HEVC MP4: ") + tag);
            need(stream.value("width").toInt() == width && stream.value("height").toInt() == height,
                 QStringLiteral("Nieprawidłowe wymiary"));
            need(stream.value("pix_fmt").toString() == "yuv420p", QStringLiteral("Nieprawidłowy format SDR 8 bit"));
            need(stream.value("nb_read_frames").toString().toInt() == frames, QStringLiteral("Nieprawidłowa liczba klatek"));
            need(stream.value("color_space").toString() == "bt709"
                && stream.value("color_primaries").toString() == "bt709"
                && stream.value("color_transfer").toString() == "bt709"
                && stream.value("color_range").toString() == "tv", QStringLiteral("Nieprawidłowa sygnalizacja SDR BT.709"));
            need(std::abs(stream.value("duration").toString().toDouble() - seconds) < .02,
                 QStringLiteral("Nieprawidłowy czas obrazu"));
            qInfo() << "R24 ffprobe HEVC tag" << tag << "frames" << frames << "size" << width << height
                    << "colors" << stream.value("color_space") << stream.value("color_range");
        } else if (stream.value("codec_type").toString() == "audio") {
            ++audio;
            need(stream.value("codec_name").toString() == "aac" && stream.value("sample_rate").toString() == "48000"
                && stream.value("channels").toInt() == 2, QStringLiteral("Nieprawidłowy AAC"));
            need(std::abs(stream.value("duration").toString().toDouble() - seconds) < .05,
                 QStringLiteral("Nieprawidłowy czas audio"));
        }
    }
    need(video == 1 && audio == 1, QStringLiteral("Brak pary strumieni HEVC/AAC"));
    process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", file,
        "-map", "0:v:0", "-map", "0:a:0", "-f", "null", "-"}, dir + "/decode.txt");
    media::VideoReader reader;
    const auto opened = reader.open(path(file));
    need(bool(opened), QString::fromStdString(opened.error));
    int decoded = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        need(frame.status == media::VideoReadStatus::Frame && bool(frame.frame), QString::fromStdString(frame.error));
        ++decoded;
    }
    need(decoded == frames, QStringLiteral("Niepełne dekodowanie obrazu"));
    audio::AudioReader sound;
    const auto audioOpen = sound.open(path(file));
    need(bool(audioOpen) && sound.hasAudio(), QStringLiteral("Nie otwarto dźwięku AAC"));
    const auto pcm = sound.read(0, std::size_t(seconds * 48000));
    need(bool(pcm) && pcm.samples.size() == std::size_t(seconds * 48000 * 2),
         QStringLiteral("Niepełne dekodowanie PCM"));
    for (int channel = 0; channel < 2; ++channel)
        need(amplitude(pcm.samples, 12000, 12000, channel, 440) > .02,
             QStringLiteral("Brak oczekiwanego tonu w dekodowanym AAC"));
}
}

class HevcExportTest : public QObject {
    Q_OBJECT
private slots:
    void cpuAndFallback();
    void rtxRoutes();
    void cancelAndReject();
    void fourK();
    void shortEndings();
    void windowWorkflow();
};

void HevcExportTest::cpuAndFallback()
{
    try {
        QVERIFY(RenderSettings{}.encoder.codec == VideoCodec::H264);
        const auto dir = tempDir();
        const auto project = projectWithEffects();
        RenderSettings cpu;
        cpu.mode = RenderMode::FullRender;
        cpu.encoder.preference = EncoderPreference::Cpu;
        cpu.encoder.codec = VideoCodec::Hevc;
        const auto hevcPath = QDir(dir).filePath("cpu.mp4");
        const auto hevc = RenderJob(project, cpu).run(path(hevcPath), [&](const auto &f, const auto &r) {
            return verifyOutput(f, project.profile, r);
        });
        QCOMPARE(hevc.videoFrames, qint64(150));
        QCOMPARE(hevc.audioSamples, qint64(240000));
        QVERIFY(hevc.videoCodec == VideoCodec::Hevc);
        QCOMPARE(hevc.videoCopiedPackets, std::uint64_t(0));
        QCOMPARE(QString::fromStdString(hevc.videoEncoder.name), QStringLiteral("libx265"));
        QVERIFY(hevc.videoEncoder.route == VideoEncodeRoute::Cpu);
        const auto cpuDir = QDir(dir).filePath("cpu-inspection"); QVERIFY(QDir().mkpath(cpuDir));
        inspectHevc(hevcPath, cpuDir, 150, 640, 360, 5);

        auto fallbackProject = append(core::Project{}, source(fixture("A.mp4")));
        RenderSettings automatic;
        automatic.mode = RenderMode::Automatic;
        automatic.encoder.preference = EncoderPreference::Auto;
        automatic.encoder.codec = VideoCodec::Hevc;
        automatic.encoder.allowNvenc = false;
        const auto fallbackPath = QDir(dir).filePath("fallback.mp4");
        const auto fallback = RenderJob(fallbackProject, automatic).run(path(fallbackPath), [&](const auto &f, const auto &r) {
            return verifyOutput(f, fallbackProject.profile, r);
        });
        QCOMPARE(fallback.videoCopiedPackets, std::uint64_t(0));
        QVERIFY(fallback.videoCodec == VideoCodec::Hevc);
        QCOMPARE(QString::fromStdString(fallback.videoEncoder.name), QStringLiteral("libx265"));
        QVERIFY(fallback.videoEncoder.route == VideoEncodeRoute::Cpu);
        const auto fallbackDir = QDir(dir).filePath("fallback-inspection"); QVERIFY(QDir().mkpath(fallbackDir));
        inspectHevc(fallbackPath, fallbackDir, 150, 640, 360, 5);

        auto h264Settings = cpu;
        h264Settings.encoder.codec = VideoCodec::H264;
        const auto h264Path = QDir(dir).filePath("h264.mp4");
        const auto h264 = RenderJob(project, h264Settings).run(path(h264Path), [&](const auto &f, const auto &r) {
            return verifyOutput(f, project.profile, r);
        });
        QCOMPARE(QString::fromStdString(h264.videoEncoder.name), QStringLiteral("libx264"));
        auto rejects = [&](const QString &file, const RenderResult &wrong) {
            try { return !verifyOutput(path(file), project.profile, wrong); }
            catch (const std::exception &) { return true; }
        };
        QVERIFY2(rejects(hevcPath, h264), "Weryfikator zaakceptował HEVC dla oczekiwanego H.264");
        QVERIFY2(rejects(h264Path, hevc), "Weryfikator zaakceptował H.264 dla oczekiwanego HEVC");
        qInfo().noquote() << "R24 CPU/fallback and wrong-codec evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HevcExportTest::rtxRoutes()
{
    if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1) QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    try {
        const auto luid = rtxLuid();
        QVERIFY(luid.has_value());
        const auto dir = tempDir();
        const auto project = projectWithEffects();
        RenderSettings cpu;
        cpu.mode = RenderMode::FullRender;
        cpu.encoder.preference = EncoderPreference::Cpu;
        cpu.encoder.codec = VideoCodec::Hevc;
        const auto referencePath = QDir(dir).filePath("reference.mp4");
        const auto reference = RenderJob(project, cpu).run(path(referencePath), [&](const auto &f, const auto &r) {
            return verifyOutput(f, project.profile, r);
        });
        QCOMPARE(reference.videoFrames, qint64(150));
        for (const bool surface : {false, true}) {
            RenderSettings settings;
            settings.mode = RenderMode::FullRender;
            settings.encoder.preference = EncoderPreference::Nvidia;
            settings.encoder.codec = VideoCodec::Hevc;
            settings.tryD3D11Nvenc = surface;
            const auto file = QDir(dir).filePath(surface ? "d3d11.mp4" : "ram.mp4");
            QStringList opened;
            const auto result = RenderJob(project, settings).run(path(file), [&](const auto &f, const auto &r) {
                return verifyOutput(f, project.profile, r);
            }, {}, {}, {}, {}, {}, [&](const EncoderReport &r) { opened << QString::fromStdString(r.name); });
            QCOMPARE(result.videoFrames, qint64(150));
            QCOMPARE(result.audioSamples, qint64(240000));
            QVERIFY(result.videoCodec == VideoCodec::Hevc);
            QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
            QCOMPARE(QString::fromStdString(result.videoEncoder.name), QStringLiteral("hevc_nvenc"));
            QVERIFY(result.videoEncoder.route == (surface ? VideoEncodeRoute::D3D11Nvenc : VideoEncodeRoute::NvencRam));
            QVERIFY2(result.fallbackReason.empty(), result.fallbackReason.c_str());
            QVERIFY(!opened.isEmpty());
            for (const auto &name : opened) QCOMPARE(name, QStringLiteral("hevc_nvenc"));
            if (surface) {
                QCOMPARE(result.videoEncoder.gpu.adapterLuid, *luid);
                QCOMPARE(result.videoEncoder.gpu.hardwareFrames, std::uint64_t(150));
                QCOMPARE(result.videoEncoder.gpu.fullReadbacks, std::uint64_t(0));
            }
            const auto inspection = QDir(dir).filePath(surface ? "d3d11-inspection" : "ram-inspection");
            QVERIFY(QDir().mkpath(inspection));
            inspectHevc(file, inspection, 150, 640, 360, 5);
            for (const qint64 time : {500000LL, 1500000LL, 3500000LL}) {
                media::VideoReader cpuReader, gpuReader;
                QVERIFY(bool(cpuReader.open(path(referencePath))));
                QVERIFY(bool(gpuReader.open(path(file))));
                const auto a = cpuReader.seek(time), b = gpuReader.seek(time);
                QVERIFY(a.frame && b.frame);
                const auto x = render::renderCpuFrame(*a.frame, 640, 360);
                const auto y = render::renderCpuFrame(*b.frame, 640, 360);
                qint64 diff = 0, count = 0, white = 0;
                for (int py = 4; py < 356; py += 4) for (int px = 4; px < 636; px += 4) {
                    const auto i = std::size_t(py * x.stride + px * 4);
                    if (x.pixels[i] > 210 && x.pixels[i + 1] > 210 && x.pixels[i + 2] > 210) ++white;
                    for (int channel = 0; channel < 3; ++channel)
                        diff += std::abs(int(x.pixels[i + channel]) - int(y.pixels[i + channel]));
                    ++count;
                }
                qInfo() << "R24 HEVC CPU vs RTX" << surface << "time" << time
                        << "mean RGB difference" << double(diff) / (count * 3) << "white caption samples" << white;
                QVERIFY(double(diff) / (count * 3) < 12.);
                if (time == 1500000) QVERIFY(white > 2);
            }
            qInfo() << "R24 RTX route" << surface << "LUID" << Qt::hex << *luid << Qt::dec
                    << "hardware frames" << result.videoEncoder.gpu.hardwareFrames
                    << "readbacks" << result.videoEncoder.gpu.fullReadbacks;
        }
        RenderSettings automatic;
        automatic.mode = RenderMode::Automatic;
        automatic.encoder.preference = EncoderPreference::Auto;
        automatic.encoder.codec = VideoCodec::Hevc;
        QStringList attempts;
        const auto autoFile = QDir(dir).filePath("auto.mp4");
        const auto autoResult = RenderJob(project, automatic).run(path(autoFile), [&](const auto &f, const auto &r) {
            return verifyOutput(f, project.profile, r);
        }, {}, {}, {}, {}, {}, [&](const EncoderReport &r) { attempts << QString::fromStdString(r.name); });
        QVERIFY(autoResult.videoCodec == VideoCodec::Hevc);
        QCOMPARE(autoResult.videoCopiedPackets, std::uint64_t(0));
        QVERIFY(!attempts.isEmpty());
        for (const auto &name : attempts)
            QVERIFY(name == QStringLiteral("hevc_nvenc") || name == QStringLiteral("libx265"));
        const auto chosen = QString::fromStdString(autoResult.videoEncoder.name);
        QVERIFY(chosen == QStringLiteral("hevc_nvenc") || chosen == QStringLiteral("libx265"));
        const auto autoDir = QDir(dir).filePath("auto-inspection"); QVERIFY(QDir().mkpath(autoDir));
        inspectHevc(autoFile, autoDir, 150, 640, 360, 5);
        qInfo() << "R24 HEVC Auto chosen" << chosen << "attempts" << attempts
                << "fallback" << QString::fromStdString(autoResult.fallbackReason);
        qInfo().noquote() << "R24 RTX evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HevcExportTest::cancelAndReject()
{
    try {
        const auto dir = tempDir();
        const auto project = projectWithEffects();
        for (const bool surface : {false, true}) {
            RenderSettings settings;
            settings.mode = RenderMode::FullRender;
            settings.encoder.preference = EncoderPreference::Nvidia;
            settings.encoder.codec = VideoCodec::Hevc;
            settings.encoder.allowNvenc = false;
            settings.tryD3D11Nvenc = surface;
            const auto dest = path(QDir(dir).filePath(surface ? "reject-surface.mp4" : "reject-ram.mp4"));
            bool rejected = false;
            try {
                (void)RenderJob(project, settings).run(dest, [&](const auto &f, const auto &r) {
                    return verifyOutput(f, project.profile, r);
                });
            } catch (const std::exception &e) { rejected = true; qInfo() << "R24 rejected" << surface << e.what(); }
            QVERIFY(rejected);
            QVERIFY(!fs::exists(dest));
        }
        RenderSettings incompatible;
        incompatible.mode = RenderMode::FullRender;
        incompatible.encoder.preference = EncoderPreference::Cpu;
        incompatible.encoder.codec = VideoCodec::Hevc;
        incompatible.tryD3D11Nvenc = true;
        const auto invalid = path(QDir(dir).filePath("incompatible.mp4"));
        bool invalidRejected = false;
        try {
            (void)RenderJob(project, incompatible).run(invalid, [&](const auto &f, const auto &r) {
                return verifyOutput(f, project.profile, r);
            });
        } catch (const std::exception &e) { invalidRejected = true; qInfo() << "R24 incompatible route" << e.what(); }
        QVERIFY(invalidRejected);
        QVERIFY(!fs::exists(invalid));
        RenderSettings settings;
        settings.mode = RenderMode::FullRender;
        settings.encoder.preference = EncoderPreference::Cpu;
        settings.encoder.codec = VideoCodec::Hevc;
        const auto cancelled = path(QDir(dir).filePath("cancelled.mp4"));
        std::stop_source stop;
        bool reached = false, rejected = false;
        try {
            (void)RenderJob(project, settings).run(cancelled, [&](const auto &f, const auto &r) {
                return verifyOutput(f, project.profile, r);
            }, {}, {}, stop.get_token(), [&](int progress) {
                if (progress >= 5) { reached = true; stop.request_stop(); }
            });
        } catch (const std::exception &e) { rejected = true; qInfo() << "R24 cancellation" << e.what(); }
        QVERIFY(reached && rejected);
        QVERIFY(!fs::exists(cancelled));
        QVERIFY(QDir(dir).entryList({"*.partial*"}, QDir::Files | QDir::Hidden).isEmpty());
        qInfo().noquote() << "R24 rejection/cancellation evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HevcExportTest::fourK()
{
    try {
        const auto dir = tempDir();
        const auto clip = QDir(dir).filePath("one-second.mp4");
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-i", fixture("A.mp4"),
            "-t", "1", "-c:v", "libx264", "-preset", "ultrafast", "-threads", "2", "-c:a", "aac", clip},
            QDir(dir).filePath("fixture.txt"));
        auto project = append(core::Project{}, source(clip));
        project.profile.width = 3840;
        project.profile.height = 2160;
        RenderSettings settings;
        settings.mode = RenderMode::FullRender;
        settings.encoder.preference = EncoderPreference::Cpu;
        settings.encoder.codec = VideoCodec::Hevc;
        const auto file = QDir(dir).filePath("four-k.mp4");
        const auto result = RenderJob(project, settings).run(path(file), [&](const auto &f, const auto &r) {
            return verifyOutput(f, project.profile, r);
        });
        QCOMPARE(result.videoFrames, qint64(30));
        QCOMPARE(result.audioSamples, qint64(48000));
        QCOMPARE(QString::fromStdString(result.videoEncoder.name), QStringLiteral("libx265"));
        const auto inspection = QDir(dir).filePath("inspection"); QVERIFY(QDir().mkpath(inspection));
        inspectHevc(file, inspection, 30, 3840, 2160, 1);
        if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") == 1) {
            const auto luid = rtxLuid(); QVERIFY(luid.has_value());
            settings.encoder.preference = EncoderPreference::Nvidia;
            settings.tryD3D11Nvenc = true;
            const auto gpuFile = QDir(dir).filePath("four-k-d3d11.mp4");
            const auto gpu = RenderJob(project, settings).run(path(gpuFile), [&](const auto &f, const auto &r) {
                return verifyOutput(f, project.profile, r);
            });
            QCOMPARE(gpu.videoFrames, qint64(30));
            QCOMPARE(gpu.videoEncoder.gpu.adapterLuid, *luid);
            QCOMPARE(gpu.videoEncoder.gpu.hardwareFrames, std::uint64_t(30));
            QCOMPARE(gpu.videoEncoder.gpu.fullReadbacks, std::uint64_t(0));
            QCOMPARE(QString::fromStdString(gpu.videoEncoder.name), QStringLiteral("hevc_nvenc"));
            const auto gpuInspection = QDir(dir).filePath("gpu-inspection"); QVERIFY(QDir().mkpath(gpuInspection));
            inspectHevc(gpuFile, gpuInspection, 30, 3840, 2160, 1);
        }
        qInfo().noquote() << "R24 4K evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HevcExportTest::shortEndings()
{
    try {
        const auto dir = tempDir();
        for (const bool fractional : {false, true}) {
            auto project = fractional ? rangeProject(148, 149) : rangeProject(30, 30);
            if (fractional) { project.profile.fpsNum = 30000; project.profile.fpsDen = 1001; }
            const auto expectedFrames = fractional ? 2 : 1;
            const auto name = fractional ? QStringLiteral("fractional") : QStringLiteral("one-frame");
            const auto file = QDir(dir).filePath(name + ".mp4");
            RenderSettings settings;
            settings.mode = RenderMode::FullRender;
            settings.encoder.preference = EncoderPreference::Cpu;
            settings.encoder.codec = VideoCodec::Hevc;
            const auto result = RenderJob(project, settings).run(path(file), [&](const auto &f, const auto &r) {
                return verifyOutput(f, project.profile, r);
            });
            QCOMPARE(result.videoFrames, qint64(expectedFrames));
            QVERIFY(result.videoCodec == VideoCodec::Hevc);
            const auto bytes = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-count_frames", "-select_streams", "v:0",
                "-show_entries", "stream=codec_name,codec_tag_string,nb_read_frames,duration", "-of", "json", file},
                QDir(dir).filePath(name + "-probe.txt"));
            const auto streams = QJsonDocument::fromJson(bytes).object().value("streams").toArray();
            QCOMPARE(streams.size(), 1);
            const auto stream = streams[0].toObject();
            QCOMPARE(stream.value("codec_name").toString(), QStringLiteral("hevc"));
            QCOMPARE(stream.value("codec_tag_string").toString(), QStringLiteral("hvc1"));
            QCOMPARE(stream.value("nb_read_frames").toString().toInt(), expectedFrames);
            process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", file,
                "-map", "0:v:0", "-map", "0:a?", "-f", "null", "-"}, QDir(dir).filePath(name + "-decode.txt"));
            media::VideoReader reader;
            QVERIFY(bool(reader.open(path(file))));
            for (int i = 0; i < expectedFrames; ++i) {
                const auto frame = reader.next();
                QVERIFY(frame.status == media::VideoReadStatus::Frame && frame.frame);
                const auto image = render::renderCpuFrame(*frame.frame, 640, 360);
                QCOMPARE(number(image), fractional ? 149 + i : 31);
            }
            QVERIFY(reader.next().status == media::VideoReadStatus::EndOfStream);
            qInfo() << "R24 HEVC" << name << "frames" << expectedFrames << "end us" << result.endTime.wholeUs
                    << "fraction" << result.endTime.fraction.numerator() << "/" << result.endTime.fraction.denominator();
            if (fractional) QVERIFY(result.endTime.fraction.numerator() != 0);
        }
        qInfo().noquote() << "R24 short endings evidence:" << dir;
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

void HevcExportTest::windowWorkflow()
{
    QStandardPaths::setTestModeEnabled(true);
    try {
        const auto dir = tempDir();
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 10000));
        auto *editor = window->findChild<app::EditorController *>();
        auto *exporter = window->findChild<app::ExportController *>(QStringLiteral("exportController"));
        QVERIFY(editor && exporter);
        cache::CacheStore::Options cache;
        cache.directory = QDir(dir).filePath("cache");
        cache.limitBytes = 500000000;
        editor->timelineMedia()->configureDiskCache(cache, false);
        editor->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
        QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
        QCOMPARE(editor->sourceModel()->rowCount(), 1);
        const auto id = editor->sourceModel()->data(editor->sourceModel()->index(0, 0), app::SourceModel::SourceIdRole).toString();
        QVERIFY(editor->appendSource(id));
        for (const auto &clip : editor->project().clips) {
            if (clip.track == core::TrackKind::Video) { QVERIFY(editor->selectClip(QString::fromStdString(clip.id))); break; }
        }
        editor->showFilm();
        QVERIFY(editor->requestPreview(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
            && editor->frameGeneration() == editor->requestGeneration(), 30000);
        auto *selector = window->findChild<QQuickItem *>(QStringLiteral("exportCodecSelector"));
        auto *encoder = window->findChild<QQuickItem *>(QStringLiteral("exportEncoderSelector"));
        auto *captions = window->findChild<QQuickItem *>(QStringLiteral("exportCaptionModeSelector"));
        QVERIFY(selector && encoder && captions);
        QVERIFY(selector->isVisible() && selector->isEnabled());
        const auto bounds = [](QQuickItem *item) { return item->mapRectToScene(item->boundingRect()); };
        const QRectF screen(QPointF(0, 0), QSizeF(window->size()));
        QVERIFY(screen.contains(bounds(selector)) && screen.contains(bounds(encoder)) && screen.contains(bounds(captions)));
        QVERIFY(!bounds(selector).intersects(bounds(encoder)) && !bounds(selector).intersects(bounds(captions)));
        QCOMPARE(exporter->codecChoice(), app::ExportController::H264);
        const auto center = selector->mapToScene(QPointF(selector->width() / 2, selector->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
        QTest::keyClick(window, Qt::Key_Home);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(exporter->codecChoice(), app::ExportController::Hevc, 5000);
        exporter->setEncoderChoice(app::ExportController::Cpu);
        const auto screenshot = QDir(dir).filePath(QStringLiteral("R24-codec-%1.png")
            .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
        QVERIFY(window->grabWindow().save(screenshot));
        qInfo().noquote() << "R24 UI screenshot:" << screenshot;
        const auto output = QDir(dir).filePath("ui-hevc.mp4");
        QVERIFY(exporter->start(editor, QUrl::fromLocalFile(output)));
        QTRY_VERIFY_WITH_TIMEOUT(exporter->busy(), 10000);
        QVERIFY(!selector->isEnabled());
        exporter->setCodecChoice(app::ExportController::H264);
        QCOMPARE(exporter->codecChoice(), app::ExportController::Hevc);
        QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy(), 300000);
        QCOMPARE(exporter->state(), app::ExportController::Succeeded);
        QCOMPARE(exporter->progress(), 100);
        QCOMPARE(exporter->videoEncoderName(), QStringLiteral("libx265"));
        QCOMPARE(exporter->codecChoice(), app::ExportController::Hevc);
        const auto inspection = QDir(dir).filePath("ui-inspection"); QVERIFY(QDir().mkpath(inspection));
        inspectHevc(output, inspection, 150, 640, 360, 5);
        QVERIFY(editor->requestPreview(0));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
            && editor->frameGeneration() == editor->requestGeneration(), 30000);
        QTest::qWait(500);
    } catch (const std::exception &e) { QFAIL(e.what()); }
}

QTEST_MAIN(HevcExportTest)
#include "tst_hevc_export.moc"
