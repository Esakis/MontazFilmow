#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "app/SourceModel.h"
#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "preview/AudioOutput.h"
#include "ScrollIntoView.h"
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>
extern "C" {
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
}

using namespace montaz;
constexpr int sampleRate = 48000;

class DuckingTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void dynamicsAndIsolation();
    void blocksAndSeeks();
    void editingAndPersistence();
    void exportAndDecode();
    void previewPlayback();
    void windowWorkflow();
private:
    QString dir_, music_, voice_, video_;
};

static QString sourceId(app::EditorController &editor, int row)
{
    return editor.sourceModel()->data(editor.sourceModel()->index(row, 0), app::SourceModel::SourceIdRole).toString();
}

static QString clipId(const core::Project &project, core::TrackKind track)
{
    const auto it = std::find_if(project.clips.begin(), project.clips.end(), [&](const auto &clip) { return clip.track == track; });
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

static bool writeWave(const QString &path, const std::vector<float> &samples)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || samples.size() % 2) return false;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    const auto bytes = quint32(samples.size() * sizeof(qint16));
    out.writeRawData("RIFF", 4);
    out << quint32(36 + bytes);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(2) << quint32(sampleRate)
        << quint32(sampleRate * 4) << quint16(4) << quint16(16);
    out.writeRawData("data", 4);
    out << bytes;
    for (const auto value : samples)
        out << qint16(std::lround(std::clamp(double(value), -1., 1.) * 32767));
    return out.status() == QDataStream::Ok;
}

static std::vector<float> renderPcm(const core::Project &project, int blockSize)
{
    audio::AudioMixer mixer(project);
    std::vector<float> output;
    for (qint64 pos = 0; pos < mixer.endSample();) {
        const auto count = std::size_t(std::min<qint64>(blockSize, mixer.endSample() - pos));
        auto block = mixer.read(pos, count);
        if (!block) {
            QTest::qFail(block.error.c_str(), __FILE__, __LINE__);
            return {};
        }
        output.insert(output.end(), block.samples.begin(), block.samples.end());
        pos += qint64(count);
    }
    return output;
}

static double amplitude(const std::vector<float> &samples, int channel, double seconds, double window, int frequency)
{
    const auto begin = int(std::lround(seconds * sampleRate));
    const auto count = int(std::lround(window * sampleRate));
    double sine = 0, cosine = 0;
    for (int i = begin; i < begin + count; ++i) {
        const auto phase = 2 * std::numbers::pi * frequency * i / sampleRate;
        sine += samples[2 * i + channel] * std::sin(phase);
        cosine += samples[2 * i + channel] * std::cos(phase);
    }
    return 2 * std::hypot(sine, cosine) / count;
}

static double dbRatio(double actual, double reference)
{
    return 20 * std::log10(std::max(actual, 1e-12) / std::max(reference, 1e-12));
}

void DuckingTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(DUCKING_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    const int frames = 8 * sampleRate;
    std::vector<float> music(size_t(frames) * 2), voice(size_t(frames) * 2), original(size_t(frames) * 2);
    QRandomGenerator leftNoise(0x2211aa01u), rightNoise(0x2211bb02u);
    for (int i = 0; i < frames; ++i) {
        const double t = double(i) / sampleRate;
        const float musicSignal = float(.18 * std::sin(2 * std::numbers::pi * 220 * t));
        const float originalSignal = float(.08 * std::sin(2 * std::numbers::pi * 880 * t));
        const bool voiceOn = (t >= 1.0 && t < 2.2) || (t >= 2.4 && t < 3.4) || (t >= 5.0 && t < 6.0);
        const float speech = voiceOn ? float(.3 * std::sin(2 * std::numbers::pi * 660 * t)) : 0.f;
        const double noise = (t >= .4 && t < .9) ? .001 : (t >= 5.0 && t < 6.0) ? .04 : 0.;
        music[2 * i] = musicSignal; music[2 * i + 1] = musicSignal;
        original[2 * i] = originalSignal; original[2 * i + 1] = originalSignal;
        voice[2 * i] = speech + float((leftNoise.generateDouble() * 2 - 1) * noise);
        voice[2 * i + 1] = -speech + float((rightNoise.generateDouble() * 2 - 1) * noise);
    }
    music_ = QDir(dir_).filePath("music.wav");
    voice_ = QDir(dir_).filePath("voice.wav");
    const auto originalPath = QDir(dir_).filePath("original.wav");
    QVERIFY(writeWave(music_, music));
    QVERIFY(writeWave(voice_, voice));
    QVERIFY(writeWave(originalPath, original));
    const auto raw = QDir(dir_).filePath("color.mp4");
    video_ = QDir(dir_).filePath("paired.mov");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "color=c=blue:s=320x180:r=30:d=8",
                        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", raw}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-i", originalPath,
                        "-c:v", "copy", "-c:a", "pcm_s16le", video_}));
}

