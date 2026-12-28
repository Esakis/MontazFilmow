#include "preview/AudioOutput.h"

#include "media/AvSupport.h"

#include <QAudioDevice>
#include <QAudioSink>
#include <QLoggingCategory>
#include <QMediaDevices>
#include <QThread>
#include <QTimer>

#include <objbase.h>

extern "C" {
#include <libavutil/mathematics.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace montaz::preview {
namespace {

using namespace std::chrono_literals;
using Clock = PlaybackClock::Clock;
using Sample = std::int64_t;
constexpr int mixRate = audio::AudioMixer::sampleRate;
constexpr int mixChannels = audio::AudioMixer::channelCount;
constexpr int mixBlock = 1024;
constexpr int sinkBufferMs = 60;
constexpr int queueMs = 120;
constexpr int prebufferMs = 32;
constexpr int meterWindowMs = 50;
constexpr int clippingHoldMs = 750;
constexpr auto progressTimeout = 750ms;
Q_LOGGING_CATEGORY(audioDrainLog, "montaz.preview.audio.drain", QtWarningMsg)

QString message(const char* polish)
{
    return QString::fromUtf8(polish);
}

QAudioFormat outputFormat(const QAudioDevice& device)
{
    // Na WASAPI używamy formatu preferowanego przez urządzenie. Unikamy
    // drugiego resamplera między raportowaną pojemnością a buforem urządzenia.
    const auto preferred = device.preferredFormat();
    if (preferred.isValid() && device.isFormatSupported(preferred)) {
        return preferred;
    }
    QAudioFormat candidate;
    for (const int rate : {mixRate, 44100, device.minimumSampleRate()}) {
        candidate.setSampleRate(rate);
        for (const auto channels : {QAudioFormat::ChannelConfigStereo, QAudioFormat::ChannelConfigMono}) {
            candidate.setChannelConfig(channels);
            for (const auto sample : {QAudioFormat::Float, QAudioFormat::Int16,
                                      QAudioFormat::Int32, QAudioFormat::UInt8}) {
                candidate.setSampleFormat(sample);
                if (candidate.isValid() && device.isFormatSupported(candidate)) {
                    return candidate;
                }
            }
        }
    }
    return {};
}

AVSampleFormat avFormat(QAudioFormat::SampleFormat format)
{
    switch (format) {
    case QAudioFormat::UInt8: return AV_SAMPLE_FMT_U8;
    case QAudioFormat::Int16: return AV_SAMPLE_FMT_S16;
    case QAudioFormat::Int32: return AV_SAMPLE_FMT_S32;
    case QAudioFormat::Float: return AV_SAMPLE_FMT_FLT;
    default: return AV_SAMPLE_FMT_NONE;
    }
}

void checkAudioConversion(int result, const char* operation)
{
    if (result < 0) {
        throw std::runtime_error(media::avError(operation, result));
    }
}

struct SwrDeleter {
    void operator()(SwrContext* context) const noexcept { swr_free(&context); }
};

class DeviceConverter {
public:
    explicit DeviceConverter(const QAudioFormat& format)
        : bytesPerFrame_(format.bytesPerFrame()), floatOutput_(format.sampleFormat() == QAudioFormat::Float)
    {
        AVChannelLayout input = AV_CHANNEL_LAYOUT_STEREO;
        AVChannelLayout output{};
        const auto channels = static_cast<std::uint64_t>(format.channelConfig()) >> 1;
        if (channels != 0) {
            // Pierwsze 18 kanałów Qt odpowiada masce FFmpeg. Pozostałe kanały
            // zachowują kolejność, z przesunięciem do AV_CHAN_LOW_FREQUENCY_2.
            constexpr auto standardMask = (1ULL << 18) - 1;
            const auto mask = (channels & standardMask)
                | ((channels & ~standardMask) << (AV_CHAN_LOW_FREQUENCY_2 - 18));
            checkAudioConversion(av_channel_layout_from_mask(&output, mask), "Układ kanałów urządzenia");
        } else {
            av_channel_layout_default(&output, format.channelCount());
        }
        SwrContext* converter = nullptr;
        const int result = swr_alloc_set_opts2(&converter, &output, avFormat(format.sampleFormat()),
            format.sampleRate(), &input, AV_SAMPLE_FMT_FLT, mixRate, 0, nullptr);
        converter_.reset(converter);
        av_channel_layout_uninit(&output);
        checkAudioConversion(result, "Ustawianie formatu urządzenia (swr_alloc_set_opts2)");
        checkAudioConversion(swr_init(converter_.get()), "Konfiguracja konwersji urządzenia (swr_init)");
    }

    QByteArray convert(const float* samples, int frames, Sample remaining)
    {
        const int available = swr_get_out_samples(converter_.get(), frames);
        checkAudioConversion(available, "Rozmiar konwersji (swr_get_out_samples)");
        const int capacity = static_cast<int>(std::min<Sample>(available, remaining));
        QByteArray pcm(static_cast<qsizetype>(capacity) * bytesPerFrame_, Qt::Uninitialized);
        auto* output = reinterpret_cast<std::uint8_t*>(pcm.data());
        const auto* input = reinterpret_cast<const std::uint8_t*>(samples);
        const int produced = swr_convert(converter_.get(), &output, capacity, &input, frames);
        checkAudioConversion(produced, "Konwersja próbek do urządzenia (swr_convert)");
        pcm.resize(static_cast<qsizetype>(produced) * bytesPerFrame_);
        if (floatOutput_) {
            for (qsizetype offset = 0; offset < pcm.size(); offset += sizeof(float)) {
                float sample;
                std::memcpy(&sample, pcm.constData() + offset, sizeof sample);
                sample = std::clamp(sample, -1.0f, 1.0f);
                std::memcpy(pcm.data() + offset, &sample, sizeof sample);
            }
        }
        return pcm;
    }

private:
    std::unique_ptr<SwrContext, SwrDeleter> converter_;
    int bytesPerFrame_;
    bool floatOutput_;
};

class DeviceThread final : public QThread {
    void run() override
    {
        // Qt Multimedia 6.8 inicjalizuje COM jako STA na wątku klienta WASAPI.
        // Ustaw ten sam model przed dostępem do urządzeń i uruchom pętlę zdarzeń STA.
        const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        QThread::run();
        if (SUCCEEDED(apartment)) {
            CoUninitialize();
        }
    }
};

struct PcmBlock {
    QByteArray pcm;
    float peakBeforeLimit;
    std::vector<audio::StereoPeak> peaks;
};

void accumulatePeak(audio::StereoPeak& peak, audio::StereoPeak current) noexcept
{
    peak.left = std::max(peak.left, current.left);
    peak.right = std::max(peak.right, current.right);
}

struct Session {
    std::shared_ptr<const core::Project> project;
    std::optional<Sample> lastMixSample;
    std::stop_source cancel;
    AudioOutputDiagnostics info;
    std::deque<PcmBlock> queue;
    qsizetype frontOffset = 0;
    std::deque<audio::StereoPeak> submittedPeaks;
    Sample firstPeakFrame = 0;
    std::optional<Sample> lastClippedFrame;
    bool producerDone = false;
    AudioOutputState producerFailure = AudioOutputState::DecodeError;
    QString producerError;
    std::optional<Clock::time_point> fallbackAt;
};

void logSink(const char* event, const AudioOutputDiagnostics& info, std::uint64_t deviceGeneration)
{
    const auto& sink = info.sink;
    qCDebug(audioDrainLog) << event << "outputState/failure" << static_cast<int>(info.state)
        << static_cast<int>(info.failure)
        << "generation" << info.generation << "deviceGeneration" << deviceGeneration
        << "revision" << info.documentRevision << "rangeUs" << info.startUs << info.endUs
        << "positionUs" << info.positionUs << "format" << info.deviceFormat
        << "state/error" << sink.state << sink.error
        << "buffer/freeBytes" << sink.bufferSizeBytes << sink.freeBytes
        << "capacityFrames" << info.sinkCapacityDeviceFrames << "processedUs" << info.sinkProcessedUs
        << "queued/submitted/played" << info.queuedDeviceFrames << info.submittedDeviceFrames
        << info.playedDeviceFrames << "padding" << sink.submittedPaddingFrames
        << "writeBytes requested/accepted/padding" << sink.requestedWriteBytes
        << sink.acceptedWriteBytes << sink.paddingWrite
        << "partial/zeroPcmWrites" << sink.partialPcmWrites << sink.zeroPcmWrites
        << "invalidFreeReads" << sink.invalidFreeReads;
}

core::TimeUs sessionPositionAt(const Session& session, Clock::time_point now)
{
    const auto& info = session.info;
    if (!session.fallbackAt || now <= *session.fallbackAt) {
        return info.positionUs;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - *session.fallbackAt);
    return info.positionUs + std::min<core::TimeUs>(elapsed.count(), info.endUs - info.positionUs);
}

} // namespace

struct AudioOutput::State {
    void startWorkers();
    void wakeDeviceLocked();
    void stop(bool closing);
    void runProducer();
    void produce(const std::shared_ptr<Session>& session, QAudioFormat format);
    void pump();
    bool openDevice(const QAudioDevice& device);
    void closeDevice();
    void fail(AudioOutputState status, AudioOutputFailure reason, QString notice);
    void updateConsumed();
    AudioOutputFailure submitPcm();

    // Blokada dotyczy tylko poleceń, kolejki i migawek. Żadne wywołanie
    // dekodera ani urządzenia nie odbywa się pod tą blokadą.
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::shared_ptr<Session> desired;
    std::uint64_t generation = 0;
    std::uint64_t deviceGeneration = 0;
    bool closing = false;
    bool wakePosted = false;
    bool forceUnavailable = qEnvironmentVariableIntValue("MONTAZ_AUDIO_NO_DEVICE") == 1;
    bool forceDefaultDeviceChanged = false;

    // Dostęp do poniższych obiektów urządzenia wyłącznie w wątku urządzenia.
    DeviceThread deviceThread;
    QTimer* timer = nullptr; // Usuwany przez wątek urządzenia po wyjściu z pętli.
    std::shared_ptr<Session> active;
    std::unique_ptr<QAudioSink> sink;
    QIODevice* stream = nullptr; // Własność QAudioSink.
    QByteArray deviceId;
    Clock::time_point nextDeviceCheck;
    Clock::time_point lastProgress;
    std::optional<Clock::time_point> writeBlockedSince;
    QByteArray drainSilence;
    std::jthread producer;
};

void AudioOutput::State::startWorkers()
{
    if (timer) {
        return;
    }
    timer = new QTimer;
    timer->setInterval(4);
    timer->setTimerType(Qt::PreciseTimer);
    timer->moveToThread(&deviceThread);
    QObject::connect(timer, &QTimer::timeout, timer, [this] { pump(); });
    QObject::connect(&deviceThread, &QThread::finished, timer, &QObject::deleteLater);
    producer = std::jthread([this] { runProducer(); });
    deviceThread.start();
}

void AudioOutput::State::wakeDeviceLocked()
{
    if (timer && !wakePosted) {
        wakePosted = true;
        QMetaObject::invokeMethod(timer, [this] {
            {
                std::lock_guard lock(mutex);
                wakePosted = false;
            }
            pump();
        }, Qt::QueuedConnection);
    }
}

void AudioOutput::State::stop(bool shutdown)
{
    {
        std::lock_guard lock(mutex);
        if (closing || (!desired && !shutdown)) {
            return;
        }
        closing = shutdown;
        ++generation;
        if (desired) {
            desired->cancel.request_stop();
            desired->queue.clear();
            desired.reset();
        }
        wakeDeviceLocked();
    }
    changed.notify_all();
}

void AudioOutput::State::runProducer()
{
    std::weak_ptr<Session> previous;
    for (;;) {
        std::shared_ptr<Session> next;
        QAudioFormat format;
        {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] {
                return closing || (desired && desired != previous.lock() && desired->info.deviceFormat.isValid()
                                   && !desired->cancel.stop_requested());
            });
            if (closing) {
                return;
            }
            next = desired;
            format = next->info.deviceFormat;
        }
        produce(next, format);
        previous = next;
    }
}

