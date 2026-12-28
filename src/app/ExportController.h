#pragma once

#include "app/EditorController.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration/qqmlintegration.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace montaz::exporting { struct ExportPlan; struct EncoderReport; enum class VideoEncodeRoute; }

namespace montaz::app {

class ExportController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QUrl destination READ destination NOTIFY changed)
    Q_PROPERTY(QUrl srtDestination READ srtDestination NOTIFY changed)
    Q_PROPERTY(QString videoPlan READ videoPlan NOTIFY changed)
    Q_PROPERTY(QString audioPlan READ audioPlan NOTIFY changed)
    Q_PROPERTY(QString exportMode READ exportMode NOTIFY changed)
    Q_PROPERTY(QString fallbackReason READ fallbackReason NOTIFY changed)
    Q_PROPERTY(QString details READ details NOTIFY changed)
    Q_PROPERTY(EncoderChoice encoderChoice READ encoderChoice WRITE setEncoderChoice NOTIFY encoderChoiceChanged)
    Q_PROPERTY(CodecChoice codecChoice READ codecChoice WRITE setCodecChoice NOTIFY codecChoiceChanged)
    Q_PROPERTY(bool separateSrt READ separateSrt WRITE setSeparateSrt NOTIFY separateSrtChanged)
    Q_PROPERTY(CaptionChoice captionMode READ captionMode WRITE setCaptionMode NOTIFY captionModeChanged)
    Q_PROPERTY(QString videoEncoderName READ videoEncoderName NOTIFY changed)
    Q_PROPERTY(QString videoEncoderParameters READ videoEncoderParameters NOTIFY changed)
    Q_PROPERTY(QString videoGpuReport READ videoGpuReport NOTIFY changed)
    Q_PROPERTY(QString encoderFallbackReason READ encoderFallbackReason NOTIFY changed)
    Q_PROPERTY(QVariantList queueItems READ queueItems NOTIFY queueChanged)
    Q_PROPERTY(bool queueRunning READ queueRunning NOTIFY queueChanged)
    Q_PROPERTY(QString queueError READ queueError NOTIFY queueChanged)
    Q_PROPERTY(int queueLimit READ queueLimit CONSTANT)

public:
    enum State { Idle, Rendering, Verifying, Cancelling, Succeeded, Failed, Cancelled };
    Q_ENUM(State)
    enum EncoderChoice { Auto, Nvidia, Cpu, NvidiaD3D11 };
    Q_ENUM(EncoderChoice)
    enum CodecChoice { H264, Hevc, Av1, HevcHdr };
    Q_ENUM(CodecChoice)
    enum CaptionChoice { BurnIn, SeparateSrt, Omit };
    Q_ENUM(CaptionChoice)

    explicit ExportController(QObject* parent = nullptr);
    ~ExportController() override;

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool busy() const noexcept;
    [[nodiscard]] int progress() const noexcept { return progress_; }
    [[nodiscard]] QString message() const { return message_; }
    [[nodiscard]] QUrl destination() const { return destination_; }
    [[nodiscard]] QUrl srtDestination() const { return srtDestination_; }
    [[nodiscard]] QString videoPlan() const { return videoPlan_; }
    [[nodiscard]] QString audioPlan() const { return audioPlan_; }
    [[nodiscard]] QString exportMode() const { return exportMode_; }
    [[nodiscard]] QString fallbackReason() const { return fallbackReason_; }
    [[nodiscard]] QString details() const { return details_; }
    [[nodiscard]] EncoderChoice encoderChoice() const noexcept { return encoderChoice_; }
    void setEncoderChoice(EncoderChoice choice);
    [[nodiscard]] CodecChoice codecChoice() const noexcept { return codecChoice_; }
    void setCodecChoice(CodecChoice choice);
    [[nodiscard]] bool separateSrt() const noexcept { return captionMode_ == SeparateSrt; }
    void setSeparateSrt(bool enabled);
    [[nodiscard]] CaptionChoice captionMode() const noexcept { return captionMode_; }
    void setCaptionMode(CaptionChoice mode);
    [[nodiscard]] QString videoEncoderName() const { return videoEncoderName_; }
    [[nodiscard]] QString videoEncoderParameters() const { return videoEncoderParameters_; }
    [[nodiscard]] QString videoGpuReport() const { return videoGpuReport_; }
    [[nodiscard]] QString encoderFallbackReason() const { return encoderFallbackReason_; }
    // Wynik bieżącego zadania dostępny po zatwierdzeniu pliku.
    [[nodiscard]] const std::optional<diagnostics::ExportMetrics>& exportMetrics() const noexcept
    {
        return exportMetrics_;
    }

    // Wywołania należą do wątku właściciela. start kopiuje dokument w chwili
    // wywołania. Opcjonalny URL chroni plik projektu przed nadpisaniem.
    Q_INVOKABLE bool start(EditorController* editor, const QUrl& destination,
                           const QUrl& projectFile = QUrl());
    Q_INVOKABLE bool startWithRecovery(EditorController* editor, const QUrl& destination,
                                       const QUrl& projectFile, const QUrl& recoveryFile);
    // Starsze wywołanie C++ korzysta z kodera CPU. Przeciążenie przyjmuje
    // jawny wybór kodera dla przekazanej migawki.
    bool startSnapshot(core::Project project, const QUrl& destination,
                       const QUrl& projectFile = QUrl());
    bool startSnapshot(core::Project project, const QUrl& destination,
                       const QUrl& projectFile, EncoderChoice choice);
    Q_INVOKABLE void cancel();

    [[nodiscard]] QVariantList queueItems() const;
    [[nodiscard]] bool queueRunning() const noexcept { return queueRunning_; }
    [[nodiscard]] QString queueError() const { return queueError_; }
    [[nodiscard]] int queueLimit() const noexcept { return 32; }
    void appendQueueDestinations(std::vector<QString>& paths) const;
    Q_INVOKABLE bool enqueue(EditorController* editor, const QUrl& destination,
                             const QUrl& projectFile, const QUrl& recoveryFile);
    Q_INVOKABLE void startQueue();
    Q_INVOKABLE void pauseQueue();
    Q_INVOKABLE void cancelQueue();
    Q_INVOKABLE void cancelCurrent();
    Q_INVOKABLE bool removeQueued(int row);
    Q_INVOKABLE bool moveQueued(int from, int to);
    Q_INVOKABLE void clearFinished();