static void setup(app::EditorController &editor, const QString &video, const QString &music, const QString &voice)
{
    editor.importUrls({QUrl::fromLocalFile(video), QUrl::fromLocalFile(music), QUrl::fromLocalFile(voice)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 3);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.addAudioSource(sourceId(editor, 1), int(app::ClipModel::Music), 0));
    QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Voice), 0));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
}

void DuckingTest::dynamicsAndIsolation()
{
    app::EditorController editor;
    setup(editor, video_, music_, voice_);
    if (QTest::currentTestFailed()) return;
    const auto music = clipId(editor.project(), core::TrackKind::Music);
    const auto voice = clipId(editor.project(), core::TrackKind::Voice);
    const auto baselineProject = editor.project();
    const auto baseline = renderPcm(baselineProject, 4096);
    QCOMPARE(baseline.size(), size_t(8 * sampleRate * 2));
    QVERIFY(editor.setMusicDucking(music, 18., 100, 500));
    QVERIFY(editor.setMusicDucking(music, 0., 100, 500));
    const auto zero = renderPcm(editor.project(), 257);
    QVERIFY2(zero == baseline, "0 dB musi zachować identyczne PCM");
    QVERIFY(editor.setMusicDucking(music, 18., 100, 500));
    const auto ducked = renderPcm(editor.project(), 4096);
    QCOMPARE(ducked.size(), baseline.size());
    for (int channel = 0; channel < 2; ++channel) {
        const auto ref = amplitude(baseline, channel, .60, .05, 220);
        const auto noise = amplitude(ducked, channel, .60, .05, 220);
        const auto attackStart = amplitude(ducked, channel, 1.00, .05, 220);
        const auto active = amplitude(ducked, channel, 1.65, .05, 220);
        const auto shortGap = amplitude(ducked, channel, 2.25, .05, 220);
        const auto recovered = amplitude(ducked, channel, 4.10, .05, 220);
        const auto noisyVoice = amplitude(ducked, channel, 5.55, .05, 220);
        qInfo() << "R22 channel" << channel << "music baseline" << ref
                << "noise dB" << dbRatio(noise, ref) << "attack start dB" << dbRatio(attackStart, ref)
                << "active dB" << dbRatio(active, ref) << "word gap dB" << dbRatio(shortGap, ref)
                << "recovered dB" << dbRatio(recovered, ref) << "noisy voice dB" << dbRatio(noisyVoice, ref);
        QVERIFY(std::abs(dbRatio(noise, ref)) < 1.);
        QVERIFY(dbRatio(active, ref) < -10.);
        QVERIFY(attackStart > active);
        QVERIFY(dbRatio(shortGap, ref) < -2.);
        QVERIFY(std::abs(dbRatio(recovered, ref)) < 1.);
        QVERIFY(dbRatio(noisyVoice, ref) < -10.);
        const auto originalBefore = amplitude(baseline, channel, 1.65, .05, 880);
        const auto originalAfter = amplitude(ducked, channel, 1.65, .05, 880);
        QVERIFY(std::abs(dbRatio(originalAfter, originalBefore)) < .2);
        const auto voiceBefore = amplitude(baseline, channel, 1.65, .05, 660);
        const auto voiceAfter = amplitude(ducked, channel, 1.65, .05, 660);
        QVERIFY(std::abs(dbRatio(voiceAfter, voiceBefore)) < .2);
        double maximumStep = 0;
        double previous = amplitude(ducked, channel, .9, .05, 220);
        for (int ms = 910; ms <= 1500; ms += 10) {
            const auto next = amplitude(ducked, channel, ms / 1000., .05, 220);
            maximumStep = std::max(maximumStep, std::abs(next - previous));
            previous = next;
        }
        qInfo() << "R22 channel" << channel << "attack max 10ms amplitude step" << maximumStep;
        QVERIFY(maximumStep < .05);
    }
    QVERIFY(editor.setNoiseReduction(voice, 1.));
    const auto nrProject = editor.project();
    const auto nr = renderPcm(nrProject, 4096);
    for (int channel = 0; channel < 2; ++channel) {
        const auto ref = amplitude(baseline, channel, .60, .05, 220);
        const auto speech = amplitude(nr, channel, 5.55, .05, 220);
        QVERIFY(dbRatio(speech, ref) < -10.);
    }
    QVERIFY(editor.setClipAudioParameters(voice, 0., 4000000, 0));
    const auto fadeProject = editor.project();
    const auto fadedDucked = renderPcm(fadeProject, 4096);
    auto fadeNoDucking = fadeProject;
    for (auto &clip : fadeNoDucking.clips)
        if (clip.track == core::TrackKind::Music) clip.audio.duckingDb = 0.;
    const auto fadedReference = renderPcm(fadeNoDucking, 4096);
    for (int channel = 0; channel < 2; ++channel) {
        const auto voiceFull = amplitude(baseline, channel, 1.65, .05, 660);
        const auto voiceFaded = amplitude(fadedReference, channel, 1.65, .05, 660);
        const auto voiceAfter = amplitude(fadedDucked, channel, 1.65, .05, 660);
        const auto musicBefore = amplitude(fadedReference, channel, 1.65, .05, 220);
        const auto musicAfter = amplitude(fadedDucked, channel, 1.65, .05, 220);
        qInfo() << "R22 faded Voice amplitude" << voiceFull << "->" << voiceFaded
                << "music attenuation dB" << dbRatio(musicAfter, musicBefore);
        QVERIFY(voiceFaded < voiceFull * .6);
        QVERIFY(std::abs(dbRatio(voiceAfter, voiceFaded)) < .2);
        QVERIFY(dbRatio(musicAfter, musicBefore) < -5.);
    }
    QVERIFY(editor.setClipAudioParameters(voice, -60., 0, 0));
    const auto quietVoice = renderPcm(editor.project(), 4096);
    for (int channel = 0; channel < 2; ++channel) {
        const auto ref = amplitude(baseline, channel, 1.65, .05, 220);
        const auto actual = amplitude(quietVoice, channel, 1.65, .05, 220);
        qInfo() << "R22 voice gain -60 dB music attenuation" << dbRatio(actual, ref);
        QVERIFY(std::abs(dbRatio(actual, ref)) < 1.);
    }
    QVERIFY(editor.setTrackMuted(int(app::ClipModel::Voice), true));
    const auto mutedProject = editor.project();
    const auto muted = renderPcm(mutedProject, 4096);
    auto mutedZero = mutedProject;
    for (auto &clip : mutedZero.clips)
        if (clip.track == core::TrackKind::Music) clip.audio.duckingDb = 0.;
    const auto mutedReference = renderPcm(mutedZero, 4096);
    QVERIFY2(muted == mutedReference, "Wyciszony lektor i sam Original nie mogą sterować muzyką");
}

