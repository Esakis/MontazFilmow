#pragma once

#include "audio/AudioMixer.h"
#include "core/Project.h"
#include "preview/PlaybackClock.h"

#include <QAudio>
#include <QAudioFormat>
#include <QByteArray>
#include <QString>

#include <memory>

namespace montaz::preview {

enum class AudioOutputState {
    Stopped, Starting, Playing, Draining, Finished, NoDevice, DeviceLost, OutputError, DecodeError
};

enum class AudioOutputFailure {
    None, NoDevice, OpenDevice, SinkStopped, SinkSuspended, SinkError,
    DefaultDeviceChanged, ForcedUnavailable, InvalidWrite, WriteStalled, PlaybackStalled, Producer
};

struct AudioSinkDiagnostics {
    QAudio::State state = QAudio::StoppedState;
    QAudio::Error error = QAudio::NoError;
    qsizetype bufferSizeBytes = 0;
    qsizetype freeBytes = -1;
    qint64 requestedWriteBytes = 0;
    qint64 acceptedWriteBytes = 0;
    bool paddingWrite = false;
    std::uint64_t partialPcmWrites = 0;
    std::uint64_t zeroPcmWrites = 0;
    std::uint64_t invalidFreeReads = 0;
    std::int64_t submittedPaddingFrames = 0;
};

struct AudioOutputDiagnostics {
    AudioOutputState state = AudioOutputState::Stopped;
    std::uint64_t generation = 0;
    // Generacja otwartego wyjścia. Zero potwierdza zamknięcie. Po utracie
    // liczniki przyjętych i odegranych ramek opisują zakończony strumień.
    std::uint64_t deviceGeneration = 0;
    std::uint64_t documentRevision = 0;
    QAudioFormat deviceFormat;
    QByteArray deviceId;
    core::TimeUs startUs = 0;
    core::TimeUs endUs = 0;
    core::TimeUs positionUs = 0;
    std::int64_t firstMixSample = 0;
    std::int64_t submittedDeviceFrames = 0;
    std::int64_t playedDeviceFrames = 0;
    std::int64_t queuedDeviceFrames = 0;
    std::int64_t queueCapacityDeviceFrames = 0;
    std::int64_t sinkBufferedDeviceFrames = 0;
    std::int64_t sinkCapacityDeviceFrames = 0;
    core::TimeUs sinkProcessedUs = 0;
    AudioOutputFailure failure = AudioOutputFailure::None;
    // Ostatni pomiar wyjścia przed jego zamknięciem, łącznie z ciszą drenażu.
    AudioSinkDiagnostics sink;
    // Szczyt bloku ostatnio przyjętego przez wyjście, używany w diagnostyce bufora.
    float peakBeforeLimit = 0.0f;
    // Ostatni zapis PCM projektu przyjęty przez QAudioSink, w deviceFormat.
    std::int64_t lastAcceptedFirstDeviceFrame = 0;
    QByteArray lastAcceptedPcm;
    QString notice;
    // Szczyt przed ograniczeniem, z ostatnich 50 ms odtworzonego PCM.
    audio::StereoPeak playedPeakBeforeLimit;
    // Wygasa po 750 ms odtworzonego PCM od ostatniego przesteru.
    bool playedClipping = false;
};

// Wywołania z wątku właściciela. Migawki diagnostyczne są ograniczone pamięciowo.
class AudioOutput {
public:
    using TimePoint = PlaybackClock::TimePoint;

    AudioOutput();
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // Czasy odnoszą się do osi migawki, również przy odsłuchu źródła.
    void start(std::shared_ptr<const core::Project> project, std::uint64_t documentRevision,
               core::TimeUs startUs, core::TimeUs endUs);
    void startRange(std::shared_ptr<const core::Project> project, std::uint64_t documentRevision,
                    core::PreciseTimeUs from, core::PreciseTimeUs to);
    void stop();
    void shutdown();

    // W trakcie sesji symuluje utratę urządzenia. Obowiązuje także przy następnych startach.
    // Wyłączenie wymuszenia pozwala otworzyć urządzenie przy kolejnym starcie.
    void setDeviceUnavailableForTesting(bool unavailable);
    // Overrides the ID compared during periodic checks of the active sink.
    void setDefaultDeviceChangedForTesting(bool changed);

    [[nodiscard]] AudioOutputDiagnostics diagnostics() const;
    [[nodiscard]] core::TimeUs positionAt(TimePoint now) const;

private:
    void startSession(std::shared_ptr<const core::Project> project, std::uint64_t documentRevision,
        core::PreciseTimeUs from, core::PreciseTimeUs to, bool exactEnd);
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace montaz::preview