void AudioOutput::State::produce(const std::shared_ptr<Session>& session, QAudioFormat format)
{
    const auto stopToken = session->cancel.get_token();
    const auto firstMixSample = session->info.firstMixSample;
    const auto endUs = session->info.endUs;
    QString error;
    auto failure = AudioOutputState::DecodeError;
    try {
        const core::ProjectEvaluator project(*session->project);
        audio::AudioMixer mixer(project, stopToken);
        const auto last = session->lastMixSample ? std::min(*session->lastMixSample, mixer.endSample())
            : endUs == project.endUs() ? mixer.endSample() : core::sampleIndexAtOrAfter(endUs);
        const auto deviceFrames = av_rescale_rnd(std::max<Sample>(0, last - firstMixSample),
                                                format.sampleRate(), mixRate, AV_ROUND_UP);
        if (deviceFrames < 0) {
            throw std::overflow_error("Zakres próbek urządzenia jest zbyt duży.");
        }
        failure = AudioOutputState::OutputError;
        DeviceConverter converter(format);
        std::array<float, mixBlock * mixChannels> samples{};
        std::array<audio::StereoPeak, mixBlock> peaks{};
        std::deque<audio::StereoPeak> pendingPeaks;
        // Pozycje względem początku odtwarzania, od zera również po seek.
        Sample mixFrameForDevice = 0;
        Sample first = firstMixSample;
        Sample remaining = deviceFrames;
        float pendingPeak = 0.0f;
        int paddingFrames = 0;
        while (remaining > 0 && !stopToken.stop_requested()) {
            int count = static_cast<int>(std::min<Sample>(mixBlock, last - first));
            if (count > 0) {
                failure = AudioOutputState::DecodeError;
                const auto mixed = mixer.readIntoMetered(first, std::span(samples).first(count * mixChannels),
                    std::span(peaks).first(count), stopToken);
                if (mixed.status == audio::AudioReadStatus::Cancelled) {
                    break;
                }
                if (!mixed) {
                    error = message("Nie udało się odczytać dźwięku. Sprawdź pliki źródłowe. ")
                        + QString::fromStdString(mixed.error);
                    break;
                }
                pendingPeak = std::max(pendingPeak, mixed.peakBeforeLimit);
                pendingPeaks.insert(pendingPeaks.end(), peaks.begin(), peaks.begin() + count);
                first += count;
            } else {
                // Podajemy zerowe przedłużenie filtra także dla odcinków
                // krótszych od jego opóźnienia. Zapis kończy się na
                // dokładnej granicy deviceFrames, przed tym przedłużeniem.
                count = mixBlock;
                samples.fill(0.0f);
                paddingFrames += count;
                if (paddingFrames > mixRate) {
                    failure = AudioOutputState::OutputError;
                    throw std::runtime_error("Konwerter nie opróżnił bufora urządzenia.");
                }
            }
            failure = AudioOutputState::OutputError;
            auto pcm = converter.convert(samples.data(), count, remaining);
            if (pcm.isEmpty()) {
                continue;
            }
            const auto frames = pcm.size() / format.bytesPerFrame();
            std::vector<audio::StereoPeak> devicePeaks(static_cast<std::size_t>(frames));
            const auto firstDeviceFrame = deviceFrames - remaining;
            const auto availableMixFrames = first - firstMixSample;
            for (qsizetype i = 0; i < frames; ++i) {
                // Przypisz pomiary, których początki mieszczą się w tej ramce
                // urządzenia. Zaokrąglaj każdą granicę od początku strumienia.
                const auto end = std::min(availableMixFrames, av_rescale_rnd(firstDeviceFrame + i + 1,
                    mixRate, format.sampleRate(), AV_ROUND_UP));
                while (mixFrameForDevice < end) {
                    accumulatePeak(devicePeaks[i], pendingPeaks.front());
                    pendingPeaks.pop_front();
                    ++mixFrameForDevice;
                }
            }
            std::unique_lock lock(mutex);
            if (frames > session->info.queueCapacityDeviceFrames) {
                throw std::runtime_error("Blok konwertera przekracza pojemność kolejki.");
            }
            changed.wait(lock, [&] {
                const auto& info = session->info;
                return stopToken.stop_requested()
                    || frames <= info.queueCapacityDeviceFrames - info.queuedDeviceFrames;
            });
            if (stopToken.stop_requested()) {
                return;
            }
            session->queue.push_back({std::move(pcm), std::exchange(pendingPeak, 0.0f), std::move(devicePeaks)});
            session->info.queuedDeviceFrames += frames;
            remaining -= frames;
        }
    } catch (const std::exception& exception) {
        error = message(failure == AudioOutputState::DecodeError
            ? "Nie udało się przygotować dźwięku. Sprawdź pliki źródłowe. "
            : "Nie udało się przekonwertować dźwięku. Sprawdź urządzenie wyjściowe. ")
            + QString::fromUtf8(exception.what());
    }
    std::lock_guard lock(mutex);
    if (!stopToken.stop_requested()) {
        session->producerDone = true;
        session->producerFailure = failure;
        session->producerError = std::move(error);
    }
}

