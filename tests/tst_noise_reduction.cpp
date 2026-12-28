#include "app/ClipModel.h"
#include "ScrollIntoView.h"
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
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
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
#include <numbers>
#include <limits>
#include <memory>
#include <vector>
extern "C" {
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
}

using namespace montaz;
constexpr int sampleRate = 48000;

class NoiseReductionTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void reductionMetrics();
    void blockSeekAndEdges();
    void editingAndPersistence();
    void exportAndDecode();
    void speechPaulina();
    void windowWorkflow();
    void previewPlayback();
private:
    QString dir_, wav_, video_, videoAac_, speechClean_, speechNoisy_;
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

static bool writeStereoWave(const QString &path, const std::vector<float> &samples)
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

struct Metrics {
    double amplitude = 0;
    double residual = 0;
    double snrDb = 0;
};

static Metrics toneMetrics(const std::vector<float> &samples, int channel, int begin, int end)
{
    double sine = 0, cosine = 0;
    const int count = end - begin;
    for (int i = begin; i < end; ++i) {
        const double phase = 2 * std::numbers::pi * 440. * i / sampleRate;
        sine += samples[2 * i + channel] * std::sin(phase);
        cosine += samples[2 * i + channel] * std::cos(phase);
    }
    sine *= 2. / count;
    cosine *= 2. / count;
    double error = 0;
    for (int i = begin; i < end; ++i) {
        const double phase = 2 * std::numbers::pi * 440. * i / sampleRate;
        const double difference = samples[2 * i + channel] - sine * std::sin(phase) - cosine * std::cos(phase);
        error += difference * difference;
    }
    const double amplitude = std::hypot(sine, cosine);
    const double residual = std::sqrt(error / count);
    return {amplitude, residual, 20 * std::log10((amplitude / std::sqrt(2.)) / std::max(residual, 1e-12))};
}

static double rms(const std::vector<float> &samples, int channel, int begin, int end)
{
    double sum = 0;
    for (int i = begin; i < end; ++i) sum += double(samples[2 * i + channel]) * samples[2 * i + channel];
    return std::sqrt(sum / (end - begin));
}

static double outOfBandPower(const std::vector<float> &samples, int channel, int begin, int end)
{
    double total = 0;
    for (int frequency = 1000; frequency <= 10000; frequency += 500) {
        double re = 0, im = 0;
        for (int i = begin; i < end; ++i) {
            const auto phase = 2 * std::numbers::pi * frequency * i / sampleRate;
            re += samples[2 * i + channel] * std::cos(phase);
            im += samples[2 * i + channel] * std::sin(phase);
        }
        total += (re * re + im * im) / double(end - begin) / double(end - begin);
    }
    return total;
}

static double toneBandPower(const std::vector<float> &samples, int channel, int begin, int end)
{
    double total = 0;
    for (int frequency = 400; frequency <= 480; frequency += 2) {
        double re = 0, im = 0;
        for (int i = begin; i < end; ++i) {
            const auto phase = 2 * std::numbers::pi * frequency * i / sampleRate;
            re += samples[2 * i + channel] * std::cos(phase);
            im += samples[2 * i + channel] * std::sin(phase);
        }
        total += (re * re + im * im) / double(end - begin) / double(end - begin);
    }
    return total;
}

static double stereoCorrelation(const std::vector<float> &samples, int begin, int end)
{
    double xy = 0, xx = 0, yy = 0;
    for (int i = begin; i < end; ++i) {
        const auto left = samples[2 * i], right = samples[2 * i + 1];
        xy += left * right; xx += left * left; yy += right * right;
    }
    return xy / std::sqrt(xx * yy);
}

static void checkRepeatedSeeks(const core::Project &project, const std::vector<float> &reference, const char *label)
{
    audio::AudioMixer mixer(project);
    double maximum = 0;
    for (const qint64 start : {qint64(2 * sampleRate), qint64(sampleRate), qint64(3 * sampleRate),
                               qint64(sampleRate), qint64(2 * sampleRate)}) {
        const auto block = mixer.read(start, 4096);
        QVERIFY2(bool(block), block.error.c_str());
        for (std::size_t i = 0; i < block.samples.size(); ++i)
            maximum = std::max(maximum, double(std::abs(block.samples[i] - reference[size_t(start) * 2 + i])));
    }
    qInfo() << "R21" << label << "repeated bidirectional seek max PCM difference" << maximum;
    QVERIFY(maximum <= 1e-6);
}

void NoiseReductionTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    dir_ = QDir(QString::fromUtf8(NOISE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir_));
    wav_ = QDir(dir_).filePath("seeded-noise.wav");
    const int frames = 6 * sampleRate;
    QFile file(wav_);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + frames * 4);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(2) << quint32(sampleRate)
        << quint32(sampleRate * 4) << quint16(4) << quint16(16);
    out.writeRawData("data", 4);
    out << quint32(frames * 4);
    QRandomGenerator left(0x21001234u), right(0x21abcdefu);
    for (int i = 0; i < frames; ++i) {
        const bool active = i >= sampleRate / 2 && i < sampleRate * 11 / 2;
        const bool tone = i >= sampleRate * 3 / 2 && i < sampleRate * 9 / 2;
        const double signal = tone ? .28 * std::sin(2 * std::numbers::pi * 440 * i / sampleRate) : 0.;
        const double noiseL = active ? (double(left.generateDouble()) * 2 - 1) * .10 : 0.;
        const double noiseR = active ? (double(right.generateDouble()) * 2 - 1) * .10 : 0.;
        const double impulse = i == sampleRate * 19 / 4 ? .8 : 0.;
        const auto sample = [](double value) { return qint16(std::lround(std::clamp(value, -1., 1.) * 32767)); };
        out << sample(signal + noiseL + impulse) << sample(-signal + noiseR - impulse);
    }
    QCOMPARE(out.status(), QDataStream::Ok);
    file.close();
    const auto raw = QDir(dir_).filePath("color.mp4");
    video_ = QDir(dir_).filePath("noise-paired.mov");
    videoAac_ = QDir(dir_).filePath("noise-compatible.mp4");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-f", "lavfi", "-i", "color=c=blue:s=320x180:r=30:d=6",
                        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", raw}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-i", wav_, "-c:v", "copy", "-c:a", "pcm_s16le", video_}));
    const auto aac = QDir(dir_).filePath("noise-aac.m4a");
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", wav_, "-c:a", "aac", "-b:a", "192k", aac}));
    QVERIFY(runProcess({"-v", "error", "-nostdin", "-i", raw, "-i", aac, "-c", "copy", videoAac_}));
    const auto speechPath = QDir(dir_).filePath("paulina-source.wav");
    QFile script(QDir(dir_).filePath("paulina.ps1"));
    QVERIFY(script.open(QIODevice::WriteOnly));
    const QString code = QStringLiteral(
        "Add-Type -AssemblyName System.Speech\n"
        "$s=New-Object System.Speech.Synthesis.SpeechSynthesizer\n"
        "if (-not ($s.GetInstalledVoices() | Where-Object { $_.VoiceInfo.Name -eq 'Microsoft Paulina Desktop' })) { $s.Dispose(); exit 77 }\n"
        "$s.SelectVoice('Microsoft Paulina Desktop')\n"
        "$f=New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(16000,"
        "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,"
        "[System.Speech.AudioFormat.AudioChannel]::Mono)\n"
        "$s.SetOutputToWaveFile($args[0],$f)\n"
        "$s.Speak('Dzie\u0144 dobry, dzisiaj nagrywamy kr\u00f3tki film. Za chwil\u0119 pojawi\u0105 si\u0119 polskie napisy.')\n"
        "$s.Dispose()\n");
    script.write("\xef\xbb\xbf", 3);
    script.write(code.toUtf8());
    script.close();
    QProcess speech;
    speech.start("powershell.exe", {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script.fileName(), speechPath});
    QVERIFY(speech.waitForFinished(30000));
    if (speech.exitCode() == 77) {
        qInfo() << "R21 Paulina voice unavailable; speech-specific test will skip";
        return;
    }
    QVERIFY2(speech.exitCode() == 0, speech.readAllStandardError().constData());
    audio::AudioReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(speechPath.toStdWString()))));
    const auto speechTimeline = audio::AudioReader::inspectTimeline(std::filesystem::path(speechPath.toStdWString()), 0);
    QVERIFY2(bool(speechTimeline), speechTimeline.error.c_str());
    const auto length = speechTimeline.endSample - speechTimeline.firstSample;
    QVERIFY(length > sampleRate && length < 20 * sampleRate);
    const auto speechBlock = reader.read(0, std::size_t(length));
    QVERIFY(bool(speechBlock));
    const auto total = std::size_t(length + 2 * sampleRate);
    std::vector<float> clean(total * 2, 0), noisy(total * 2, 0);
    std::copy(speechBlock.samples.begin(), speechBlock.samples.end(), clean.begin() + 2 * sampleRate);
    QRandomGenerator speechLeft(0x2100aa01u), speechRight(0x2100bb02u);
    for (std::size_t i = 0; i < total; ++i) {
        noisy[2 * i] = clean[2 * i] + float((speechLeft.generateDouble() * 2 - 1) * .05);
        noisy[2 * i + 1] = clean[2 * i + 1] + float((speechRight.generateDouble() * 2 - 1) * .05);
    }
    speechClean_ = QDir(dir_).filePath("paulina-clean.wav");
    speechNoisy_ = QDir(dir_).filePath("paulina-noisy.wav");
    QVERIFY(writeStereoWave(speechClean_, clean));
    QVERIFY(writeStereoWave(speechNoisy_, noisy));
}

