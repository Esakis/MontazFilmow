#include "audio/AudioReader.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLibrary>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <stop_token>
#include <thread>
#include <vector>

using namespace montaz;
namespace {
constexpr int sampleRate = 48000;

const char *fallbackName(audio::AudioSeekFallback fallback)
{
    using F = audio::AudioSeekFallback;
    switch (fallback) {
    case F::None: return "None";
    case F::UnsupportedInput: return "UnsupportedInput";
    case F::NearStart: return "NearStart";
    case F::UnverifiedTimestamp: return "UnverifiedTimestamp";
    case F::MissingMp3Anchor: return "MissingMp3Anchor";
    case F::DemuxSeekFailed: return "DemuxSeekFailed";
    case F::UnverifiedLanding: return "UnverifiedLanding";
    case F::PrerollDecodeFailed: return "PrerollDecodeFailed";
    }
    return "Unknown";
}

bool run(const QStringList &arguments)
{
    QProcess process;
    process.start(QString::fromUtf8(FFMPEG_PATH), arguments);
    if (!process.waitForStarted(10000) || !process.waitForFinished(120000)) {
        process.kill(); static_cast<void>(process.waitForFinished(5000));
        qWarning() << "FFmpeg start/timeout"; return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        qWarning().noquote() << QString::fromUtf8(process.readAllStandardError()); return false;
    }
    return true;
}

std::filesystem::path pathOf(const QString &path) { return std::filesystem::path(path.toStdWString()); }

std::vector<float> window(QFile &reference, qint64 first, int frames)
{
    if (!reference.seek(first * 2 * qint64(sizeof(float)))) return {};
    const QByteArray bytes = reference.read(qint64(frames) * 2 * qint64(sizeof(float)));
    if (bytes.size() != qint64(frames) * 2 * qint64(sizeof(float))) return {};
    std::vector<float> result(std::size_t(frames) * 2);
    std::memcpy(result.data(), bytes.constData(), std::size_t(bytes.size()));
    return result;
}

std::array<double, 2> maxError(const std::vector<float> &actual, const std::vector<float> &expected)
{
    std::array<double, 2> result{0, 0};
    if (actual.size() != expected.size()) return {1e9, 1e9};
    for (std::size_t i = 0; i < actual.size(); ++i) {
        if (!std::isfinite(actual[i]) || !std::isfinite(expected[i])) return {1e9, 1e9};
        result[i % 2] = std::max(result[i % 2], std::abs(double(actual[i]) - double(expected[i])));
    }
    return result;
}

quint64 privateBytes()
{
    QLibrary library(QStringLiteral("psapi"));
    using Query = BOOL (WINAPI *)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
    const auto query = reinterpret_cast<Query>(library.resolve("GetProcessMemoryInfo"));
    PROCESS_MEMORY_COUNTERS_EX counters{}; counters.cb = sizeof(counters);
    if (!query || !query(GetCurrentProcess(), reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&counters), sizeof(counters))) return 0;
    return counters.PrivateUsage;
}
}

class AudioReaderEdgesTest : public QObject {
    Q_OBJECT
    QString dir;
    QString file(const QString &name) const { return QDir(dir).filePath(name); }
    bool makeSignal(const QString &name, int sourceRate, const QString &codec)
    {
        // Sygnał pomiarowy: niezależne, zmienne częstotliwości obu kanałów.
        const QString expression = QStringLiteral("aevalsrc=0.16*sin(2*PI*(181*t+2.7*t*t))|0.11*sin(2*PI*(337*t+4.1*t*t)):s=%1:d=40").arg(sourceRate);
        return run({"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i", expression,
                    "-c:a", codec, "-ac", "2", file(name)});
    }
    bool makeReference(const QString &source, const QString &raw)
    {
        return run({"-v", "error", "-nostdin", "-n", "-i", file(source), "-map", "0:a:0", "-vn",
                    "-ac", "2", "-ar", "48000", "-c:a", "pcm_f32le", "-f", "f32le", file(raw)});
    }
private slots:
    void initTestCase();
    void distantSeek_data();
    void distantSeek();
};