bool AudioOutput::State::openDevice(const QAudioDevice& device)
{
    const auto format = outputFormat(device);
    if (!format.isValid() || format.sampleRate() < 8000 || format.sampleRate() > 768000
        || format.channelCount() >= QAudioFormat::NChannelPositions) {
        return false;
    }
    sink = std::make_unique<QAudioSink>(device, format);
    sink->setBufferSize(format.bytesForDuration(sinkBufferMs * 1000));
    stream = sink->start();
    const auto state = sink->state();
    const auto error = sink->error();
    const auto size = sink->bufferSize();
    const auto free = stream && (state == QAudio::IdleState || state == QAudio::ActiveState)
        ? sink->bytesFree() : -1;
    {
        std::lock_guard lock(mutex);
        active->info.sink.state = state;
        active->info.sink.error = error;
        active->info.sink.bufferSizeBytes = size;
        active->info.sink.freeBytes = free;
    }
    if (!stream || state == QAudio::StoppedState || error == QAudio::OpenError) {
        return false;
    }
    deviceId = device.id();
    lastProgress = Clock::now();
    writeBlockedSince.reset();
    // W pustym buforze bytesFree odzwierciedla pojemność uzyskaną od
    // WASAPI. Rozmiar z setBufferSize jest tylko żądaniem.
    const auto capacity = free / format.bytesPerFrame();
    if (capacity <= 0) {
        return false;
    }
    {
        std::lock_guard lock(mutex);
        if (active->cancel.stop_requested()) {
            return false;
        }
        auto& info = active->info;
        info.deviceId = deviceId;
        info.deviceFormat = format;
        info.sinkCapacityDeviceFrames = capacity;
        info.queueCapacityDeviceFrames = static_cast<Sample>(format.sampleRate()) * queueMs / 1000;
        deviceGeneration = info.generation;
    }
    changed.notify_all();
    return true;
}