void DuckingTest::blocksAndSeeks()
{
    app::EditorController editor;
    setup(editor, video_, music_, voice_);
    if (QTest::currentTestFailed()) return;
    const auto id = clipId(editor.project(), core::TrackKind::Music);
    QVERIFY(editor.setMusicDucking(id, 18., 100, 500));
    const auto project = editor.project();
    const auto reference = renderPcm(project, 4096);
    const auto tiny = renderPcm(project, 257);
    QCOMPARE(tiny.size(), reference.size());
    double maximum = 0;
    for (std::size_t i = 0; i < reference.size(); ++i)
        maximum = std::max(maximum, double(std::abs(reference[i] - tiny[i])));
    qInfo() << "R22 chunk 257 vs 4096 max PCM difference" << maximum;
    QVERIFY(maximum <= 1e-6);
    audio::AudioMixer mixer(project);
    for (const qint64 start : {qint64(2 * sampleRate), qint64(sampleRate / 2), qint64(3 * sampleRate),
                               qint64(sampleRate), qint64(5 * sampleRate), qint64(2 * sampleRate)}) {
        const auto block = mixer.read(start, 4096);
        QVERIFY2(bool(block), block.error.c_str());
        for (std::size_t i = 0; i < block.samples.size(); ++i)
            QVERIFY(std::abs(block.samples[i] - reference[size_t(start) * 2 + i]) <= 1e-6);
        std::vector<float> metered(4096 * 2);
        std::vector<audio::StereoPeak> peaks(4096);
        const auto read = mixer.readIntoMetered(start, metered, peaks);
        QVERIFY2(bool(read), read.error.c_str());
        for (std::size_t i = 0; i < metered.size(); ++i)
            QVERIFY(std::abs(metered[i] - reference[size_t(start) * 2 + i]) <= 1e-6);
    }
    QVERIFY(editor.setMusicDucking(id, 30., 5, 50));
    const auto fast = renderPcm(editor.project(), 4096);
    QVERIFY(editor.setMusicDucking(id, 30., 500, 2000));
    const auto slow = renderPcm(editor.project(), 4096);
    audio::AudioMixer slowMixer(editor.project());
    for (const qint64 start : {qint64(5 * sampleRate), qint64(sampleRate / 2), qint64(6 * sampleRate),
                               qint64(sampleRate), qint64(5 * sampleRate)}) {
        const auto block = slowMixer.read(start, 739);
        QVERIFY2(bool(block), block.error.c_str());
        for (std::size_t i = 0; i < block.samples.size(); ++i)
            QVERIFY(std::abs(block.samples[i] - slow[size_t(start) * 2 + i]) <= 1e-6);
    }
    const auto slowIrregular = renderPcm(editor.project(), 739);
    QCOMPARE(slowIrregular.size(), slow.size());
    for (std::size_t i = 0; i < slow.size(); ++i)
        QVERIFY(std::abs(slowIrregular[i] - slow[i]) <= 1e-6);
    audio::AudioMixer varyingMixer(editor.project());
    const std::array<int, 7> sizes{1, 257, 4096, 739, 23, 2048, 511};
    qint64 position = 0;
    std::size_t chunkIndex = 0;
    while (position < varyingMixer.endSample()) {
        const auto count = std::size_t(std::min<qint64>(sizes[chunkIndex++ % sizes.size()], varyingMixer.endSample() - position));
        const auto block = varyingMixer.read(position, count);
        QVERIFY2(bool(block), block.error.c_str());
        for (std::size_t i = 0; i < block.samples.size(); ++i)
            QVERIFY(std::abs(block.samples[i] - slow[size_t(position) * 2 + i]) <= 1e-6);
        position += qint64(count);
    }
    qInfo() << "R22 varying PCM blocks compared" << chunkIndex;
    for (int channel = 0; channel < 2; ++channel) {
        const auto fastAttack = amplitude(fast, channel, 1.08, .05, 220);
        const auto slowAttack = amplitude(slow, channel, 1.08, .05, 220);
        const auto fastRelease = amplitude(fast, channel, 3.65, .05, 220);
        const auto slowRelease = amplitude(slow, channel, 3.65, .05, 220);
        qInfo() << "R22" << channel << "fast/slow attack" << fastAttack << slowAttack
                << "fast/slow release" << fastRelease << slowRelease;
        QVERIFY(fastAttack < slowAttack * .8);
        QVERIFY(fastRelease > slowRelease * 1.1);
    }
}

