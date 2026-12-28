#include "audio/Transcription.h"

#include "audio/AudioMixer.h"
#include "core/ClipEdit.h"
#include "media/SourceFile.h"
#include "storage/Srt.h"

#include <QDataStream>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QtEndian>

#include <Windows.h>
#include <intrin.h>

extern "C" {
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <utility>

namespace montaz::audio {
namespace {

constexpr int wavRate = 16'000;
constexpr int inputFrames = 4096;
constexpr int wavHeaderBytes = 44;
constexpr core::TimeUs secondUs = 1'000'000;
constexpr core::TimeUs activityWindowUs = 10'000;
constexpr int activityWindowSamples = wavRate / 100;
constexpr int silenceThreshold = 32; // Ok. −60 dBFS w mono.
constexpr qsizetype maxSrtBytes = 1024 * 1024;
constexpr qint64 maxModelBytes = 1024LL * 1024 * 1024;
constexpr core::TimeUs whisperTimestampStepUs = 10'000;
constexpr qint64 minProcessTimeoutSeconds = 15 * 60;
// Wariant bazowy potrzebował około 6 s na sekundę mowy w pomiarze przenośnego CPU.
constexpr int processTimeoutFactor = 8;

void checkStop(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano rozpoznawanie mowy.");
    }
}

void writeWavHeader(QFile& file, quint32 pcmBytes)
{
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + pcmBytes);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1)
        << quint32(wavRate) << quint32(wavRate * 2) << quint16(2) << quint16(16);
    out.writeRawData("data", 4);
    out << pcmBytes;
    if (out.status() != QDataStream::Ok) {
        throw std::runtime_error("Nie można zapisać nagłówka pliku WAV.");
    }
}

struct ResamplerDeleter {
    void operator()(SwrContext* context) const noexcept { swr_free(&context); }
};

std::vector<bool> writeClipWav(const core::Project& isolated, core::PreciseTimeUs start,
    core::PreciseTimeUs end, core::TimeUs duration, const QString& path,
    std::stop_token stop, const std::function<void(int)>& progress)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        throw std::runtime_error("Nie można utworzyć tymczasowego pliku WAV.");
    }
    writeWavHeader(file, 0);

    AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    SwrContext* raw = nullptr;
    const int configured = swr_alloc_set_opts2(&raw, &mono, AV_SAMPLE_FMT_S16, wavRate,
        &stereo, AV_SAMPLE_FMT_FLT, AudioMixer::sampleRate, 0, nullptr);
    const std::unique_ptr<SwrContext, ResamplerDeleter> resampler(raw);
    if (configured < 0 || !resampler || swr_init(resampler.get()) < 0) {
        throw std::runtime_error("Nie można przygotować konwersji dźwięku do mono 16 kHz.");
    }

    const auto first = core::sampleIndexAtOrAfter(start);
    const auto last = core::sampleIndexAtOrAfter(end);
    // Ogranicza też fizyczny rozmiar WAV do nagłówka i 57 600 000 bajtów PCM.
    const auto maxSamples = duration * wavRate / secondUs;
    std::vector<bool> activity(static_cast<std::size_t>(
        (maxSamples + activityWindowSamples - 1) / activityWindowSamples));
    std::array<float, inputFrames * AudioMixer::channelCount> input;
    std::array<qint16, inputFrames> output;
    std::array<char, inputFrames * sizeof(qint16)> pcm;
    std::int64_t written = 0;
    const auto convert = [&](const uint8_t** samples, int frames) {
        checkStop(stop);
        auto* destination = reinterpret_cast<uint8_t*>(output.data());
        const int converted = swr_convert(resampler.get(), &destination,
            static_cast<int>(output.size()), samples, frames);
        if (converted < 0) {
            throw std::runtime_error("Nie można przekonwertować próbek dźwięku do 16 kHz.");
        }
        const auto count = static_cast<int>(std::min<std::int64_t>(converted, maxSamples - written));
        for (int i = 0; i < count; ++i) {
            if (std::abs(static_cast<int>(output[i])) >= silenceThreshold) {
                activity[static_cast<std::size_t>((written + i) / activityWindowSamples)] = true;
            }
            qToLittleEndian(output[i], pcm.data() + i * sizeof(qint16));
        }
        const qint64 bytes = count * static_cast<qint64>(sizeof(qint16));
        if (bytes && file.write(pcm.data(), bytes) != bytes) {
            throw std::runtime_error("Nie można zapisać próbek w tymczasowym pliku WAV.");
        }
        written += count;
        return converted;
    };

    AudioMixer mixer(isolated, stop);
    int lastProgress = 0;
    for (auto position = first; position < last;) {
        checkStop(stop);
        const auto frames = static_cast<int>(std::min<std::int64_t>(inputFrames, last - position));
        const auto result = mixer.readInto(position, std::span(input).first(
            static_cast<std::size_t>(frames) * AudioMixer::channelCount), stop);
        if (!result) {
            checkStop(stop);
            throw std::runtime_error("Nie można odczytać dźwięku klipu. " + result.error);
        }
        const auto* samples = reinterpret_cast<const uint8_t*>(input.data());
        convert(&samples, frames);
        position += frames;
        const auto percent = static_cast<int>((position - first) * 35 / (last - first));
        if (percent > lastProgress) {
            progress(percent);
            lastProgress = percent;
        }
    }
    while (written < maxSamples && convert(nullptr, 0) > 0) {
        // Po dojściu do końca pobierz próbki zatrzymane przez filtr.
    }
    if (!file.seek(0)) {
        throw std::runtime_error("Nie można uzupełnić nagłówka pliku WAV.");
    }
    writeWavHeader(file, static_cast<quint32>(written * sizeof(qint16)));
    if (!file.flush() || file.size() != wavHeaderBytes + written * static_cast<qint64>(sizeof(qint16))) {
        throw std::runtime_error("Nie można zakończyć zapisu tymczasowego pliku WAV.");
    }
    return activity;
}