void NoiseReductionTest::reductionMetrics()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Music), 0));
    const auto id = clipId(editor.project(), core::TrackKind::Music);
    const auto before = editor.project();
    const auto original = renderPcm(before, 4096);
    QCOMPARE(original.size(), size_t(6 * sampleRate * 2));
    QVERIFY(editor.setNoiseReduction(id, 1.));
    QVERIFY(editor.setNoiseReduction(id, 0.));
    const auto zero = renderPcm(editor.project(), 257);
    QVERIFY(zero == original);
    QVERIFY(editor.setNoiseReduction(id, 1.));
    const auto cleaned = renderPcm(editor.project(), 4096);
    QCOMPARE(cleaned.size(), original.size());
    for (int channel = 0; channel < 2; ++channel) {
        const auto in = toneMetrics(original, channel, 2 * sampleRate, 4 * sampleRate);
        const auto out = toneMetrics(cleaned, channel, 2 * sampleRate, 4 * sampleRate);
        const auto inputNoise = rms(original, channel, int(.75 * sampleRate), int(1.25 * sampleRate));
        const auto outputNoise = rms(cleaned, channel, int(.75 * sampleRate), int(1.25 * sampleRate));
        const auto inputBand = outOfBandPower(original, channel, 2 * sampleRate, 4 * sampleRate);
        const auto outputBand = outOfBandPower(cleaned, channel, 2 * sampleRate, 4 * sampleRate);
        qInfo() << "R21 channel" << channel << "tone amplitude" << in.amplitude << "->" << out.amplitude
                << "noise-only RMS" << inputNoise << "->" << outputNoise
                << "tone residual RMS" << in.residual << "->" << out.residual
                << "SNR dB" << in.snrDb << "->" << out.snrDb
                << "out-of-band power" << inputBand << "->" << outputBand;
        QVERIFY(outputNoise < inputNoise * .9);
        QVERIFY(out.residual < in.residual * .9);
        QVERIFY(out.snrDb > in.snrDb + .5);
        QVERIFY(out.amplitude > in.amplitude * .8 && out.amplitude < in.amplitude * 1.2);
        QVERIFY(outputBand < inputBand);
    }
    const auto correlation = stereoCorrelation(cleaned, 2 * sampleRate, 4 * sampleRate);
    qInfo() << "R21 cleaned stereo correlation" << correlation;
    QVERIFY(correlation < -.8);
    for (int channel = 0; channel < 2; ++channel) {
        QVERIFY(rms(cleaned, channel, 0, sampleRate / 4) < 1e-6);
        QVERIFY(rms(cleaned, channel, sampleRate * 23 / 4, sampleRate * 6) < 1e-6);
    }
    const int impulse = sampleRate * 19 / 4;
    for (int channel = 0; channel < 2; ++channel) {
        int peak = impulse - 480;
        for (int i = impulse - 480; i <= impulse + 480; ++i)
            if (std::abs(cleaned[2 * i + channel]) > std::abs(cleaned[2 * peak + channel])) peak = i;
        qInfo() << "R21 impulse channel" << channel << "offset samples" << peak - impulse
                << "peak" << std::abs(cleaned[2 * peak + channel]);
        QVERIFY(std::abs(peak - impulse) <= 48);
        QVERIFY(std::abs(cleaned[2 * peak + channel]) > .2f);
    }
}

