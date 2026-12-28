#include "app/ExportController.h"

#include "core/Validate.h"
#include "export/OutputTransaction.h"
#include "export/VerifyOutput.h"
#include "media/SourceFile.h"

#include <QFileInfo>
#include <QMetaObject>
#include <QVariantMap>

#include <Windows.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace montaz::app {
namespace {

exporting::VideoCodec toVideoCodec(ExportController::CodecChoice choice)
{
    switch (choice) {
    case ExportController::H264: return exporting::VideoCodec::H264;
    case ExportController::Hevc:
    case ExportController::HevcHdr: return exporting::VideoCodec::Hevc;
    case ExportController::Av1: return exporting::VideoCodec::Av1;
    }
    throw std::invalid_argument("Nieobsługiwany kodek obrazu.");
}

QString codecLabel(ExportController::CodecChoice choice)
{
    return choice == ExportController::HevcHdr ? QStringLiteral("HEVC HDR")
        : QString::fromLatin1(exporting::videoCodecName(toVideoCodec(choice)));
}

QString errorDetails(const std::exception& error)
{
    auto details = QString::fromUtf8(error.what());
    try {
        std::rethrow_if_nested(error);
    } catch (const std::exception& cause) {
        details += QLatin1Char('\n');
        details += errorDetails(cause);
    }
    return details;
}

using Paths = std::vector<std::filesystem::path>;

std::filesystem::path localPath(const QUrl& url)
{
    return std::filesystem::path(url.toLocalFile().toStdWString());
}

Paths outputPaths(const QUrl& destination, ExportController::CaptionChoice captions)
{
    Paths paths{localPath(destination)};
    if (captions == ExportController::SeparateSrt) {
        auto srt = paths.front();
        paths.push_back(srt.replace_extension(L".srt"));
    }
    return paths;
}

Paths projectPaths(const core::Project& project, const QUrl& projectFile, const QUrl& recoveryFile)
{
    Paths paths;
    for (const auto& source : project.sources) {
        paths.push_back(source.path);
    }
    if (!projectFile.isEmpty()) {
        paths.push_back(localPath(projectFile));
    }
    if (!recoveryFile.isEmpty()) {
        paths.push_back(localPath(recoveryFile));
    }
    return paths;
}

QSet<QString> usedSources(const core::Project& snapshot)
{
    QSet<QString> used;
    for (const auto lane : snapshot.clipLanes()) {
        for (const auto& clip : lane) {
            used.insert(QString::fromStdString(clip.sourceId).toLower());
        }
    }
    return used;
}

QString queueStateName(ExportController::State state)
{
    switch (state) {
    case ExportController::Idle: return QStringLiteral("pending");
    case ExportController::Succeeded: return QStringLiteral("succeeded");
    case ExportController::Failed: return QStringLiteral("failed");
    case ExportController::Cancelled: return QStringLiteral("cancelled");
    default: return QStringLiteral("running");
    }
}

bool finished(ExportController::State state)
{
    return state == ExportController::Succeeded || state == ExportController::Failed
        || state == ExportController::Cancelled;
}

} // namespace

ExportController::ExportController(QObject* parent) : QObject(parent) {}