bool localDirectory(const QString& path)
{
    const auto name = QDir::fromNativeSeparators(path);
    if (name.size() < 3 || name[1] != u':' || name[2] != u'/') {
        return false;
    }
    const auto root = QDir::toNativeSeparators(name.left(3)).toStdWString();
    const auto type = GetDriveTypeW(root.c_str());
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
}

QString whisperModelArgument(const QString& model, const QTemporaryDir& temp, std::stop_token stop)
{
    checkStop(stop);
    if (model.size() < MAX_PATH && std::ranges::all_of(model, [](QChar ch) { return ch.unicode() < 128; })) {
        return QDir::toNativeSeparators(model);
    }

    // Starszy CLI otwiera model przez wąską ścieżkę. Użyj krótkiej nazwy względem katalogu roboczego.
    const auto name = QStringLiteral("ggml-small-q5_1.bin");
    QFile input(model);
    QFile output(temp.filePath(name));
    if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        throw std::runtime_error("Nie można przygotować lokalnej kopii modelu Whisper.");
    }
    const auto size = input.size();
    if (size < 0 || size > maxModelBytes) {
        throw std::runtime_error("Model Whisper przekracza limit rozmiaru 1 GiB.");
    }
    qint64 copied = 0;
    while (copied < size) {
        checkStop(stop);
        const auto block = input.read(std::min<qint64>(1024 * 1024, size - copied));
        if (block.isEmpty() || output.write(block) != block.size()) {
            throw std::runtime_error("Nie można skopiować modelu Whisper do katalogu roboczego.");
        }
        copied += block.size();
    }
    if (!output.flush()) {
        throw std::runtime_error("Nie można zapisać lokalnej kopii modelu Whisper.");
    }
    return name;
}

bool supportsWhisperAvx2() noexcept
{
    int registers[4];
    __cpuid(registers, 0);
    if (registers[0] < 7) {
        return false;
    }

    __cpuid(registers, 1);
    // FMA, XSAVE, OSXSAVE, AVX i F16C.
    constexpr int requiredLeaf1Ecx = (1 << 12) | (1 << 26) | (1 << 27) | (1 << 28) | (1 << 29);
    if ((registers[2] & requiredLeaf1Ecx) != requiredLeaf1Ecx) {
        return false;
    }

    constexpr auto xmmAndYmm = 0x6;
    if ((_xgetbv(_XCR_XFEATURE_ENABLED_MASK) & xmmAndYmm) != xmmAndYmm) {
        return false;
    }

    __cpuidex(registers, 7, 0);
    return (registers[1] & (1 << 5)) != 0; // AVX2
}