void NoiseReductionTest::blockSeekAndEdges()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 1000000));
    const auto id = clipId(editor.project(), core::TrackKind::Voice);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 8000000));
    QVERIFY(editor.setNoiseReduction(id, .8));
    const auto project = editor.project();
    const auto reference = renderPcm(project, 4096);
    const auto tiny = renderPcm(project, 257);
    QCOMPARE(tiny.size(), reference.size());
    double maximum = 0;
    for (std::size_t i = 0; i < reference.size(); ++i)
        maximum = std::max(maximum, double(std::abs(reference[i] - tiny[i])));
    qInfo() << "R21 chunk 257 vs 4096 maximum PCM difference" << maximum;
    QVERIFY(maximum <= 1e-6);
    for (const qint64 start : {qint64(0), qint64(48000), qint64(91234), qint64(144123), qint64(280000)}) {
        audio::AudioMixer mixer(project);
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
    for (int channel = 0; channel < 2; ++channel)
        QVERIFY(rms(reference, channel, 0, sampleRate) < 1e-6);
    audio::AudioMixer tail(project);
    const auto beyond = tail.read(7 * sampleRate, sampleRate / 4);
    QVERIFY(bool(beyond));
    for (const auto sample : beyond.samples) QVERIFY(std::abs(sample) < 1e-6);
    QVERIFY(editor.setClipAudioParameters(id, -6., 500000, 500000));
    const auto gain = renderPcm(editor.project(), 4096);
    const double factor = std::pow(10., -6. / 20.);
    for (int i = 3 * sampleRate; i < 4 * sampleRate; ++i)
        for (int channel = 0; channel < 2; ++channel)
            QVERIFY(std::abs(gain[2 * i + channel] - reference[2 * i + channel] * factor) < 1e-5);
    qInfo() << "R21 gain/fades preserve denoised central PCM with gain" << factor;
}