ExportController::~ExportController()
{
    // Awaryjna ścieżka przy zniszczeniu obiektu poza onClosing okna.
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

bool ExportController::busy() const noexcept
{
    return state_ == Rendering || state_ == Verifying || state_ == Cancelling;
}

void ExportController::setEncoderChoice(EncoderChoice choice)
{
    if ((busy() && !currentQueued()) || choice == encoderChoice_) {
        return;
    }
    encoderChoice_ = choice;
    emit encoderChoiceChanged();
}

void ExportController::setCodecChoice(CodecChoice choice)
{
    if ((busy() && !currentQueued()) || choice == codecChoice_
        || (choice != H264 && choice != Hevc && choice != Av1 && choice != HevcHdr)) {
        return;
    }
    codecChoice_ = choice;
    emit codecChoiceChanged();
}

void ExportController::setSeparateSrt(bool enabled)
{
    if (enabled != separateSrt()) {
        setCaptionMode(enabled ? SeparateSrt : BurnIn);
    }
}

void ExportController::setCaptionMode(CaptionChoice mode)
{
    if ((busy() && !currentQueued()) || mode == captionMode_ || (mode != BurnIn && mode != SeparateSrt && mode != Omit)) {
        return;
    }
    const bool wasSeparate = separateSrt();
    captionMode_ = mode;
    emit captionModeChanged();
    if (wasSeparate != separateSrt()) {
        emit separateSrtChanged();
    }
}

bool ExportController::start(EditorController* editor, const QUrl& destination, const QUrl& projectFile)
{
    return startWithRecovery(editor, destination, projectFile, {});
}

bool ExportController::startWithRecovery(EditorController* editor, const QUrl& destination,
                                         const QUrl& projectFile, const QUrl& recoveryFile)
{
    if (busy() || queueRunning_) {
        return false;
    }
    if (!editor) {
        resetReport(destination);
        finish(Failed, tr("Nie można rozpocząć eksportu. Brakuje otwartego projektu."));
        return false;
    }
    if (editor->relinking()) {
        resetReport(destination);
        finish(Failed, tr("Poczekaj na zakończenie sprawdzania wskazanego pliku."));
        return false;
    }
    return startProtectedSnapshot(editor->exportSnapshot(), destination, projectFile, recoveryFile, encoderChoice_,
                                  editor->checkingSources());
}

bool ExportController::startSnapshot(core::Project project, const QUrl& destination, const QUrl& projectFile)
{
    return startSnapshot(std::move(project), destination, projectFile, Cpu);
}

bool ExportController::startSnapshot(core::Project project, const QUrl& destination,
                                     const QUrl& projectFile, EncoderChoice choice)
{
    return startProtectedSnapshot(std::move(project), destination, projectFile, {}, choice);
}

bool ExportController::startProtectedSnapshot(core::Project project, const QUrl& destination,
                                               const QUrl& projectFile, const QUrl& recoveryFile,
                                               EncoderChoice choice, bool verifyUnconfirmedSources)
{
    if (busy() || queueRunning_) {
        return false;
    }
    return startRender(std::move(project), destination, projectFile, recoveryFile,
                       {choice, codecChoice_, captionMode_}, verifyUnconfirmedSources);
}

QString ExportController::destinationError(const QUrl& destination, const QUrl& projectFile,
                                           const QUrl& recoveryFile) const
{
    if (!destination.isLocalFile() || !destination.fileName().endsWith(QStringLiteral(".mp4"),
                                                                       Qt::CaseInsensitive)) {
        return tr("Wybierz nową nazwę pliku z rozszerzeniem .mp4 na lokalnym dysku.");
    }
    if (!projectFile.isEmpty() && !projectFile.isLocalFile()) {
        return tr("Nie można zabezpieczyć pliku projektu. Wskaż jego lokalną ścieżkę.");
    }
    if (!recoveryFile.isEmpty() && !recoveryFile.isLocalFile()) {
        return tr("Nie można zabezpieczyć pliku odzyskiwania. Sprawdź jego lokalizację.");
    }
    return {};
}

bool ExportController::startRender(core::Project project, const QUrl& destination,
    const QUrl& projectFile, const QUrl& recoveryFile, Choices choices, bool verifyUnconfirmedSources,
    const Paths& queueProtection, QSet<QString> unconfirmedSources)
{
    resetReport(destination);
    const bool queued = currentQueued() != nullptr;
    if (const auto error = destinationError(destination, projectFile, recoveryFile); !error.isEmpty()) {
        finish(Failed, error);
        return false;
    }
    try {
        if (!queued) {
            immediateProtection_ = projectPaths(project, projectFile, recoveryFile);
            if (hasPending()) {
                checkQueueConflicts(outputPaths(destination, choices.captions), immediateProtection_);
            }
        }
    } catch (const std::exception& error) {
        finish(Failed, tr("Nie można rozpocząć eksportu. %1").arg(QString::fromUtf8(error.what())));
        return false;
    }
    try {
        worker_ = std::jthread([this, snapshot = std::move(project), destination, projectFile, recoveryFile,
                                choice = choices.encoder, captionMode = choices.captions, codecChoice = choices.codec,
                                verifyUnconfirmedSources, queued, protectedPaths = queueProtection,
                                unconfirmedSources = std::move(unconfirmedSources),
                                generation = generation_]
                               (std::stop_token stop) mutable {
            State outcome = Failed;
            QString notice;
            QString details;
            std::optional<exporting::RenderResult> committed;
            bool verificationFailed = false;
            try {
                if (const auto validation = core::validateForExport(snapshot); !validation) {
                    throw media::SourceFileError(validation.error);
                }
                if (verifyUnconfirmedSources || !unconfirmedSources.isEmpty()) {
                    const auto used = queued ? unconfirmedSources : usedSources(snapshot);
                    for (auto& source : snapshot.sources) {
                        if ((queued || !source.fileStamp) && used.contains(QString::fromStdString(source.id).toLower())) {
                            const auto file = queued ? media::checkSourceFile(source.path, source.fileStamp, true)
                                                     : media::SourceFile{};
                            if (queued && !file.lease) {
                                throw media::SourceFileError(file.error.toStdString());
                            }
                            const auto check = storage::Relink::inspect(snapshot, source.id, source.path, stop,
                                                                        storage::Relink::Mode::Existing);
                            if (!check) {
                                throw media::SourceFileError(check.error.toStdString());
                            }
                            if (queued && check.stamp != source.fileStamp) {
                                throw media::SourceFileError(tr("Plik źródła „%1” został zmieniony od dodania zadania.")
                                    .arg(QString::fromStdWString(source.path.native())).toStdString());
                            }
                            source.fileStamp = check.stamp;
                        }
                    }
                }
                const auto profile = snapshot.profile;
                exporting::RenderSettings settings;
                exporting::OutputOptions outputOptions;
                outputOptions.allowMissingProtectedParents = queued;
                settings.srtOutputOptions.allowMissingProtectedParents = queued;
                settings.mode = exporting::RenderMode::Automatic;
                settings.encoder.codec = toVideoCodec(codecChoice);
                settings.preserveHdr = codecChoice == HevcHdr;
                switch (captionMode) {
                case BurnIn: settings.captions = exporting::CaptionMode::BurnIn; break;
                case SeparateSrt: settings.captions = exporting::CaptionMode::SeparateSrt; break;
                case Omit: settings.captions = exporting::CaptionMode::Omit; break;
                }
                switch (choice) {
                case Auto: settings.encoder.preference = exporting::EncoderPreference::Auto; break;
                case Nvidia: settings.encoder.preference = exporting::EncoderPreference::Nvidia; break;
                case Cpu: settings.encoder.preference = exporting::EncoderPreference::Cpu; break;
                case NvidiaD3D11:
                    settings.mode = exporting::RenderMode::FullRender;
                    settings.encoder.preference = exporting::EncoderPreference::Nvidia;
                    settings.tryD3D11Nvenc = true;
                    break;
                }
                const exporting::RenderJob job(std::move(snapshot),
                                               std::move(settings));
                const auto target = localPath(destination);
                const auto success = captionMode == SeparateSrt
                    ? tr("Zapisano film i osobne napisy SRT w tym samym katalogu.")
                    : tr("Zapisano film w „%1”.").arg(destination.toLocalFile());
                if (!projectFile.isEmpty()) {
                    protectedPaths.emplace_back(projectFile.toLocalFile().toStdWString());
                }
                if (!recoveryFile.isEmpty() && QFileInfo::exists(QFileInfo(recoveryFile.toLocalFile()).absolutePath())) {
                    protectedPaths.emplace_back(recoveryFile.toLocalFile().toStdWString());
                }
                const auto verify = [this, generation, &profile, stop, &verificationFailed]
                    (const auto& path, const auto& expected) {
                    QMetaObject::invokeMethod(this, [this, generation] {
                        if (generation == generation_ && state_ == Rendering) {
                            state_ = Verifying;
                            message_ = tr("Sprawdzanie zapisanego obrazu i dźwięku…");
                            reportChanged();
                        }
                    }, Qt::QueuedConnection);
                    try {
                        const bool valid = exporting::verifyOutput(path, profile, expected, stop);
                        verificationFailed = !valid;
                        return valid;
                    } catch (...) {
                        verificationFailed = true;
                        throw;
                    }
                };
                const auto report = [this, generation](int percent) {
                    // Sukces, 100% i zwolnienie trybu eksportu publikujemy razem.
                    if (percent > 0 && percent < 100) {
                        QMetaObject::invokeMethod(this, [this, generation, percent] {
                            if (generation == generation_ && state_ == Rendering) {
                                progress_ = percent;
                                reportChanged();
                            }
                        }, Qt::QueuedConnection);
                    }
                };
                exporting::ExportPlan currentPlan;
                std::string copyFallback;
                const auto reportPlan = [this, generation, codecChoice, &currentPlan, &copyFallback]
                    (const auto& plan, const auto& fallback) {
                    currentPlan = plan;
                    copyFallback = fallback;
                    QMetaObject::invokeMethod(this, [this, generation, plan, fallback, codecChoice] {
                        if (generation == generation_ && busy()) {
                            setEncoderReport({});
                            setPlan(plan, fallback, codecChoice);
                            if (state_ == Rendering) {
                                message_ = fallback.empty() ? tr("Zapisywanie obrazu i dźwięku…")
                                                            : tr("Ponawianie eksportu…");
                            }
                            reportChanged();
                        }
                    }, Qt::QueuedConnection);
                };
                const auto reportEncoder = [this, generation, codecChoice, &currentPlan, &copyFallback](const auto& encoder) {
                    QMetaObject::invokeMethod(this, [this, generation, plan = currentPlan,
                                                     fallback = copyFallback, encoder, codecChoice] {
                        if (generation == generation_ && busy()) {
                            setEncoderReport(encoder);
                            setPlan(plan, fallback, codecChoice);
                            reportChanged();
                        }
                    }, Qt::QueuedConnection);
                };
                committed.emplace(job.run(target, verify, protectedPaths, outputOptions, stop,
                                          report, reportPlan, reportEncoder));
                outcome = Succeeded;
                notice = success;
            } catch (const media::SourceFileError& error) {
                if (stop.stop_requested()) {
                    outcome = Cancelled;
                    notice = tr("Anulowano eksport filmu.");
                } else {
                    details = errorDetails(error);
                    notice = tr("Eksport wstrzymany. %1").arg(QString::fromUtf8(error.what()));
                }
            } catch (const exporting::OutputError& error) {
                details = errorDetails(error);
                if ((queued || verificationFailed) && stop.stop_requested()) {
                    outcome = Cancelled;
                    notice = tr("Anulowano eksport filmu.");
                } else if (error.windowsCode() == ERROR_DISK_FULL
                           || error.windowsCode() == ERROR_HANDLE_DISK_FULL) {
                    notice = tr("Brak miejsca na eksport. Zwolnij miejsce lub wybierz inny dysk.");
                } else if (verificationFailed) {
                    notice = tr("Kontrola pliku nie powiodła się. Sprawdź nagrania i ponów eksport do nowej nazwy.");
                } else {
                    notice = tr("Eksport nie powiódł się. %1").arg(QString::fromUtf8(error.what()));
                }
            } catch (const exporting::NvidiaEncoderInitializationError& error) {
                if (stop.stop_requested()) {
                    outcome = Cancelled;
                    notice = tr("Anulowano eksport filmu.");
                } else {
                    notice = choice == NvidiaD3D11
                        ? tr("Nie udało się uruchomić eksportu D3D11/NVENC. Sprawdź szczegóły.")
                        : tr("Nie udało się uruchomić kodera NVIDIA. Sprawdź szczegóły lub wybierz CPU.");
                    details = errorDetails(error);
                }
            } catch (const std::exception& error) {
                if (stop.stop_requested()) {
                    outcome = Cancelled;
                    notice = tr("Anulowano eksport filmu.");
                } else {
                    details = errorDetails(error);
                    notice = verificationFailed
                        ? tr("Kontrola pliku nie powiodła się. Sprawdź nagrania i ponów eksport do nowej nazwy.")
                        : codecChoice == HevcHdr ? details
                        : codecChoice != H264 ? tr("Eksport %1 nie powiódł się. Sprawdź szczegóły.")
                            .arg(codecLabel(codecChoice))
                            : tr("Eksport nie powiódł się. Sprawdź nagrania i miejsce zapisu, po czym ponów próbę.");
                }
            }
            QMetaObject::invokeMethod(this, [this, generation, outcome, codecChoice, notice = std::move(notice),
                                             details = std::move(details),
                                             committed = std::move(committed)]() mutable {
                if (generation != generation_) {
                    return;
                }
                if (committed) {
                    if (committed->srtPath) {
                        srtDestination_ = QUrl::fromLocalFile(QString::fromStdWString(committed->srtPath->native()));
                    }
                    setEncoderReport(committed->videoEncoder);
                    setPlan(committed->plan, committed->fallbackReason, codecChoice);
                    exportMetrics_ = std::move(committed->metrics);
                }
                finish(outcome, std::move(notice), std::move(details));
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception& error) {
        finish(Failed, tr("Nie można uruchomić eksportu. Ponów próbę."), QString::fromUtf8(error.what()));
        return false;
    }
    state_ = Rendering;
    message_ = tr("Ustalanie sposobu eksportu…");
    reportChanged();
    return true;
}

void ExportController::cancel()
{
    if (state_ == Rendering || state_ == Verifying) {
        worker_.request_stop();
        state_ = Cancelling;
        message_ = tr("Anulowanie eksportu…");
        reportChanged();
    }
}

QVariantList ExportController::queueItems() const
{
    QVariantList items;
    items.reserve(static_cast<qsizetype>(queue_.size()));
    for (const auto& item : queue_) {
        items.push_back(QVariantMap{
            {QStringLiteral("id"), item.id},
            {QStringLiteral("state"), queueStateName(item.state)},
            {QStringLiteral("destination"), item.destination},
            {QStringLiteral("name"), item.destination.fileName()},
            {QStringLiteral("path"), item.destination.toLocalFile()},
            {QStringLiteral("codec"), codecLabel(item.choices.codec)},
            {QStringLiteral("encoder"), static_cast<int>(item.choices.encoder)},
            {QStringLiteral("captionMode"), static_cast<int>(item.choices.captions)},
            {QStringLiteral("progress"), item.progress},
            {QStringLiteral("message"), item.message}
        });
    }
    return items;
}

void ExportController::appendQueueDestinations(std::vector<QString>& paths) const
{
    for (const auto& item : queue_) {
        if (!finished(item.state)) {
            for (const auto& path : outputPaths(item.destination, item.choices.captions)) {
                paths.push_back(QString::fromStdWString(path.native()));
            }
        }
    }
}

bool ExportController::enqueue(EditorController* editor, const QUrl& destination,
                               const QUrl& projectFile, const QUrl& recoveryFile)
{
    const auto reject = [this](QString error) {
        queueError_ = std::move(error);
        emit queueChanged();
        return false;
    };
    if (queue_.size() >= static_cast<std::size_t>(queueLimit())) {
        return reject(tr("Kolejka mieści %1 zadań. Usuń oczekujące lub wyczyść zakończone.").arg(queueLimit()));
    }
    if (!editor) {
        return reject(tr("Nie można dodać eksportu. Brakuje otwartego projektu."));
    }
    if (editor->relinking()) {
        return reject(tr("Poczekaj na zakończenie sprawdzania wskazanego pliku."));
    }
    if (const auto error = destinationError(destination, projectFile, recoveryFile); !error.isEmpty()) {
        return reject(error);
    }
    const auto validUrl = [](const QUrl& url) {
        return url.isEmpty() || (url.isValid() && url.host().isEmpty() && !url.hasFragment() && !url.hasQuery());
    };
    if (!validUrl(destination) || !validUrl(projectFile) || !validUrl(recoveryFile)) {
        return reject(tr("Wskaż zwykłe ścieżki plików na lokalnym dysku."));
    }

    try {
        auto snapshot = editor->exportSnapshot();
        if (const auto validation = core::validateForExport(snapshot); !validation) {
            return reject(QString::fromStdString(validation.error));
        }
        const Choices choices{encoderChoice_, codecChoice_, captionMode_};
        auto protection = projectPaths(snapshot, projectFile, recoveryFile);
        const auto targets = outputPaths(destination, choices.captions);
        checkQueueConflicts(targets, protection);
        const auto target = exporting::OutputTransaction::checkTarget(targets.front(), protection, true);
        if (targets.size() > 1) {
            static_cast<void>(exporting::OutputTransaction::checkTarget(targets.back(), protection, true));
        }

        const auto used = usedSources(snapshot);
        QSet<QString> unconfirmed;
        const bool verifyUnconfirmed = editor->checkingSources();
        for (auto& source : snapshot.sources) {
            const auto id = QString::fromStdString(source.id).toLower();
            if (!used.contains(id)) {
                continue;
            }
            if (verifyUnconfirmed && !source.fileStamp) {
                unconfirmed.insert(id);
            }
            const auto expected = source.fileStamp ? source.fileStamp : source.stillFileStamp;
            const auto file = media::checkSourceFile(source.path, expected);
            if (!file.stamp) {
                return reject(file.error);
            }
            source.fileStamp = file.stamp;
        }
        queue_.push_back({
            .id = ++nextQueueId_,
            .destination = QUrl::fromLocalFile(QString::fromStdWString(target.native())),
            .choices = choices,
            .message = tr("Czeka na rozpoczęcie."),
            .snapshot = std::move(snapshot),
            .unconfirmedSources = std::move(unconfirmed),
            .protectedPaths = std::move(protection)
        });
    } catch (const std::exception& error) {
        return reject(errorDetails(error));
    }
    queueError_.clear();
    emit queueChanged();
    scheduleNext();
    return true;
}

void ExportController::checkQueueConflicts(const Paths& targets, const Paths& protectedPaths)
{
    const auto checkJob = [&](const QUrl& destination, CaptionChoice captions, const Paths& jobProtection) {
        const auto reserved = outputPaths(destination, captions);
        try {
            for (const auto& target : targets) {
                exporting::OutputTransaction::checkProtection(target, reserved);
                exporting::OutputTransaction::checkProtection(target, jobProtection);
            }
            for (const auto& target : reserved) {
                exporting::OutputTransaction::checkProtection(target, protectedPaths);
            }
        } catch (const std::exception& error) {
            throw exporting::OutputError(tr("Konflikt z eksportem „%1”. %2")
                .arg(destination.fileName(), QString::fromUtf8(error.what())).toStdString());
        }
    };
    if (busy() && !currentQueued()) {
        checkJob(destination_, captionMode_, immediateProtection_);
    }
    for (const auto& item : queue_) {
        if (!finished(item.state)) {
            checkJob(item.destination, item.choices.captions, item.protectedPaths);
        }
    }
}

ExportController::QueueItem* ExportController::currentQueued()
{
    const auto running = std::ranges::find(queue_, Rendering, &QueueItem::state);
    return running == queue_.end() ? nullptr : &*running;
}

bool ExportController::hasPending() const
{
    return std::ranges::find(queue_, Idle, &QueueItem::state) != queue_.end();
}

bool ExportController::isPendingRow(int row) const
{
    return row >= 0 && static_cast<std::size_t>(row) < queue_.size() && queue_[row].state == Idle;
}

void ExportController::startQueue()
{
    if (queueRunning_ || !hasPending()) {
        return;
    }
    queueRunning_ = true;
    emit queueChanged();
    scheduleNext();
}

void ExportController::pauseQueue()
{
    if (queueRunning_) {
        queueRunning_ = false;
        emit queueChanged();
    }
}

void ExportController::cancelQueue()
{
    queueRunning_ = false;
    for (auto& item : queue_) {
        if (item.state == Idle) {
            item.state = Cancelled;
            item.message = tr("Anulowano przed rozpoczęciem.");
            item.snapshot.reset();
            item.protectedPaths = {};
            item.unconfirmedSources.clear();
        }
    }
    cancelCurrent();
    emit queueChanged();
}

void ExportController::cancelCurrent()
{
    if (currentQueued()) {
        cancel();
    }
}

bool ExportController::removeQueued(int row)
{
    if (!isPendingRow(row)) {
        return false;
    }
    queue_.erase(queue_.begin() + row);
    queueError_.clear();
    if (!hasPending() && !currentQueued()) {
        queueRunning_ = false;
    }
    emit queueChanged();
    return true;
}

bool ExportController::moveQueued(int from, int to)
{
    if (!isPendingRow(from) || !isPendingRow(to) || from == to) {
        return false;
    }
    const int step = from < to ? 1 : -1;
    for (int row = from + step;; row += step) {
        if (isPendingRow(row)) {
            std::swap(queue_[from], queue_[row]);
            from = row;
        }
        if (row == to) {
            break;
        }
    }
    emit queueChanged();
    return true;
}

void ExportController::clearFinished()
{
    std::erase_if(queue_, [](const QueueItem& item) { return finished(item.state); });
    queueError_.clear();
    emit queueChanged();
}

void ExportController::scheduleNext()
{
    if (queueRunning_ && !busy()) {
        QMetaObject::invokeMethod(this, &ExportController::startNext, Qt::QueuedConnection);
    }
}

void ExportController::startNext()
{
    if (!queueRunning_ || busy()) {
        return;
    }
    const auto pending = std::ranges::find(queue_, Idle, &QueueItem::state);
    if (pending == queue_.end()) {
        pauseQueue();
        return;
    }
    auto snapshot = std::move(*pending->snapshot);
    pending->snapshot.reset();
    pending->state = Rendering;
    startRender(std::move(snapshot), pending->destination, {}, {}, pending->choices, false,
                pending->protectedPaths, std::move(pending->unconfirmedSources));
}

void ExportController::reportChanged()
{
    if (auto* running = currentQueued()) {
        running->progress = progress_;
        running->message = message_;
        emit queueChanged();
    }
    emit changed();
}

void ExportController::resetReport(const QUrl& destination)
{
    ++generation_;
    destination_ = destination;
    srtDestination_ = QUrl{};
    progress_ = 0;
    exportMetrics_.reset();
    videoPlan_.clear();
    audioPlan_.clear();
    exportMode_.clear();
    fallbackReason_.clear();
    setEncoderReport({});
    details_.clear();
}

void ExportController::setEncoderReport(const exporting::EncoderReport& report)
{
    videoEncoderRoute_ = report.route;
    videoEncoderName_ = QString::fromStdString(report.name);
    videoEncoderParameters_ = QString::fromStdString(report.parameters);
    encoderFallbackReason_ = QString::fromStdString(report.fallbackReason);
    videoGpuReport_.clear();
    if (report.route == exporting::VideoEncodeRoute::D3D11Nvenc) {
        const auto& gpu = report.gpu;
        const auto adapter = QString::number(gpu.adapterLuid, 16);
        videoGpuReport_ = gpu.decodedSurfaces
            ? tr("Trasa obrazu: D3D11VA → kompozycja D3D11 → NVENC (adapter %1).").arg(adapter)
            : tr("Trasa obrazu: kompozycja D3D11 → NVENC (adapter %1).").arg(adapter);
        if (report.encodedFrames) {
            videoGpuReport_ += QStringLiteral("\n")
                + tr("Klatki przyjęte przez NVENC: %1. Kopie tekstur źródłowych na GPU: %2. Zapisy NV12 na GPU: %3.")
                    .arg(gpu.hardwareFrames).arg(gpu.decoderSurfaceCopies).arg(gpu.encoderSurfaceWrites)
                + QStringLiteral("\n")
                + tr("Pełne odczyty do RAM: %1. Wysyłki obrazu RGB: %2. Wysyłki warstwy napisów: %3 (%4 B).")
                    .arg(gpu.fullReadbacks).arg(gpu.rgbUploads).arg(gpu.captionUploads).arg(gpu.captionUploadBytes);
        }
    }
}

void ExportController::setPlan(const exporting::ExportPlan& plan, const std::string& fallback, CodecChoice codec)
{
    const bool copyVideo = plan.video.canCopy();
    const bool copyAudio = plan.audio.canCopy();
    const auto describe = [](const QString& method, const exporting::StreamDecision& decision) {
        return method + QStringLiteral(". ") + QString::fromStdString(decision.reason);
    };
    const bool d3d11 = videoEncoderRoute_ == exporting::VideoEncodeRoute::D3D11Nvenc;
    const bool nvidia = videoEncoderRoute_ == exporting::VideoEncodeRoute::NvencRam;
    const auto codecName = codecLabel(codec);
    const auto videoMethod = copyVideo ? tr("Kopiowanie %1").arg(codecName)
        : d3d11 ? tr("Kodowanie %1 (D3D11/NVENC)").arg(codecName)
        : nvidia ? tr("Kodowanie %1 (NVENC z RAM)").arg(codecName)
        : videoEncoderName_.isEmpty() ? tr("Kodowanie %1").arg(codecName) : tr("Kodowanie %1 (CPU)").arg(codecName);
    videoPlan_ = describe(videoMethod, plan.video);
    audioPlan_ = describe(plan.audio.mode == exporting::ExportMode::Omit ? tr("Bez ścieżki audio")
        : copyAudio ? tr("Kopiowanie AAC") : tr("Miks i kodowanie AAC"), plan.audio);
    if (copyVideo && copyAudio) {
        exportMode_ = tr("Kopiowanie obu ścieżek");
    } else if (copyVideo) {
        exportMode_ = tr("Kopia obrazu z miksem audio");
    } else if (copyAudio) {
        exportMode_ = tr("Kodowanie obrazu z kopią audio");
    } else {
        exportMode_ = d3d11 ? tr("Pełny render D3D11/NVENC")
            : nvidia ? tr("Pełny render NVENC z RAM")
            : videoEncoderName_.isEmpty() ? tr("Pełny render") : tr("Pełny render CPU");
    }
    fallbackReason_ = QString::fromStdString(fallback);
}

void ExportController::finish(State state, QString message, QString details)
{
    // Pracownik zakończył już zapis i sprzątanie przed wysłaniem wyniku.
    if (worker_.joinable()) {
        worker_.join();
    }
    if (state == Succeeded) {
        progress_ = 100;
    }
    state_ = state;
    message_ = std::move(message);
    details_ = std::move(details);
    immediateProtection_ = {};
    if (auto* running = currentQueued()) {
        running->state = state_;
        running->progress = progress_;
        running->message = message_;
        if (state_ == Failed && !details_.isEmpty() && !message_.contains(details_)) {
            running->message += QLatin1Char('\n') + details_;
        }
        running->protectedPaths = {};
        if (!hasPending()) {
            queueRunning_ = false;
        }
        emit queueChanged();
    }
    emit changed();
    scheduleNext();
}

} // namespace montaz::app
