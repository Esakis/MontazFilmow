#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Append.h"
#include "export/RenderJob.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <vector>

#include "ExportTestSupport.h"

using namespace montaz;
namespace {
namespace fs = std::filesystem;
QString exportCase(const core::Project& p, const QString& dir, const QString& name, int frames, int samples,
                   int firstNumber = 0, bool colours = false, bool silence = false)
{
    audio::AudioMixer mixer(p);
    need(mixer.endSample() == samples, QStringLiteral("Błędna liczba próbek na osi miksera"));
    qint64 mixed = 0;
    while (mixed < samples) {
        const auto count = static_cast<std::size_t>(std::min<qint64>(1024, samples - mixed));
        const auto block = mixer.read(mixed, count);
        need(bool(block) && block.samples.size() == count * 2, QStringLiteral("Mikser nie podał pełnego bloku"));
        mixed += static_cast<qint64>(count);
    }
    const QString target = dir + '/' + name + ".mp4";
    bool verified = false;
    exporting::RenderJob job(p);
    const auto result = job.run(path(target), [&](const fs::path& partial, const exporting::RenderResult& r) {
        need(r.videoFrames == frames && r.audioSamples == samples, QStringLiteral("Błędne liczniki weryfikatora"));
        need(r.endTime == core::projectEndTime(p), QStringLiteral("Utracono dokładny czas projektu"));
        inspect(partial, frames, samples, firstNumber, colours, silence, nullptr, int(p.profile.fpsNum), int(p.profile.fpsDen));
        verified = true; return true;
    });
    need(verified && result.videoFrames == frames && result.audioSamples == samples && QFileInfo::exists(target), QStringLiteral("Niepowodzenie eksportu/commit"));
    QByteArray report;
    inspect(path(target), frames, samples, firstNumber, colours, silence, &report, int(p.profile.fpsNum), int(p.profile.fpsDen));
    report += QByteArray("mikser,ramki,") + QByteArray::number(mixed) + "\nkoniec_us," + QByteArray::number(result.endTime.wholeUs)
        + ",ulamek," + QByteArray::number(result.endTime.fraction.numerator()) + '/' + QByteArray::number(result.endTime.fraction.denominator()) + '\n';
    save(dir + '/' + name + "-odczyt.csv", report);
    independent(target, dir + '/' + name, frames, samples);
    qInfo().noquote() << "Eksport:" << target << "obrazy:" << frames << "próbki:" << samples << "koniec µs:" << result.endTime.wholeUs;
    return target;
}
}