void DuckingTest::editingAndPersistence()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    setup(editor, video_, music_, voice_);
    if (QTest::currentTestFailed()) return;
    const auto music = clipId(editor.project(), core::TrackKind::Music);
    const auto voice = clipId(editor.project(), core::TrackKind::Voice);
    const auto video = clipId(editor.project(), core::TrackKind::Video);
    const auto original = editor.project();
    QVERIFY(!editor.setMusicDucking(music, -0.1, 100, 500));
    QVERIFY(!editor.setMusicDucking(music, 30.1, 100, 500));
    QVERIFY(!editor.setMusicDucking(music, std::numeric_limits<double>::quiet_NaN(), 100, 500));
    QVERIFY(!editor.setMusicDucking(music, 10., 4, 500));
    QVERIFY(!editor.setMusicDucking(music, 10., 501, 500));
    QVERIFY(!editor.setMusicDucking(music, 10., 100, 49));
    QVERIFY(!editor.setMusicDucking(music, 10., 100, 2001));
    QVERIFY(!editor.setMusicDucking(voice, 10., 100, 500));
    QVERIFY(!editor.setMusicDucking(video, 10., 100, 500));
    QVERIFY(editor.project() == original);
    const auto legacyPath = QDir(dir_).filePath("legacy-defaults.montaz");
    document.saveFile(QUrl::fromLocalFile(legacyPath));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QFile legacy(legacyPath);
    QVERIFY(legacy.open(QIODevice::ReadOnly));
    const auto legacyData = legacy.readAll();
    QVERIFY(!legacyData.contains("duckingDb"));
    QVERIFY(!legacyData.contains("duckingAttackMs"));
    QVERIFY(!legacyData.contains("duckingReleaseMs"));
    app::EditorController legacyEditor;
    app::DocumentController legacyDocument;
    legacyDocument.setEditor(&legacyEditor);
    legacyDocument.openFile(QUrl::fromLocalFile(legacyPath));
    QTRY_VERIFY_WITH_TIMEOUT(!legacyDocument.busy() && legacyEditor.project() == original, 30000);
    QVERIFY(editor.setMusicDucking(music, 18., 100, 500));
    QVERIFY(editor.selectClip(music));
    QCOMPARE(editor.selectedAudioClip().value("duckingDb").toDouble(), 18.);
    QCOMPARE(editor.selectedAudioClip().value("duckingAttackMs").toInt(), 100);
    QCOMPARE(editor.selectedAudioClip().value("duckingReleaseMs").toInt(), 500);
    const auto changed = editor.project();
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == original);
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == changed);
    const auto path = QDir(dir_).filePath("ducking.montaz");
    document.saveFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY(QFile::exists(path));
    app::EditorController reopened;
    app::DocumentController reopenedDocument;
    reopenedDocument.setEditor(&reopened);
    reopenedDocument.openFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopened.project() == changed, 30000);
    QCOMPARE(renderPcm(reopened.project(), 257), renderPcm(changed, 4096));
}