void NoiseReductionTest::editingAndPersistence()
{
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(video_), QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QCOMPARE(editor.sourceModel()->rowCount(), 2);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.addAudioSource(sourceId(editor, 1), int(app::ClipModel::Voice), 0));
    QVERIFY(editor.addAudioSource(sourceId(editor, 1), int(app::ClipModel::Music), 0));
    const auto video = clipId(editor.project(), core::TrackKind::Video);
    const auto originalId = clipId(editor.project(), core::TrackKind::Original);
    const auto voice = clipId(editor.project(), core::TrackKind::Voice);
    const auto music = clipId(editor.project(), core::TrackKind::Music);
    QVERIFY(!video.isEmpty() && !originalId.isEmpty() && !voice.isEmpty() && !music.isEmpty());
    const auto before = editor.project();
    QVERIFY(!editor.setNoiseReduction(video, -0.1));
    QVERIFY(!editor.setNoiseReduction(voice, 1.1));
    QVERIFY(!editor.setNoiseReduction(music, std::numeric_limits<double>::quiet_NaN()));
    QVERIFY(editor.project() == before);
    QVERIFY(editor.setNoiseReduction(video, .75));
    QVERIFY(editor.setNoiseReduction(voice, .5));
    QVERIFY(editor.setNoiseReduction(music, .25));
    QVERIFY(editor.selectClip(video));
    QCOMPARE(editor.selectedAudioClip().value("noiseReduction").toDouble(), .75);
    QVERIFY(editor.selectClip(voice));
    QCOMPARE(editor.selectedAudioClip().value("noiseReduction").toDouble(), .5);
    QVERIFY(editor.selectClip(music));
    QCOMPARE(editor.selectedAudioClip().value("noiseReduction").toDouble(), .25);
    const auto changed = editor.project();
    QVERIFY(editor.undo());
    QVERIFY(editor.redo());
    QVERIFY(editor.project() == changed);
    const auto file = QDir(dir_).filePath("noise.montaz");
    document.saveFile(QUrl::fromLocalFile(file));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY(QFile::exists(file));
    app::EditorController reopened;
    app::DocumentController reopenedDocument;
    reopenedDocument.setEditor(&reopened);
    reopenedDocument.openFile(QUrl::fromLocalFile(file));
    QTRY_VERIFY_WITH_TIMEOUT(!reopenedDocument.busy() && reopened.project() == changed, 30000);

    app::EditorController paired;
    paired.importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!paired.importing(), 30000);
    QVERIFY(paired.appendSource(sourceId(paired, 0)));
    QVERIFY(paired.setProjectProfile(320, 180, 30, 1, false));
    const auto id = clipId(paired.project(), core::TrackKind::Video);
    QVERIFY(paired.setNoiseReduction(id, .75));
    const auto denoised = paired.project();
    const auto unsplitPcm = renderPcm(denoised, 4096);
    QVERIFY(paired.selectClip(id));
    paired.showFilm();
    QVERIFY(paired.requestPreview(3000000));
    QTRY_VERIFY_WITH_TIMEOUT(!paired.previewLoading() && paired.frameRevision() == paired.documentRevision()
        && paired.frameGeneration() == paired.requestGeneration(), 30000);
    QVERIFY(paired.splitSelectedClip());
    int pieces = 0;
    for (const auto &clip : paired.project().clips) {
        if (clip.track != core::TrackKind::Original) continue;
        ++pieces;
        QCOMPARE(clip.audio.noiseReduction, .75);
    }
    QCOMPARE(pieces, 2);
    const auto splitPcm = renderPcm(paired.project(), 257);
    QCOMPARE(splitPcm.size(), unsplitPcm.size());
    double splitMaximum = 0;
    for (int i = 3 * sampleRate - 4800; i < 3 * sampleRate + 4800; ++i)
        for (int channel = 0; channel < 2; ++channel)
            splitMaximum = std::max(splitMaximum, double(std::abs(splitPcm[2 * i + channel] - unsplitPcm[2 * i + channel])));
    qInfo() << "R21 split boundary max PCM difference" << splitMaximum;
    const auto splitLarge = renderPcm(paired.project(), 4096);
    QCOMPARE(splitLarge.size(), splitPcm.size());
    for (std::size_t i = 0; i < splitPcm.size(); ++i)
        QVERIFY(std::abs(splitPcm[i] - splitLarge[i]) <= 1e-6);
    for (int channel = 0; channel < 2; ++channel) {
        QVERIFY(rms(splitPcm, channel, 3 * sampleRate - 2400, 3 * sampleRate - 480) > .05);
        QVERIFY(rms(splitPcm, channel, 3 * sampleRate + 480, 3 * sampleRate + 2400) > .05);
        QVERIFY(std::abs(splitPcm[2 * 3 * sampleRate + channel] - splitPcm[2 * (3 * sampleRate - 1) + channel]) < .3);
    }
    QVERIFY(paired.undo());
    QVERIFY(paired.project() == denoised);
    QVERIFY(paired.selectClip(id));
    QVERIFY(paired.beginTrim(id, app::EditorController::TrimStart));
    QTRY_VERIFY_WITH_TIMEOUT(!paired.trimState().value("loading").toBool(), 30000);
    QVERIFY(paired.dragTrim(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(!paired.trimState().value("loading").toBool(), 30000);
    QVERIFY(paired.commitTrim());
    QTRY_VERIFY_WITH_TIMEOUT(!paired.trimActive(), 30000);
    const auto audioId = clipId(paired.project(), core::TrackKind::Original);
    const auto trimmed = std::find_if(paired.project().clips.begin(), paired.project().clips.end(),
        [&](const auto &clip) { return clip.id == audioId.toStdString(); });
    QVERIFY(trimmed != paired.project().clips.end());
    QCOMPARE(trimmed->audio.noiseReduction, .75);
    const auto trimmedPcm = renderPcm(paired.project(), 4096);
    for (int channel = 0; channel < 2; ++channel)
        QVERIFY(rms(trimmedPcm, channel, 0, sampleRate) < 1e-6);
    QVERIFY(paired.undo());
    QVERIFY(paired.project() == denoised);
    QVERIFY(paired.setClipRate(id, 5, 4));
    const auto faster = paired.project();
    const auto fastA = renderPcm(faster, 4096), fastB = renderPcm(faster, 257);
    QCOMPARE(fastA.size(), fastB.size());
    for (std::size_t i = 0; i < fastA.size(); ++i)
        QVERIFY(std::abs(fastA[i] - fastB[i]) <= 1e-6);
    checkRepeatedSeeks(faster, fastA, "rate 1.25");
    auto fastBaseline = faster;
    for (auto &clip : fastBaseline.clips)
        if (clip.track == core::TrackKind::Original) clip.audio.noiseReduction = 0.;
    const auto fastRaw = renderPcm(fastBaseline, 4096);
    for (int channel = 0; channel < 2; ++channel) {
        const auto inTone = toneBandPower(fastRaw, channel, 2 * sampleRate, 3 * sampleRate);
        const auto outTone = toneBandPower(fastA, channel, 2 * sampleRate, 3 * sampleRate);
        const auto inNoise = outOfBandPower(fastRaw, channel, 2 * sampleRate, 3 * sampleRate);
        const auto outNoise = outOfBandPower(fastA, channel, 2 * sampleRate, 3 * sampleRate);
        const auto input = 10 * std::log10(inTone / inNoise);
        const auto output = 10 * std::log10(outTone / outNoise);
        qInfo() << "R21 rate 1.25 channel" << channel << "band SNR" << input << "->" << output
                << "tone band power" << inTone << "->" << outTone;
        QVERIFY(output > input + .5);
        QVERIFY(outTone > inTone * .64 && outTone < inTone * 1.44);
    }
    QVERIFY(paired.undo());
    QVERIFY(paired.setClipReversed(id, true));
    const auto reversed = paired.project();
    const auto reverseA = renderPcm(reversed, 4096), reverseB = renderPcm(reversed, 257);
    QCOMPARE(reverseA.size(), reverseB.size());
    for (std::size_t i = 0; i < reverseA.size(); ++i)
        QVERIFY(std::abs(reverseA[i] - reverseB[i]) <= 1e-6);
    checkRepeatedSeeks(reversed, reverseA, "reverse");
    auto reverseBaseline = reversed;
    for (auto &clip : reverseBaseline.clips)
        if (clip.track == core::TrackKind::Original) clip.audio.noiseReduction = 0.;
    const auto reverseRaw = renderPcm(reverseBaseline, 4096);
    for (int channel = 0; channel < 2; ++channel) {
        const auto inTone = toneBandPower(reverseRaw, channel, 2 * sampleRate, 3 * sampleRate);
        const auto outTone = toneBandPower(reverseA, channel, 2 * sampleRate, 3 * sampleRate);
        const auto inNoise = outOfBandPower(reverseRaw, channel, 2 * sampleRate, 3 * sampleRate);
        const auto outNoise = outOfBandPower(reverseA, channel, 2 * sampleRate, 3 * sampleRate);
        const auto input = 10 * std::log10(inTone / inNoise);
        const auto output = 10 * std::log10(outTone / outNoise);
        qInfo() << "R21 reverse channel" << channel << "band SNR" << input << "->" << output
                << "tone band power" << inTone << "->" << outTone;
        QVERIFY(output > input + .5);
        QVERIFY(outTone > inTone * .64 && outTone < inTone * 1.44);
    }
}

void NoiseReductionTest::exportAndDecode()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(videoAac_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
    QVERIFY(editor.setProjectProfile(320, 180, 30, 1, false));
    const auto id = clipId(editor.project(), core::TrackKind::Video);
    const auto baseline = editor.project();
    exporting::RenderSettings settings;
    settings.mode = exporting::RenderMode::Automatic;
    settings.encoder.preference = exporting::EncoderPreference::Cpu;
    const auto outputBase = QDir(dir_).filePath("baseline.mp4");
    const auto baseResult = exporting::RenderJob(baseline, settings).run(std::filesystem::path(outputBase.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, baseline.profile, r); });
    QVERIFY2(baseResult.audioCopiedPackets > 0, "Wejście referencyjne powinno pozwalać na kopiowanie AAC");
    QVERIFY(editor.setNoiseReduction(id, 1.));
    const auto project = editor.project();
    const auto output = QDir(dir_).filePath("cleaned.mp4");
    const auto result = exporting::RenderJob(project, settings).run(std::filesystem::path(output.toStdWString()),
        [&](const auto &file, const auto &r) { return exporting::verifyOutput(file, project.profile, r); });
    QCOMPARE(result.audioCopiedPackets, std::uint64_t(0));
    media::VideoReader reader;
    QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
    qint64 count = 0;
    for (;;) {
        const auto frame = reader.next();
        if (frame.status == media::VideoReadStatus::EndOfStream) break;
        QVERIFY2(frame.frame.has_value(), frame.error.c_str());
        ++count;
    }
    QCOMPARE(count, qint64(180));
    QCOMPARE(count, result.videoFrames);
    audio::AudioReader before, after;
    QVERIFY(bool(before.open(std::filesystem::path(outputBase.toStdWString()))));
    QVERIFY(bool(after.open(std::filesystem::path(output.toStdWString()))));
    QVERIFY(before.hasAudio() && after.hasAudio());
    const auto reference = before.read(0, 6 * sampleRate);
    const auto actual = after.read(0, 6 * sampleRate);
    QVERIFY(bool(reference));
    QVERIFY(bool(actual));
    for (int channel = 0; channel < 2; ++channel) {
        const auto in = toneMetrics(reference.samples, channel, 2 * sampleRate, 4 * sampleRate);
        const auto out = toneMetrics(actual.samples, channel, 2 * sampleRate, 4 * sampleRate);
        qInfo() << "R21 AAC channel" << channel << "SNR" << in.snrDb << "->" << out.snrDb
                << "tone amplitude" << in.amplitude << "->" << out.amplitude;
        QVERIFY(out.snrDb > in.snrDb + .5);
        QVERIFY(out.amplitude > in.amplitude * .8 && out.amplitude < in.amplitude * 1.2);
    }
    const auto audioTimeline = audio::AudioReader::inspectTimeline(std::filesystem::path(output.toStdWString()), 1);
    QVERIFY2(bool(audioTimeline), audioTimeline.error.c_str());
    QVERIFY(std::abs((audioTimeline.endSample - audioTimeline.firstSample) - 6 * sampleRate) <= 2048);
    QVERIFY(runProcess({"-v", "error", "-xerror", "-i", output, "-map", "0:a:0", "-f", "null", "-"}));
    qInfo() << "R21 audio packets copied baseline/processed" << baseResult.audioCopiedPackets << result.audioCopiedPackets;
}