class ExportAvTest : public QObject {
    Q_OBJECT
private slots:
    void acceptance() { try {
        const QString dir = QDir(QString::fromUtf8(EXPORT_AV_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir));
        qInfo().noquote() << "Dowody:" << dir;
        auto ab = append(append(core::Project{}, source(fixture("A.mp4"))), source(fixture("B.mp4")));
        exportCase(ab, dir, "ab", 300, 480000, 0, true);
        exportCase(rangeProject(30, 30), dir, "io-31-31", 1, 1600, 31);
        exportCase(rangeProject(30, 89), dir, "io-31-90", 60, 96000, 31);
        exportCase(append(core::Project{}, source(fixture("silent.mp4"))), dir, "silent", 150, 240000, 0, false, true);
        const auto shortFile = exportCase(rangeProject(148, 149), dir, "io-149-150", 2, 3200, 149);
        const auto shortSource = source(shortFile);
        core::Project repeated;
        for (int i = 0; i < 3; ++i) repeated = append(repeated, shortSource);
        const auto end = core::projectEndTime(repeated);
        QCOMPARE(end.wholeUs, std::int64_t(200000));
        QCOMPARE(end.fraction.numerator(), std::uint32_t(0));
        exportCase(repeated, dir, "reimport-3x", 6, 9600, -1);

        auto gap = ab;
        for (auto& clip : gap.clips) if (clip.startUs >= 5000000) clip.startUs += 1000000;
        const auto gapFile = exportCase(gap, dir, "luka", 330, 528000);
        audio::AudioReader gapAudio;
        auto gapOpen = gapAudio.open(path(gapFile));
        QVERIFY2(bool(gapOpen), gapOpen.error.c_str());
        const auto gapBlock = gapAudio.read(5 * 48000 + 4096, 32000);
        QVERIFY2(bool(gapBlock), gapBlock.error.c_str());
        for (float v : gapBlock.samples) QVERIFY(std::abs(v) < 0.002f);
        media::VideoReader gapVideo;
        const auto gvOpen = gapVideo.open(path(gapFile));
        QVERIFY2(bool(gvOpen), gvOpen.error.c_str());
        const auto black = gapVideo.seekByIndex(165);
        QVERIFY(black.frame);
        const auto image = render::renderCpuFrame(*black.frame, 640, 360);
        const auto pixel = static_cast<std::size_t>(180 * image.stride + 320 * 4);
        QVERIFY(image.pixels[pixel] < 35 && image.pixels[pixel + 1] < 35 && image.pixels[pixel + 2] < 35);

        auto tail = ab;
        tail.clips.erase(std::remove_if(tail.clips.begin(), tail.clips.end(), [](const core::Clip& c) {
            return c.track == core::TrackKind::Video && c.startUs >= 5000000;
        }), tail.clips.end());
        for (auto& clip : tail.clips) if (clip.track == core::TrackKind::Original && clip.startUs >= 5000000) {
            clip.linkId.reset();
            clip.metadataSourceEnd.reset();
        }
        const auto tailFile = exportCase(tail, dir, "audio-za-obrazem", 300, 480000);
        audio::AudioReader tailAudio;
        const auto tailOpen = tailAudio.open(path(tailFile));
        QVERIFY2(bool(tailOpen), tailOpen.error.c_str());
        const auto tailBlock = tailAudio.read(6 * 48000, 24000);
        QVERIFY2(bool(tailBlock), tailBlock.error.c_str());
        for (int channel = 0; channel < 2; ++channel)
            QVERIFY(amplitude(tailBlock.samples, 0, 24000, channel, 880) > 0.02);
        media::VideoReader tailVideo;
        const auto tvOpen = tailVideo.open(path(tailFile)); QVERIFY2(bool(tvOpen), tvOpen.error.c_str());
        const auto audioOnly = tailVideo.seekByIndex(180); QVERIFY(audioOnly.frame);
        const auto tailImage = render::renderCpuFrame(*audioOnly.frame, 640, 360);
        const auto tailPixel = static_cast<std::size_t>(180 * tailImage.stride + 320 * 4);
        QVERIFY(tailImage.pixels[tailPixel] < 35 && tailImage.pixels[tailPixel + 1] < 35 && tailImage.pixels[tailPixel + 2] < 35);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void endpointBetweenSamples() { try {
        const QString dir = QDir(QString::fromUtf8(EXPORT_AV_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "Dowody granicy miedzy probkami:" << dir;
        auto p = append(core::Project{}, source(fixture("A.mp4")));
        for (auto& clip : p.clips) {
            clip.outUs = 1000010;
            clip.metadataSourceEnd.reset();
        }
        const auto end = core::projectEndTime(p);
        QCOMPARE(end.wholeUs, std::int64_t(1000010));
        QCOMPARE(end.fraction.numerator(), std::uint32_t(0));
        const auto target = exportCase(p, dir, "audio-end-1000010", 31, 48001);
        const auto imported = source(target);
        auto again = append(core::Project{}, imported);
        QCOMPARE(imported.fpsNum, std::int64_t(30)); QCOMPARE(imported.fpsDen, std::int64_t(1));
        QCOMPARE(again.profile.fpsNum, std::int64_t(30)); QCOMPARE(again.profile.fpsDen, std::int64_t(1));
        const auto reEnd = core::projectEndTime(again);
        qInfo() << "Reimport koniec:" << reEnd.wholeUs << "ulamek:" << reEnd.fraction.numerator()
                << "/" << reEnd.fraction.denominator();
        // Kontener zachowuje dokładną granicę projektu, a nie cały okres
        // ostatniej klatki; pełny import nie powinien jej wydłużyć.
        QCOMPARE(reEnd.wholeUs, std::int64_t(1000010));
        QCOMPARE(reEnd.fraction.numerator(), std::uint32_t(0));
        exportCase(again, dir, "audio-end-reimport", 31, 48001);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void endpointFractionalRate() { try {
        const QString dir = QDir(QString::fromUtf8(EXPORT_AV_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "Dowody granicy 30000/1001:" << dir;
        auto p = append(core::Project{}, source(fixture("A.mp4")));
        for (auto& clip : p.clips) { clip.outUs = 1000010; clip.metadataSourceEnd.reset(); }
        p.profile.fpsNum = 30000; p.profile.fpsDen = 1001;
        const auto target = exportCase(p, dir, "audio-end-2997", 30, 48001);
        const auto imported = source(target);
        QCOMPARE(imported.fpsNum, std::int64_t(30000)); QCOMPARE(imported.fpsDen, std::int64_t(1001));
        const auto again = append(core::Project{}, imported);
        QCOMPARE(again.profile.fpsNum, std::int64_t(30000)); QCOMPARE(again.profile.fpsDen, std::int64_t(1001));
        const auto end = core::projectEndTime(again);
        QCOMPARE(end.wholeUs, std::int64_t(1000010)); QCOMPARE(end.fraction.numerator(), std::uint32_t(0));
        exportCase(again, dir, "audio-end-2997-reimport", 30, 48001);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void originalSourceRates() { try {
        const QString dir = QDir(QString::fromUtf8(EXPORT_AV_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "Dowody fps zrodel:" << dir;
        for (const char* name : {"A.mp4", "t17-numbered-vfr.mp4"}) {
            const auto filename = fixture(name);
            const auto bytes = process(QString::fromUtf8(FFPROBE_PATH),
                {"-v", "error", "-select_streams", "v:0", "-show_streams", "-of", "json", filename},
                dir + "/" + QString::fromLatin1(name) + "-ffprobe.txt");
            const auto streams = QJsonDocument::fromJson(bytes).object().value("streams").toArray();
            QVERIFY(streams.size() == 1);
            const auto ratio = streams[0].toObject().value("avg_frame_rate").toString().split('/');
            QVERIFY(ratio.size() == 2 && ratio[0].toLongLong() > 0 && ratio[1].toLongLong() > 0);
            const auto probed = source(filename);
            qInfo() << name << "Probe fps:" << probed.fpsNum << "/" << probed.fpsDen << "ffprobe avg:" << ratio;
            QCOMPARE(probed.fpsNum * ratio[1].toLongLong(), probed.fpsDen * ratio[0].toLongLong());
        }
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void reimportBetweenSamples() { try {
        const QString dir = QDir(QString::fromUtf8(EXPORT_AV_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir)); qInfo().noquote() << "Dowody reimportu granicy:" << dir;
        auto p = append(core::Project{}, source(fixture("A.mp4")));
        for (auto& clip : p.clips) { clip.outUs = 1000010; clip.metadataSourceEnd.reset(); }
        const QString target = dir + "/przed-reimportem.mp4";
        exporting::RenderJob job(p);
        const auto created = job.run(path(target), [&](const fs::path& partial, const exporting::RenderResult& result) {
            need(result.videoFrames == 31 && result.audioSamples == 48001, QStringLiteral("Bledne liczniki pierwotnego eksportu"));
            inspect(partial, 31, 48001, 0, false, false, nullptr, 30, 1); return true;
        });
        QCOMPARE(created.videoFrames, std::int64_t(31));
        const auto imported = source(target);
        const auto again = append(core::Project{}, imported);
        const auto reEnd = core::projectEndTime(again);
        qInfo() << "Reimport koniec:" << reEnd.wholeUs << "ulamek:" << reEnd.fraction.numerator()
                << "/" << reEnd.fraction.denominator();
        QCOMPARE(reEnd.wholeUs, std::int64_t(1000010));
        QCOMPARE(reEnd.fraction.numerator(), std::uint32_t(0));
        exportCase(again, dir, "audio-end-reimport", 31, 48001);
    } catch (const std::exception& e) { QFAIL(e.what()); } }
    void failureCleansPartial() { try {
        const QString dir = QDir(QString::fromUtf8(EXPORT_AV_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(dir));
        qInfo().noquote() << "Dowody błędów:" << dir;
        exporting::RenderJob job(append(core::Project{}, source(fixture("A.mp4"))));
        bool threw = false, verified = false;
        try {
            static_cast<void>(job.run(path(dir + "/failure.mp4"), [&](const fs::path&, const exporting::RenderResult&) { verified = true; return true; }, {}, exporting::OutputOptions{100, false}));
        } catch (const std::exception&) { threw = true; }
        QVERIFY(threw); QVERIFY(!verified);
        QVERIFY(!QFileInfo::exists(dir + "/failure.mp4"));
        QVERIFY(QDir(dir).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty());
    } catch (const std::exception& e) { QFAIL(e.what()); } }
};
QTEST_GUILESS_MAIN(ExportAvTest)
#include "tst_export_av.moc"