void DuckingTest::exportAndDecode()
{
    app::EditorController editor;
    setup(editor, video_, music_, voice_);
    if (QTest::currentTestFailed()) return;
    const auto music = clipId(editor.project(), core::TrackKind::Music);
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::FullRender;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto render = [&](const core::Project &project, const QString &name) {
        const auto output = QDir(dir_).filePath(name);
        const auto result = exporting::RenderJob(project, settings).run(std::filesystem::path(output.toStdWString()),
            [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, project.profile, r); });
        qInfo() << "R22 export" << output << "frames" << result.videoFrames << "audio copied" << result.audioCopiedPackets;
        return result;
    };
    const auto baseline = render(editor.project(), "baseline.mp4");
    QVERIFY(editor.setMusicDucking(music, 18., 100, 500));
    const auto processed = render(editor.project(), "ducked.mp4");
    QCOMPARE(baseline.videoFrames, qint64(240));
    QCOMPARE(processed.videoFrames, qint64(240));
    QCOMPARE(processed.audioCopiedPackets, std::uint64_t(0));
    const auto output = QDir(dir_).filePath("ducked.mp4");
    media::VideoReader video;
    QVERIFY(bool(video.open(std::filesystem::path(output.toStdWString()))));
    qint64 frames = 0;
    for (;;) {
        const auto frame = video.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        ++frames;
    }
    QCOMPARE(frames, qint64(240));
    audio::AudioReader before, after;
    QVERIFY(bool(before.open(std::filesystem::path(QDir(dir_).filePath("baseline.mp4").toStdWString()))));
    QVERIFY(bool(after.open(std::filesystem::path(output.toStdWString()))));
    const auto ref = before.read(0, 8 * sampleRate);
    const auto actual = after.read(0, 8 * sampleRate);
    QVERIFY(bool(ref));
    QVERIFY(bool(actual));
    for (int channel = 0; channel < 2; ++channel) {
        const auto silence = dbRatio(amplitude(actual.samples, channel, .6, .05, 220), amplitude(ref.samples, channel, .6, .05, 220));
        const auto speech = dbRatio(amplitude(actual.samples, channel, 1.65, .05, 220), amplitude(ref.samples, channel, 1.65, .05, 220));
        const auto original = dbRatio(amplitude(actual.samples, channel, 1.65, .05, 880), amplitude(ref.samples, channel, 1.65, .05, 880));
        qInfo() << "R22 AAC channel" << channel << "silence/speech/original dB" << silence << speech << original;
        QVERIFY(std::abs(silence) < 1.5);
        QVERIFY(speech < -8.);
        QVERIFY(std::abs(original) < 1.5);
    }
    const auto timeline = audio::AudioReader::inspectTimeline(std::filesystem::path(output.toStdWString()), 1);
    QVERIFY2(bool(timeline), timeline.error.c_str());
    QVERIFY(std::abs((timeline.endSample - timeline.firstSample) - 8 * sampleRate) <= 2048);
    QVERIFY(runProcess({"-v", "error", "-xerror", "-i", output, "-map", "0:a:0", "-f", "null", "-"}));
}