void NoiseReductionTest::speechPaulina()
{
    if (speechClean_.isEmpty()) QSKIP("Brak lokalnego głosu Microsoft Paulina Desktop");
    audio::AudioReader cleanReader;
    QVERIFY(bool(cleanReader.open(std::filesystem::path(speechClean_.toStdWString()))));
    const auto timeline = audio::AudioReader::inspectTimeline(std::filesystem::path(speechClean_.toStdWString()), 0);
    QVERIFY2(bool(timeline), timeline.error.c_str());
    const auto total = timeline.endSample - timeline.firstSample;
    const auto reference = cleanReader.read(0, std::size_t(total));
    QVERIFY(bool(reference));
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(speechNoisy_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 0));
    const auto id = clipId(editor.project(), core::TrackKind::Voice);
    const auto noisy = renderPcm(editor.project(), 4096);
    QVERIFY(editor.setNoiseReduction(id, 1.));
    const auto processed = renderPcm(editor.project(), 4096);
    QCOMPARE(noisy.size(), reference.samples.size());
    QCOMPARE(processed.size(), reference.samples.size());
    const auto measure = [&](const std::vector<float> &candidate, int channel) {
        double signal = 0, cross = 0, error = 0;
        for (qint64 i = sampleRate; i < total - sampleRate; ++i) {
            const auto clean = reference.samples[2 * i + channel];
            signal += clean * clean;
            cross += clean * candidate[2 * i + channel];
        }
        const auto gain = cross / signal;
        for (qint64 i = sampleRate; i < total - sampleRate; ++i) {
            const auto delta = candidate[2 * i + channel] - gain * reference.samples[2 * i + channel];
            error += delta * delta;
        }
        return std::pair{gain, 10. * std::log10(signal * gain * gain / std::max(error, 1e-12))};
    };
    for (int channel = 0; channel < 2; ++channel) {
        const auto input = measure(noisy, channel);
        const auto output = measure(processed, channel);
        qInfo() << "R21 Paulina channel" << channel << "speech gain" << output.first
                << "SNR dB" << input.second << "->" << output.second;
        QVERIFY(output.first > .75 && output.first < 1.25);
        QVERIFY(output.second > input.second + .5);
    }
}