void runWhisper(const QString& program, const QString& model, const QString& workingDirectory,
    core::TimeUs duration, std::stop_token stop, const std::function<void(int)>& progress)
{
    checkStop(stop);
    bool started = false;
    QProcess process;
    process.setProgram(program);
    process.setWorkingDirectory(workingDirectory);
    process.setArguments({QStringLiteral("-m"), model,
        QStringLiteral("-l"), QStringLiteral("pl"), QStringLiteral("-osrt"),
        QStringLiteral("-of"), QStringLiteral("wynik"), QStringLiteral("-f"),
        QStringLiteral("audio.wav"), QStringLiteral("-pp")});
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });

    QObject::connect(&process, &QProcess::started, &process, [&started] { started = true; });
    const auto timeoutSeconds = std::max<qint64>(minProcessTimeoutSeconds,
        (duration * processTimeoutFactor + secondUs - 1) / secondUs);
    const QDeadlineTimer deadline(timeoutSeconds * 1000);
    process.start(QIODevice::ReadOnly);
    QByteArray tail;
    const QRegularExpression progressPattern(QStringLiteral(R"(progress\s*=\s*(\d{1,3})\s*%)"));
    int lastProgress = 40;
    while (process.state() != QProcess::NotRunning) {
        if (stop.stop_requested() || deadline.hasExpired()) {
            process.kill();
            process.waitForFinished(3000);
            checkStop(stop);
            throw std::runtime_error(QStringLiteral("Przekroczono limit pracy Whisper (%1 s dla tego klipu).")
                                         .arg(timeoutSeconds).toStdString());
        }
        process.waitForReadyRead(100);
        tail = (tail + process.readAllStandardOutput()).right(4096);
        auto matches = progressPattern.globalMatch(QString::fromLatin1(tail));
        int percent = lastProgress;
        while (matches.hasNext()) {
            const auto part = matches.next().capturedView(1).toInt();
            percent = std::max(percent, 40 + std::clamp(part, 0, 100) * 59 / 100);
        }
        if (percent > lastProgress) {
            progress(percent);
            lastProgress = percent;
        }
    }
    checkStop(stop);
    if (!started) {
        throw std::runtime_error(QStringLiteral("Nie można uruchomić lokalnego programu %1. Sprawdź pliki programu.")
                                     .arg(QFileInfo(program).fileName()).toStdString());
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        throw std::runtime_error("Whisper zakończył się błędem. Sprawdź lokalny program i model.");
    }
}

TranscriptionResult readDraft(const QString& path, core::TimeUs offset,
    core::TimeUs duration, const std::vector<bool>& activity, std::stop_token stop)
{
    QFile file(path);
    const QFileInfo info(file);
    if (!info.isFile() || info.isSymLink() || !file.open(QIODevice::ReadOnly)) {
        return {.error = QStringLiteral("Whisper nie zapisał wyniku SRT.")};
    }
    const auto bytes = file.read(maxSrtBytes + 1);
    if (bytes.size() > maxSrtBytes || file.size() > maxSrtBytes) {
        return {.error = QStringLiteral("Wynik SRT przekracza limit 1 MiB.")};
    }
    if (file.error() != QFileDevice::NoError || !file.atEnd()) {
        return {.error = QStringLiteral("Nie można odczytać wyniku SRT.")};
    }
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString decoded = decoder(bytes);
    if (decoder.hasError() || decoded.contains(QChar::Null)) {
        return {.error = QStringLiteral("Wynik SRT zawiera nieprawidłowy tekst UTF-8.")};
    }

    auto parsed = storage::Srt::parse(bytes, stop);
    if (!parsed) {
        return {.error = QStringLiteral("Nieprawidłowy wynik SRT. %1").arg(parsed.error)};
    }
    std::ranges::sort(parsed.cues, {}, &core::Cue::startUs);
    core::TimeUs previousEnd = 0;
    TranscriptionResult result;
    for (auto& cue : parsed.cues) {
        checkStop(stop);
        if (cue.startUs < 0 || cue.endUs <= cue.startUs || cue.endUs > duration + whisperTimestampStepUs
            || QString::fromStdString(cue.text).trimmed().isEmpty()) {
            return {.error = QStringLiteral("Wynik zawiera pusty napis lub czas poza zakresem klipu.")};
        }
        cue.endUs = std::min(cue.endUs, duration);
        if (cue.startUs >= cue.endUs) {
            continue; // Po przycięciu napis z zaokrąglonego końca nie ma czasu wyświetlania.
        }
        if (cue.startUs < previousEnd) {
            return {.error = QStringLiteral("Czasy rozpoznanych napisów nakładają się na siebie.")};
        }
        previousEnd = cue.endUs;
        const auto first = std::min<std::size_t>(cue.startUs / activityWindowUs, activity.size());
        const auto last = std::min<std::size_t>((cue.endUs - 1) / activityWindowUs + 1, activity.size());
        if (std::find(activity.begin() + first, activity.begin() + last, true) != activity.begin() + last) {
            cue.startUs += offset;
            cue.endUs += offset;
            result.cues.push_back(std::move(cue));
        }
    }
    if (result.cues.empty()) {
        result.error = QStringLiteral("Nie rozpoznano mowy w wybranym klipie.");
    }
    return result;
}

} // namespace