void DuckingTest::previewPlayback()
{
    app::EditorController editor;
    setup(editor, video_, music_, voice_);
    if (QTest::currentTestFailed()) return;
    const auto id = clipId(editor.project(), core::TrackKind::Music);
    QVERIFY(editor.setMusicDucking(id, 18., 100, 500));
    const auto project = std::make_shared<const core::Project>(editor.project());
    audio::AudioMixer reference(*project);
    const auto expectedAudio = reference.read(2 * sampleRate, sampleRate / 5);
    QVERIFY2(bool(expectedAudio), expectedAudio.error.c_str());
    preview::AudioOutput output;
    output.startRange(project, editor.documentRevision(), {2000000, {}}, {2200000, {}});
    QElapsedTimer timer;
    timer.start();
    preview::AudioOutputDiagnostics diagnostics;
    bool finished = false;
    while (timer.elapsed() < 15000) {
        diagnostics = output.diagnostics();
        if (diagnostics.state == preview::AudioOutputState::NoDevice &&
            qEnvironmentVariableIntValue("MONTAZ_CTEST_ALLOW_NO_AUDIO") == 1)
            QSKIP("Brak urządzenia audio do próby podglądu");
        if (diagnostics.state == preview::AudioOutputState::Finished) { finished = true; break; }
        QVERIFY2(diagnostics.state != preview::AudioOutputState::DeviceLost &&
                 diagnostics.state != preview::AudioOutputState::OutputError &&
                 diagnostics.state != preview::AudioOutputState::DecodeError &&
                 diagnostics.state != preview::AudioOutputState::NoDevice, qPrintable(diagnostics.notice));
        QTest::qWait(5);
    }
    QVERIFY2(finished, "Brak zakończenia odsłuchu podglądu");
    const auto format = diagnostics.deviceFormat;
    QVERIFY(format.isValid());
    QCOMPARE(format.channelCount(), 2);
    const int frameBytes = format.bytesPerFrame();
    QVERIFY(frameBytes > 0 && diagnostics.lastAcceptedPcm.size() % frameBytes == 0);
    const qint64 lastFrames = diagnostics.lastAcceptedPcm.size() / frameBytes;
    QVERIFY(lastFrames > 0);
    std::vector<float> padded = expectedAudio.samples;
    padded.resize(padded.size() + 2048, 0.f);
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    SwrContext *raw = nullptr;
    const auto setup = swr_alloc_set_opts2(&raw, &stereo, AV_SAMPLE_FMT_FLT, format.sampleRate(),
                                            &stereo, AV_SAMPLE_FMT_FLT, sampleRate, 0, nullptr);
    QVERIFY(setup >= 0 && raw);
    std::unique_ptr<SwrContext, void (*)(SwrContext *)> converter(raw, [](SwrContext *p) { swr_free(&p); });
    QVERIFY(swr_init(converter.get()) >= 0);
    const int capacity = int((sampleRate / 5 + 1024) * qint64(format.sampleRate()) / sampleRate + 1024);
    std::vector<float> converted(std::size_t(capacity) * 2);
    auto *out = reinterpret_cast<std::uint8_t *>(converted.data());
    const auto *in = reinterpret_cast<const std::uint8_t *>(padded.data());
    const int produced = swr_convert(converter.get(), &out, capacity, &in, sampleRate / 5 + 1024);
    QVERIFY(produced >= diagnostics.lastAcceptedFirstDeviceFrame + lastFrames);
    double maximum = 0;
    for (qint64 i = 0; i < lastFrames; ++i)
        for (int channel = 0; channel < 2; ++channel) {
            const auto actual = format.normalizedSampleValue(diagnostics.lastAcceptedPcm.constData() + i * frameBytes + channel * format.bytesPerSample());
            const auto expected = converted[size_t(diagnostics.lastAcceptedFirstDeviceFrame + i) * 2 + channel];
            maximum = std::max(maximum, double(std::abs(actual - expected)));
        }
    qInfo() << "R22 preview accepted PCM max difference" << maximum << "rate" << format.sampleRate()
            << "frames" << lastFrames;
    QVERIFY(maximum < .0002);
}