void AudioOutput::State::closeDevice()
{
    stream = nullptr;
    drainSilence.clear();
    if (sink) {
        // stop() może opróżniać dźwięk. reset() odrzuca go przy anulowaniu.
        sink->reset();
        sink.reset();
        std::lock_guard lock(mutex);
        deviceGeneration = 0;
    }
}

void AudioOutput::State::fail(AudioOutputState status, AudioOutputFailure reason, QString notice)
{
    const auto format = sink ? sink->format() : QAudioFormat{};
    const auto sinkState = sink ? sink->state() : QAudio::StoppedState;
    const auto sinkError = sink ? sink->error() : QAudio::NoError;
    std::optional<AudioOutputDiagnostics> failed;
    std::uint64_t failedDeviceGeneration = 0;
    {
        std::lock_guard lock(mutex);
        if (desired == active && !active->cancel.stop_requested()) {
            active->cancel.request_stop();
            active->queue.clear();
            active->frontOffset = 0;
            auto& info = active->info;
            info.generation = ++generation;
            info.state = status;
            info.failure = reason;
            info.sink.state = sinkState;
            info.sink.error = sinkError;
            if (!info.deviceFormat.isValid()) {
                info.deviceFormat = format;
            }
            failed = info;
            failedDeviceGeneration = deviceGeneration;
            info.queuedDeviceFrames = 0;
            info.sinkBufferedDeviceFrames = 0;
            info.notice = std::move(notice);
            active->fallbackAt = Clock::now();
        }
    }
    changed.notify_all();
    if (failed) {
        logSink("failure", *failed, failedDeviceGeneration);
    }
    closeDevice();
    timer->stop();
}