void NoiseReductionTest::previewPlayback()
{
    app::EditorController editor;
    editor.importUrls({QUrl::fromLocalFile(wav_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
    QVERIFY(editor.addAudioSource(sourceId(editor, 0), int(app::ClipModel::Voice), 0));
    const auto id = clipId(editor.project(), core::TrackKind::Voice);
    QVERIFY(editor.setNoiseReduction(id, .8));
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
    qInfo() << "R21 preview accepted PCM max difference" << maximum << "rate" << format.sampleRate()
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

void NoiseReductionTest::windowWorkflow()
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
    editor->importUrls({QUrl::fromLocalFile(video_)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
    QVERIFY(editor->appendSource(sourceId(*editor, 0)));
    const auto id = clipId(editor->project(), core::TrackKind::Video);
    QVERIFY(editor->selectClip(id));
    editor->showFilm();
    QVERIFY(editor->requestPreview(2000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    QVERIFY(!editor->previewImage().isNull());
    const auto before = editor->project();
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
    auto *timeline = item(QStringLiteral("timeline"));
    QVERIFY(timeline);
    timeline->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
    QQuickItem *slider = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((slider = item(QStringLiteral("noiseStrength"))) && slider->isEnabled(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(slider->hasActiveFocus(), 5000);
    const auto frame = editor->projectFrameIndex();
    QTest::keyClick(window, Qt::Key_End);
    QCOMPARE(slider->property("value").toDouble(), 100.);
    QCOMPARE(editor->projectFrameIndex(), frame);
    QVERIFY(editor->project() == before);
    const auto screenshot = QDir(dir_).filePath(QStringLiteral("R21-noise-%1.png")
                                                   .arg(qEnvironmentVariable("QT_SCALE_FACTOR", "1")));
    QVERIFY(window->grabWindow().save(screenshot));
    qInfo().noquote() << "R21 screenshot" << screenshot;
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedAudioClip().value("noiseReduction").toDouble(), 1., 5000);
    const auto applied = editor->project();
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == before);
    QVERIFY(editor->redo());
    QVERIFY(editor->project() == applied);
    QTest::keyClick(window, Qt::Key_M, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedAudioClip().value("noiseReduction").toDouble(), 0., 5000);
    QTest::keyClick(window, Qt::Key_M, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedAudioClip().value("noiseReduction").toDouble(), 1., 5000);
    click(QStringLiteral("noiseClear"));
    QTRY_COMPARE_WITH_TIMEOUT(editor->selectedAudioClip().value("noiseReduction").toDouble(), 0., 5000);
    QVERIFY(editor->undo());
    QVERIFY(editor->project() == applied);
    QVERIFY(editor->requestPreview(2000000));
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    QVERIFY(!editor->previewImage().isNull());
    QTest::qWait(500);
}

QTEST_MAIN(NoiseReductionTest)
#include "tst_noise_reduction.moc"