static QQuickItem *visibleItem(QQuickItem *root, const QString &name)
{
    if (root->objectName() == name && root->isVisible()) return root;
    for (auto *child : root->childItems())
        if (auto *result = visibleItem(child, name)) return result;
    return nullptr;
}

void DuckingTest::windowWorkflow()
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
    setup(*editor, video_, music_, voice_);
    if (QTest::currentTestFailed()) return;
    const auto video = clipId(editor->project(), core::TrackKind::Video);
    const auto voice = clipId(editor->project(), core::TrackKind::Voice);
    const auto music = clipId(editor->project(), core::TrackKind::Music);
    auto item = [&](const QString &name) { return visibleItem(window->contentItem(), name); };
    auto click = [&](const QString &name) {
        QQuickItem *control = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((control = item(name)) && control->isEnabled(), 5000);
        if (testui::scrollViewport(control)) QVERIFY(testui::scrollIntoView(window, control));
        const auto center = control->mapToScene(QPointF(control->width() / 2, control->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(), window->size()).contains(center));
        QTest::mouseMove(window, center);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
    };
    QVERIFY(editor->selectClip(video));
    editor->showFilm();
    QVERIFY(editor->requestPreview(2000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    click(QStringLiteral("audioInspectorButton"));
    QVERIFY(!item(QStringLiteral("duckingAmount")));
    QVERIFY(editor->selectClip(voice));
    QVERIFY(!item(QStringLiteral("duckingAmount")));
    QVERIFY(editor->selectClip(music));
    const auto before = editor->project();
    click(QStringLiteral("audioInspectorButton"));
    auto *timeline = item(QStringLiteral("timeline"));
    QVERIFY(timeline);
    if (!window->isActive()) window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    timeline->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(timeline->hasActiveFocus(), 5000);
    const auto duckState = [&](const char *when) {
        const auto *focus = window->activeFocusItem();
        qInfo() << "R30 ducking shortcut" << when << "windowActive" << window->isActive()
                << "applicationState" << QGuiApplication::applicationState()
                << "focus" << (focus ? focus->objectName() : QStringLiteral("<none>"))
                << "timelineShortcutsEnabled" << window->property("timelineShortcutsEnabled")
                << "shortcutOverlayOpen" << window->property("shortcutOverlayOpen")
                << "editingText" << window->property("editingText")
                << "audioInspectorVisible" << window->property("audioInspectorVisible")
                << "keyboardModifiers" << QGuiApplication::keyboardModifiers();
    };
    duckState("before");
    const auto diagnosticShot = QDir(dir_).filePath(QStringLiteral("R30-duck-before-%1.png")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    QVERIFY(window->grabWindow().save(diagnosticShot));
    qInfo().noquote() << "R30 ducking diagnostic screenshot:" << diagnosticShot;
    QVERIFY(window->isActive());
    QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier);
    duckState("after");
    QQuickItem *amount = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((amount = item(QStringLiteral("duckingAmount"))) && amount->hasActiveFocus(), 5000);
    auto enter = [&](const QString &name, const QString &text) {
        click(name);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (const auto digit : text)
            QTest::keyClick(window, Qt::Key(Qt::Key_0 + digit.digitValue()));
    };
    enter(QStringLiteral("duckingAmount"), QStringLiteral("18"));
    enter(QStringLiteral("duckingAttack"), QStringLiteral("100"));
    enter(QStringLiteral("duckingRelease"), QStringLiteral("500"));
    const auto screenshot = QDir(dir_).filePath(QStringLiteral("R22-ducking-%1.png")
                                                   .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(screenshot));
    qInfo().noquote() << "R22 screenshot" << screenshot;
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedAudioClip().value("duckingDb").toDouble(), 18., 5000);
    QCOMPARE(editor->selectedAudioClip().value("duckingAttackMs").toInt(), 100);
    QCOMPARE(editor->selectedAudioClip().value("duckingReleaseMs").toInt(), 500);
    const auto applied = editor->project();
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
    QVERIFY(editor->redo());
    QVERIFY(editor->project() == applied);
    enter(QStringLiteral("duckingAmount"), QStringLiteral("25"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE_WITH_TIMEOUT(amount->property("text").toString(), QStringLiteral("18"), 5000);
    QVERIFY(editor->project() == applied);
    click(QStringLiteral("duckingClear"));
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedAudioClip().value("duckingDb").toDouble(), 0., 5000);
    QVERIFY(editor->requestPreview(2000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    QVERIFY(!editor->previewImage().isNull());
    QTest::qWait(500);
}

QTEST_MAIN(DuckingTest)
#include "tst_ducking.moc"