void AudioOutput::State::updateConsumed()
{
    const auto processedUs = sink->processedUSecs();
    const auto freeBytes = sink->bytesFree();
    std::lock_guard lock(mutex);
    auto& info = active->info;
    info.sink.freeBytes = freeBytes;
    info.sinkProcessedUs = processedUs;
    const int bytesPerFrame = info.deviceFormat.bytesPerFrame();
    const Sample freeFrames = freeBytes / bytesPerFrame;
    if (freeBytes < 0 || freeFrames > info.sinkCapacityDeviceFrames) {
        ++info.sink.invalidFreeReads;
        return;
    }
    // W Qt 6.8 na Windows bytesFree bazuje na GetBufferSize i GetCurrentPadding.
    // processedUSecs mierzy wejście Qt. Cisza trafia za PCM projektu w tym samym FIFO.
    const auto submitted = info.submittedDeviceFrames + info.sink.submittedPaddingFrames;
    const auto pending = std::min(submitted, info.sinkCapacityDeviceFrames - freeFrames);
    const auto played = std::min(info.submittedDeviceFrames, submitted - pending);
    if (played > info.playedDeviceFrames) {
        const auto rate = static_cast<Sample>(info.deviceFormat.sampleRate());
        auto& peaks = active->submittedPeaks;
        auto& first = active->firstPeakFrame;
        for (auto frame = info.playedDeviceFrames; frame < played; ++frame) {
            if (peaks[frame - first].clipped()) {
                active->lastClippedFrame = frame;
            }
        }
        const auto window = std::max<Sample>(1, rate * meterWindowMs / 1000);
        while (first < played - window) {
            peaks.pop_front();
            ++first;
        }
        audio::StereoPeak peak;
        for (auto frame = first; frame < played; ++frame) {
            accumulatePeak(peak, peaks[frame - first]);
        }
        info.playedPeakBeforeLimit = peak;
        info.playedClipping = active->lastClippedFrame
            && played - 1 - *active->lastClippedFrame < rate * clippingHoldMs / 1000;
        info.playedDeviceFrames = played;
        const auto elapsed = av_rescale_rnd(played, 1'000'000, info.deviceFormat.sampleRate(), AV_ROUND_DOWN);
        const auto base = std::min(info.endUs - 1, core::sampleStartUs(info.firstMixSample));
        info.positionUs = std::max(info.startUs, base + std::min(elapsed, info.endUs - 1 - base));
        lastProgress = Clock::now();
    }
    info.sinkBufferedDeviceFrames = info.submittedDeviceFrames - info.playedDeviceFrames;
}