TranscriptionResult transcribeAudio(core::Profile profile, core::Clip clip, core::Source source,
    const QString& runtimeDirectory, std::stop_token stop, const std::function<void(int)>& progress)
{
    checkStop(stop);
    if (core::streamKindForTrack(clip.track) != core::StreamKind::Audio) {
        return {.error = QStringLiteral("Wybierz klip dźwiękowy do rozpoznania mowy.")};
    }
    if (!core::detail::sameId(clip.sourceId, source.id)) {
        return {.error = QStringLiteral("Przekazane źródło nie odpowiada wybranemu klipowi dźwiękowemu.")};
    }
    const core::PreciseTimeUs start{clip.startUs, clip.startFraction};
    const auto end = core::clipEndTime(clip);
    // Całkowite czasy napisów mieszczą się także w klipie o ułamkowych granicach.
    const auto offset = start.wholeUs + (start.fraction.numerator() != 0);
    const auto duration = end.wholeUs - offset;
    if (duration < 1000) {
        return {.error = QStringLiteral("Wybrany klip jest za krótki do rozpoznania mowy.")};
    }
    if (core::PreciseTimeUs{maxTranscriptionDurationUs, {}} < core::subtractPreciseTime(end, start)) {
        return {.error = QStringLiteral("Wybierz klip z dźwiękiem o długości do 30 minut.")};
    }

    const QDir runtime(runtimeDirectory);
    const auto baseline = runtime.absoluteFilePath(QStringLiteral("whisper-cli.exe"));
    const auto optimized = runtime.absoluteFilePath(QStringLiteral("whisper-cli-avx2.exe"));
    const auto model = runtime.absoluteFilePath(QStringLiteral("ggml-small-q5_1.bin"));
    const auto available = [](const QString& path) {
        const auto checked = media::checkSourceFile(std::filesystem::path(QDir::cleanPath(path).toStdWString()));
        return checked.stamp.has_value();
    };
    if (!available(baseline)) {
        return {.error = QStringLiteral("Brak dostępnego programu whisper/whisper-cli.exe przy pliku EXE.")};
    }
    const auto& program = supportsWhisperAvx2() && available(optimized) ? optimized : baseline;
    if (!available(model)) {
        return {.error = QStringLiteral("Brak dostępnego modelu whisper/ggml-small-q5_1.bin przy pliku EXE.")};
    }
    if (QFileInfo(model).size() > maxModelBytes) {
        return {.error = QStringLiteral("Model Whisper przekracza limit rozmiaru 1 GiB.")};
    }
    const auto configuredTemp = QDir::tempPath();
    const auto tempRoot = localDirectory(configuredTemp) ? QFileInfo(configuredTemp).canonicalFilePath() : QString{};
    if (!localDirectory(tempRoot)) {
        return {.error = QStringLiteral("Rozpoznawanie mowy wymaga lokalnego katalogu tymczasowego.")};
    }
    QTemporaryDir temp(QDir(tempRoot).filePath(QStringLiteral("MontazWhisper-XXXXXX")));
    if (!temp.isValid()) {
        return {.error = QStringLiteral("Nie można utworzyć prywatnego katalogu rozpoznawania mowy.")};
    }

    auto file = media::checkSourceFile(source.path, source.fileStamp, true);
    if (!file.stamp) {
        return {.error = file.error};
    }
    source.fileStamp = file.stamp;
    source.availability = file.availability;
    // Zachowaj mapowanie czasu i obwiednię klipu. Wyciszenie ścieżki oraz
    // przejścia z udziałem sąsiednich klipów należą do miksu całego projektu.
    core::Project isolated;
    isolated.profile = profile;
    isolated.sources.push_back(std::move(source));
    // Original zachowuje zakres I/O i strumień, a bez linku jest samodzielny.
    clip.linkId.reset();
    isolated.clips.push_back(std::move(clip));
    const auto activity = writeClipWav(isolated, start, end, duration,
        temp.filePath(QStringLiteral("audio.wav")), stop, progress);
    file.lease.reset();
    if (std::find(activity.begin(), activity.end(), true) == activity.end()) {
        return {.error = QStringLiteral("Wybrany klip jest cichy. Nie rozpoznano mowy.")};
    }

    const auto modelArgument = whisperModelArgument(model, temp, stop);
    progress(40);
    runWhisper(program, modelArgument, temp.path(), duration, stop, progress);
    auto result = readDraft(temp.filePath(QStringLiteral("wynik.srt")), offset, duration, activity, stop);
    result.sourceStamp = file.stamp;
    return result;
}

} // namespace montaz::audio