void AudioReaderEdgesTest::initTestCase()
{
    dir = QDir(QString::fromUtf8(AUDIO_READER_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    QVERIFY(makeSignal(QStringLiteral("sweep48.m4a"), 48000, QStringLiteral("aac")));
    QVERIFY(makeSignal(QStringLiteral("sweep44.m4a"), 44100, QStringLiteral("aac")));
    QVERIFY(makeSignal(QStringLiteral("sweep48.wav"), 48000, QStringLiteral("pcm_s16le")));
    QVERIFY(makeSignal(QStringLiteral("sweep44.mp3"), 44100, QStringLiteral("libmp3lame")));
    QVERIFY(makeReference(QStringLiteral("sweep48.m4a"), QStringLiteral("reference48.f32")));
    QVERIFY(makeReference(QStringLiteral("sweep44.m4a"), QStringLiteral("reference44.f32")));
    QVERIFY(makeReference(QStringLiteral("sweep48.wav"), QStringLiteral("reference-wav.f32")));
    QVERIFY(makeReference(QStringLiteral("sweep44.mp3"), QStringLiteral("reference-mp3.f32")));
    qInfo().noquote() << "Pliki T21:" << dir;
}

void AudioReaderEdgesTest::distantSeek_data()
{
    QTest::addColumn<QString>("input"); QTest::addColumn<QString>("raw");
    QTest::addColumn<int>("sourceRate"); QTest::addColumn<bool>("mp3");
    QTest::newRow("AAC48") << QStringLiteral("sweep48.m4a") << QStringLiteral("reference48.f32") << 48000 << false;
    QTest::newRow("AAC44-to-48") << QStringLiteral("sweep44.m4a") << QStringLiteral("reference44.f32") << 44100 << false;
    QTest::newRow("WAV48") << QStringLiteral("sweep48.wav") << QStringLiteral("reference-wav.f32") << 48000 << false;
    QTest::newRow("MP3-44-to-48") << QStringLiteral("sweep44.mp3") << QStringLiteral("reference-mp3.f32") << 44100 << true;
}

void AudioReaderEdgesTest::distantSeek()
{
    QFETCH(QString, input); QFETCH(QString, raw); QFETCH(int, sourceRate); QFETCH(bool, mp3);
    QFile ref(file(raw)); QVERIFY(ref.open(QIODevice::ReadOnly));
    QVERIFY(ref.size() >= qint64(40) * sampleRate * 2 * qint64(sizeof(float)));
    audio::AudioReader reader;
    const auto opened = reader.open(pathOf(file(input)));
    QVERIFY2(bool(opened), opened.error.c_str()); QVERIFY(reader.hasAudio());
    const quint64 beforeMemory = privateBytes(); QVERIFY(beforeMemory > 0);
    quint64 peakMemory = beforeMemory;
    double worstLeft = 0, worstRight = 0;
    // Pierwszy odczyt na 37 s: wartowniki po obu stronach wyciętego span.
    constexpr int guard = 16, guardedFrames = 701;
    constexpr float sentinel = 12345.25f;
    std::vector<float> guarded(std::size_t(guardedFrames) * 2 + 2 * guard, sentinel);
    std::span<float> destination(guarded.data() + guard, std::size_t(guardedFrames) * 2);
    QElapsedTimer timer; timer.start();
    const auto into = reader.readInto(37LL*sampleRate+173, destination);
    const qint64 firstFarNs = timer.nsecsElapsed();
    QVERIFY2(bool(into), into.error.c_str());
    for (int i = 0; i < guard; ++i) {
        QCOMPARE(guarded[std::size_t(i)], sentinel);
        QCOMPARE(guarded[guarded.size()-1-std::size_t(i)], sentinel);
    }
    const auto expectedGuarded = window(ref, 37LL*sampleRate+173, guardedFrames);
    const std::vector<float> actualGuarded(destination.begin(), destination.end());
    const auto guardError = maxError(actualGuarded, expectedGuarded);
    const auto firstStats = reader.stats();
    qInfo("%s first distant readInto canaries=OK ms=%.3f maxL=%.9g maxR=%.9g", qPrintable(input), double(firstFarNs)/1e6, guardError[0], guardError[1]);
    qInfo("%s first seekCalls=%llu verified=%llu decodedFrames=%llu inputSamples=%llu fallbacks=%llu lastFallback=%s", qPrintable(input),
          static_cast<unsigned long long>(firstStats.seekCalls), static_cast<unsigned long long>(firstStats.verifiedSeeks),
          static_cast<unsigned long long>(firstStats.decodedFrames), static_cast<unsigned long long>(firstStats.decodedInputSamples),
          static_cast<unsigned long long>(firstStats.fallbacks), fallbackName(firstStats.lastFallback));
    QVERIFY(guardError[0] < 0.006 && guardError[1] < 0.006);
    if (!mp3) {
        QVERIFY2(firstStats.seekCalls > 0 && firstStats.verifiedSeeks > 0, "Pierwszy odlegly odczyt nie potwierdzil rzeczywistego przewiniecia");
        QVERIFY2(firstStats.decodedInputSamples < std::uint64_t(sourceRate) * 5, "Zdekodowano za duzo danych przed celem 37 s");
        QCOMPARE(firstStats.fallbacks, std::uint64_t(0));
    }
    // Pierwszy odczyt daleko, potem skoki do tyłu i w przód na niepełne bloki.
    struct Range { qint64 first; int count; };
    const std::array<Range, 9> ranges{{{37LL*sampleRate+173, 701}, {2LL*sampleRate+997, 37},
        {31LL*sampleRate+17, 1001}, {sampleRate/3, 257}, {39LL*sampleRate+111, 1307},
        {19LL*sampleRate+47, 19}, {1, 101}, {24LL*sampleRate+333, 409}, {37LL*sampleRate+173, 701}}};
    auto verify = [&](qint64 first, int count) {
        const auto expected = window(ref, first, count);
        if (expected.size() != std::size_t(count)*2) return false;
        const auto before = reader.stats();
        QElapsedTimer elapsed; elapsed.start();
        const auto actual = reader.read(first, std::size_t(count));
        const qint64 elapsedNs = elapsed.nsecsElapsed();
        const auto after = reader.stats();
        if (!actual || actual.samples.size() != expected.size()) return false;
        const auto errors = maxError(actual.samples, expected);
        worstLeft = std::max(worstLeft, errors[0]); worstRight = std::max(worstRight, errors[1]);
        double channelDifference = 0;
        for (std::size_t i = 0; i < expected.size(); i += 2) channelDifference += std::abs(double(expected[i])-double(expected[i+1]));
        qInfo("%s first=%lld frames=%d ms=%.3f maxL=%.9g maxR=%.9g LRmean=%.9g", qPrintable(input),
              static_cast<long long>(first), count, double(elapsedNs)/1e6, errors[0], errors[1], channelDifference/count);
        qInfo("stats delta seekCalls=%llu verified=%llu decodedFrames=%llu inputSamples=%llu fallbacks=%llu lastFallback=%s",
              static_cast<unsigned long long>(after.seekCalls-before.seekCalls), static_cast<unsigned long long>(after.verifiedSeeks-before.verifiedSeeks),
              static_cast<unsigned long long>(after.decodedFrames-before.decodedFrames), static_cast<unsigned long long>(after.decodedInputSamples-before.decodedInputSamples),
              static_cast<unsigned long long>(after.fallbacks-before.fallbacks), fallbackName(after.lastFallback));
        peakMemory = std::max(peakMemory, privateBytes());
        return errors[0] < 0.006 && errors[1] < 0.006 && channelDifference/count > 0.01;
    };
    QVERIFY2(verify(0,257), "Odczyt poczatku nie odpowiada FFmpeg CLI");
    qInfo() << "Pomiar ponownego skoku do 37 s bezposrednio po poczatku:";
    const auto beforeForward = reader.stats();
    QVERIFY2(verify(37LL*sampleRate+173,701), "Skok w przod po poczatku nie odpowiada FFmpeg CLI");
    const auto afterForward = reader.stats();
    QVERIFY(afterForward.seekCalls > beforeForward.seekCalls && afterForward.verifiedSeeks > beforeForward.verifiedSeeks);
    QVERIFY2(afterForward.decodedInputSamples - beforeForward.decodedInputSamples < std::uint64_t(sourceRate) * 5,
             "Ponowny skok w przod dekodowal nadmiernie duzo danych");
    if (mp3) {
        qInfo() << "MP3: skok wstecz z 37 do 20 s po uzyskaniu punktu odniesienia:";
        const auto beforeBackward = reader.stats();
        QVERIFY2(verify(20LL*sampleRate+109,997), "MP3 po skoku wstecz nie odpowiada ciaglemu dekodowaniu CLI");
        const auto afterBackward = reader.stats();
        QVERIFY(afterBackward.seekCalls > beforeBackward.seekCalls && afterBackward.verifiedSeeks > beforeBackward.verifiedSeeks);
        QVERIFY2(afterBackward.decodedInputSamples - beforeBackward.decodedInputSamples < std::uint64_t(sourceRate) * 5,
                 "MP3 po skoku wstecz dekodowal nadmiernie duzo danych");
    }
    for (const auto range : ranges) QVERIFY2(verify(range.first, range.count), "Odczyt nie odpowiada oknu niezależnego dekodowania FFmpeg CLI");

    // Przerwanie następuje w osobnym wątku; sam czytnik pozostaje w jednym wątku.
    bool cancelled = false;
    // Ograniczony wycinek 20 s wymaga dekodowania wielu ramek, ale nie
    // przechowujemy calego 40-sekundowego pliku ani jego odniesienia w RAM.
    std::vector<float> cancellationWindow(std::size_t(20) * sampleRate * 2);
    for (int attempt = 0; attempt < 8 && !cancelled; ++attempt) {
        // Pozycja 257 jest kontynuacją otwartego dekodera, bez ponownego
        // otwierania kontenera w momencie wysłania sygnału anulowania.
        QVERIFY2(verify(0,257), "Nie udalo sie przygotowac poczatku do anulowania");
        const auto decodeBefore = reader.stats();
        std::stop_source stop;
        std::atomic<bool> ready{false}, go{false};
        std::atomic<qint64> stopNs{0};
        std::thread interrupter([&] {
            ready.store(true);
            while (!go.load()) std::this_thread::yield();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(700);
            while (std::chrono::steady_clock::now() < deadline) { }
            stopNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
            stop.request_stop();
        });
        while (!ready.load()) std::this_thread::yield();
        const qint64 beginNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        go.store(true);
        const auto partial = reader.readInto(257, cancellationWindow, stop.get_token());
        const qint64 endNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const qint64 elapsedNs = endNs - beginNs;
        interrupter.join();
        const auto decodeAfter = reader.stats();
        const auto decodedDuring = decodeAfter.decodedFrames - decodeBefore.decodedFrames;
        const bool stopped = partial.status == audio::AudioReadStatus::Cancelled;
        cancelled = stopped && decodedDuring > 0;
        const qint64 stopOffsetNs = stopNs.load() - beginNs;
        qInfo("%s cancel attempt=%d elapsed_ms=%.3f stop_offset_ms=%.3f stopped=%d decodedFrames=%llu", qPrintable(input), attempt + 1, double(elapsedNs)/1e6, double(stopOffsetNs)/1e6, int(stopped), static_cast<unsigned long long>(decodedDuring));
        if (stopped) QVERIFY(stopOffsetNs > 0 && stopOffsetNs < elapsedNs);
        QVERIFY2(stopped || bool(partial), partial.error.c_str());
    }
    QVERIFY2(cancelled, "Nie udalo sie przerwac odczytu w locie");
    QVERIFY2(verify(37LL*sampleRate+173, 701), "Odczyt po anulowaniu jest uszkodzony");
    peakMemory = std::max(peakMemory, privateBytes());
    qInfo("%s maxL=%.9g maxR=%.9g private_before=%llu private_peak=%llu", qPrintable(input), worstLeft, worstRight,
          static_cast<unsigned long long>(beforeMemory), static_cast<unsigned long long>(peakMemory));
    QVERIFY2(peakMemory <= beforeMemory + 128ULL*1024*1024, "Nadmierny wzrost pamieci przy losowych oknach");
}

QTEST_GUILESS_MAIN(AudioReaderEdgesTest)
#include "tst_audio_reader_edges.moc"