AudioOutputFailure AudioOutput::State::submitPcm()
{
    QByteArray pcm;
    qsizetype offset = 0;
    qsizetype count = 0;
    qsizetype silenceSize = 0;
    char silenceByte = 0;
    bool padding = false;
    {
        std::lock_guard lock(mutex);
        if (active->cancel.stop_requested()) {
            writeBlockedSince.reset();
            return AudioOutputFailure::None;
        }
        const auto& info = active->info;
        const int bytesPerFrame = info.deviceFormat.bytesPerFrame();
        const auto target = static_cast<Sample>(info.deviceFormat.sampleRate()) * sinkBufferMs / 1000;
        const auto rawFree = info.sink.freeBytes;
        const auto free = rawFree >= 0 && rawFree / bytesPerFrame <= info.sinkCapacityDeviceFrames
            ? rawFree : 0;
        const auto ahead = info.submittedDeviceFrames - info.playedDeviceFrames;
        auto room = std::max<Sample>(0, target - ahead);
        padding = active->queue.empty();
        if (padding) {
            const auto remaining = target - info.sink.submittedPaddingFrames;
            if (!active->producerDone || ahead == 0 || remaining <= 0) {
                writeBlockedSince.reset();
                return AudioOutputFailure::None;
            }
            // Timer Qt 6.8 może zatrzymać klienta WASAPI przed kolejnym cyklem
            // urządzenia. Cisza za końcem projektu utrzymuje klienta w ruchu,
            // a zapis po przejściu do Idle ponownie uruchamia klienta.
            const auto pending = info.sinkCapacityDeviceFrames
                - std::clamp<Sample>(free / bytesPerFrame, 0, info.sinkCapacityDeviceFrames);
            room = std::min(remaining, std::max<Sample>(0, target - pending));
            silenceSize = static_cast<qsizetype>(target * bytesPerFrame);
            silenceByte = info.deviceFormat.sampleFormat() == QAudioFormat::UInt8 ? char(0x80) : char(0);
            count = static_cast<qsizetype>(room * bytesPerFrame);
        } else {
            const auto preroll = static_cast<Sample>(info.deviceFormat.sampleRate()) * prebufferMs / 1000;
            if (info.submittedDeviceFrames == 0 && !active->producerDone && info.queuedDeviceFrames < preroll) {
                return AudioOutputFailure::None;
            }
            pcm = active->queue.front().pcm;
            offset = active->frontOffset;
            count = std::min(pcm.size() - offset, static_cast<qsizetype>(room * bytesPerFrame));
        }
        count = std::min(count, free);
        count -= count % bytesPerFrame;
    }
    const auto now = Clock::now();
    if (!writeBlockedSince) {
        writeBlockedSince = now;
    }
    if (count <= 0 || active->cancel.stop_requested()) {
        return now - *writeBlockedSince >= progressTimeout
            ? AudioOutputFailure::WriteStalled : AudioOutputFailure::None;
    }
    if (padding && drainSilence.isEmpty()) {
        drainSilence = QByteArray(silenceSize, silenceByte);
    }
    const auto* data = padding ? drainSilence.constData() : pcm.constData() + offset;
    const auto accepted = stream->write(data, count);
    {
        std::lock_guard lock(mutex);
        if (active->cancel.stop_requested()) {
            return AudioOutputFailure::None;
        }
        auto& info = active->info;
        info.sink.requestedWriteBytes = count;
        info.sink.acceptedWriteBytes = accepted;
        info.sink.paddingWrite = padding;
        const int bytesPerFrame = info.deviceFormat.bytesPerFrame();
        if (accepted < 0 || accepted > count || accepted % bytesPerFrame != 0) {
            return AudioOutputFailure::InvalidWrite;
        }
        if (accepted == 0) {
            if (!padding) {
                ++info.sink.zeroPcmWrites;
            }
            return now - *writeBlockedSince >= progressTimeout
                ? AudioOutputFailure::WriteStalled : AudioOutputFailure::None;
        }
        writeBlockedSince.reset();
        const auto frames = accepted / bytesPerFrame;
        if (padding) {
            info.sink.submittedPaddingFrames += frames;
            return AudioOutputFailure::None;
        }
        if (accepted < count) {
            ++info.sink.partialPcmWrites;
        }
        info.lastAcceptedFirstDeviceFrame = info.submittedDeviceFrames;
        info.lastAcceptedPcm = pcm.mid(offset, accepted);
        info.peakBeforeLimit = active->queue.front().peakBeforeLimit;
        const auto& peaks = active->queue.front().peaks;
        const auto begin = peaks.begin() + offset / bytesPerFrame;
        active->submittedPeaks.insert(active->submittedPeaks.end(), begin, begin + frames);
        if (info.playedDeviceFrames == info.submittedDeviceFrames) {
            lastProgress = Clock::now();
        }
        info.submittedDeviceFrames += frames;
        info.sinkBufferedDeviceFrames += frames;
        info.queuedDeviceFrames -= frames;
        active->frontOffset += accepted;
        if (active->frontOffset == pcm.size()) {
            active->queue.pop_front();
            active->frontOffset = 0;
        }
        info.state = AudioOutputState::Playing;
    }
    changed.notify_one();
    return AudioOutputFailure::None;
}