signals:
    void changed();
    void encoderChoiceChanged();
    void codecChoiceChanged();
    void separateSrtChanged();
    void captionModeChanged();
    void queueChanged();

private:
    struct Choices {
        EncoderChoice encoder;
        CodecChoice codec;
        CaptionChoice captions;
    };
    using Paths = std::vector<std::filesystem::path>;
    struct QueueItem {
        int id;
        QUrl destination;
        Choices choices;
        State state = Idle;
        int progress = 0;
        QString message;
        std::optional<core::Project> snapshot;
        QSet<QString> unconfirmedSources;
        Paths protectedPaths;
    };

    bool startProtectedSnapshot(core::Project project, const QUrl& destination,
                                 const QUrl& projectFile, const QUrl& recoveryFile, EncoderChoice choice,
                                 bool verifyUnconfirmedSources = false);
    bool startRender(core::Project project, const QUrl& destination,
        const QUrl& projectFile, const QUrl& recoveryFile, Choices choices,
        bool verifyUnconfirmedSources, const Paths& queueProtection = {}, QSet<QString> unconfirmedSources = {});
    [[nodiscard]] QString destinationError(const QUrl& destination, const QUrl& projectFile,
                                           const QUrl& recoveryFile) const;
    [[nodiscard]] QueueItem* currentQueued();
    [[nodiscard]] bool hasPending() const;
    [[nodiscard]] bool isPendingRow(int row) const;
    void checkQueueConflicts(const Paths& targets, const Paths& protectedPaths);
    void scheduleNext();
    void startNext();
    void reportChanged();
    void resetReport(const QUrl& destination);
    void setPlan(const exporting::ExportPlan& plan, const std::string& fallback, CodecChoice codec);
    void setEncoderReport(const exporting::EncoderReport& report);
    void finish(State state, QString message, QString details = {});

    State state_ = Idle;
    int progress_ = 0;
    QString message_;
    QString videoPlan_;
    QString audioPlan_;
    QString exportMode_;
    QString fallbackReason_;
    QString details_;
    EncoderChoice encoderChoice_ = Auto;
    CodecChoice codecChoice_ = H264;
    CaptionChoice captionMode_ = BurnIn;
    exporting::VideoEncodeRoute videoEncoderRoute_{};
    QString videoEncoderName_;
    QString videoEncoderParameters_;
    QString videoGpuReport_;
    QString encoderFallbackReason_;
    std::optional<diagnostics::ExportMetrics> exportMetrics_;
    QUrl destination_;
    QUrl srtDestination_;
    std::uint64_t generation_ = 0;
    std::vector<QueueItem> queue_;
    Paths immediateProtection_;
    bool queueRunning_ = false;
    QString queueError_;
    int nextQueueId_ = 0;
    std::jthread worker_;
};

} // namespace montaz::app