void AudioOutput::State::pump()
{
    std::shared_ptr<Session> next;
    bool shutdown = false;
    bool unavailable = false;
    bool defaultDeviceChanged = false;
    {
        std::lock_guard lock(mutex);
        next = desired;
        shutdown = closing;
        unavailable = forceUnavailable;
        defaultDeviceChanged = forceDefaultDeviceChanged;
    }
    if (active != next) {
        closeDevice();
        active = std::move(next);
        if (active && !active->cancel.stop_requested()) {
            const auto device = unavailable ? QAudioDevice{} : QMediaDevices::defaultAudioOutput();
            if (device.isNull()) {
                fail(AudioOutputState::NoDevice,
                     unavailable ? AudioOutputFailure::ForcedUnavailable : AudioOutputFailure::NoDevice,
                     message("Brak urządzenia audio. Film gra bez dźwięku."));
                return;
            }
            if (!openDevice(device)) {
                fail(AudioOutputState::OutputError, AudioOutputFailure::OpenDevice,
                     message("Błąd wyjścia audio. Sprawdź urządzenie."));
                return;
            }
            nextDeviceCheck = Clock::now() + 100ms;
            timer->start();
        }
    }
    if (!sink || !active || active->cancel.stop_requested()) {
        closeDevice();
        timer->stop();
        if (shutdown) {
            deviceThread.quit();
        }
        return;
    }

    const auto now = Clock::now();
    const auto deviceState = sink->state();
    const auto error = sink->error();
    const auto deviceLost = [this](AudioOutputFailure reason) {
        fail(AudioOutputState::DeviceLost, reason, message("Utracono wyjście audio. Wznów odtwarzanie."));
    };
    if (deviceState == QAudio::StoppedState || deviceState == QAudio::SuspendedState
        || (error != QAudio::NoError && error != QAudio::UnderrunError)) {
        const auto reason = deviceState == QAudio::StoppedState ? AudioOutputFailure::SinkStopped
            : deviceState == QAudio::SuspendedState ? AudioOutputFailure::SinkSuspended
            : AudioOutputFailure::SinkError;
        deviceLost(reason);
        return;
    }
    updateConsumed();
    if (unavailable || now >= nextDeviceCheck) {
        nextDeviceCheck = now + 100ms;
        const auto defaultDeviceId = unavailable ? QByteArray{}
            : defaultDeviceChanged ? deviceId + '\0' : QMediaDevices::defaultAudioOutput().id();
        if (unavailable || defaultDeviceId != deviceId) {
            deviceLost(unavailable ? AudioOutputFailure::ForcedUnavailable : AudioOutputFailure::DefaultDeviceChanged);
            return;
        }
    }

    bool drained = false;
    bool stalled = false;
    std::optional<AudioOutputDiagnostics> drainSnapshot;
    std::uint64_t drainDeviceGeneration = 0;
    QString producerError;
    AudioOutputState producerFailure{};
    {
        std::lock_guard lock(mutex);
        if (active->cancel.stop_requested()) {
            return;
        }
        auto& info = active->info;
        info.sink.state = deviceState;
        info.sink.error = error;
        const bool outstanding = info.playedDeviceFrames < info.submittedDeviceFrames;
        stalled = outstanding && now - lastProgress > progressTimeout;
        if (active->producerDone && active->queue.empty()) {
            const bool enteringDrain = info.state != AudioOutputState::Draining;
            info.state = AudioOutputState::Draining;
            drained = !outstanding;
            producerError = active->producerError;
            producerFailure = active->producerFailure;
            if (drained && producerError.isEmpty()) {
                info.state = AudioOutputState::Finished;
                info.positionUs = info.endUs;
                info.sinkBufferedDeviceFrames = 0;
            }
            if (enteringDrain || (drained && producerError.isEmpty())) {
                drainSnapshot = info;
                drainDeviceGeneration = deviceGeneration;
            }
        }
    }
    if (drainSnapshot) {
        logSink(drained && producerError.isEmpty() ? "finished" : "draining",
                *drainSnapshot, drainDeviceGeneration);
    }
    if (drained) {
        if (!producerError.isEmpty()) {
            fail(producerFailure, AudioOutputFailure::Producer, std::move(producerError));
        } else {
            closeDevice();
            timer->stop();
        }
        return;
    }
    const auto failure = stalled ? AudioOutputFailure::PlaybackStalled : submitPcm();
    if (failure != AudioOutputFailure::None) {
        deviceLost(failure);
    }
}

AudioOutput::AudioOutput() : state_(std::make_unique<State>()) {}

AudioOutput::~AudioOutput()
{
    shutdown();
    state_->deviceThread.wait();
    if (state_->producer.joinable()) {
        state_->producer.join();
    }
}

void AudioOutput::start(std::shared_ptr<const core::Project> project, std::uint64_t revision,
                        core::TimeUs startUs, core::TimeUs endUs)
{
    startSession(std::move(project), revision, {startUs, {}}, {endUs, {}}, false);
}

void AudioOutput::startRange(std::shared_ptr<const core::Project> project, std::uint64_t revision,
                             core::PreciseTimeUs from, core::PreciseTimeUs to)
{
    startSession(std::move(project), revision, from, to, true);
}

void AudioOutput::startSession(std::shared_ptr<const core::Project> project, std::uint64_t revision,
                               core::PreciseTimeUs from, core::PreciseTimeUs to, bool exactEnd)
{
    if (!project || from.wholeUs < 0 || to.wholeUs <= from.wholeUs) {
        stop();
        return;
    }
    auto session = std::make_shared<Session>();
    session->project = std::move(project);
    auto& info = session->info;
    info.state = AudioOutputState::Starting;
    info.documentRevision = revision;
    info.startUs = info.positionUs = from.wholeUs;
    info.endUs = to.wholeUs;
    info.firstMixSample = core::sampleIndexAtOrAfter(from);
    if (exactEnd) {
        session->lastMixSample = core::sampleIndexAtOrAfter(to);
    }
    {
        std::lock_guard lock(state_->mutex);
        if (state_->closing) {
            return;
        }
        state_->startWorkers();
        if (state_->desired) {
            state_->desired->cancel.request_stop();
            state_->desired->queue.clear();
        }
        info.generation = ++state_->generation;
        state_->desired = std::move(session);
        state_->wakeDeviceLocked();
    }
    state_->changed.notify_all();
}

void AudioOutput::stop()
{
    state_->stop(false);
}

void AudioOutput::shutdown()
{
    state_->stop(true);
}

void AudioOutput::setDeviceUnavailableForTesting(bool unavailable)
{
    {
        std::lock_guard lock(state_->mutex);
        if (state_->closing) {
            return;
        }
        state_->forceUnavailable = unavailable;
        state_->wakeDeviceLocked();
    }
}

void AudioOutput::setDefaultDeviceChangedForTesting(bool changed)
{
    std::lock_guard lock(state_->mutex);
    if (state_->closing) {
        return;
    }
    state_->forceDefaultDeviceChanged = changed;
}

AudioOutputDiagnostics AudioOutput::diagnostics() const
{
    const auto now = Clock::now();
    std::lock_guard lock(state_->mutex);
    if (!state_->desired) {
        return {.generation = state_->generation, .deviceGeneration = state_->deviceGeneration};
    }
    auto result = state_->desired->info;
    result.deviceGeneration = state_->deviceGeneration;
    result.positionUs = sessionPositionAt(*state_->desired, now);
    return result;
}

core::TimeUs AudioOutput::positionAt(TimePoint now) const
{
    std::lock_guard lock(state_->mutex);
    return state_->desired ? sessionPositionAt(*state_->desired, now) : 0;
}

} // namespace montaz::preview
