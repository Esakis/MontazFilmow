#include "app/DocumentController.h"

#include <QDir>
#include <QDateTime>
#include <QFileInfo>
#include <QMetaObject>
#include <QVariantMap>

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace montaz::app {
namespace {

QUrl localFile(const QUrl& url)
{
    if (!url.isValid() || !url.isLocalFile() || !url.host().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return {};
    }
    const auto path = QDir::fromNativeSeparators(url.toLocalFile());
    if (path.size() < 4 || path[0].unicode() >= 128 || !path[0].isLetter()
        || path[1] != u':' || path[2] != u'/' || path.contains(QChar(u'\0'))) {
        return {};
    }
    return QUrl::fromLocalFile(path);
}

bool sameName(const QUrl& first, const QUrl& second)
{
    return !first.isEmpty() && !second.isEmpty()
        && QDir::cleanPath(first.toLocalFile()).compare(QDir::cleanPath(second.toLocalFile()),
                                                       Qt::CaseInsensitive) == 0;
}

core::Project persistentProject(const core::Project& project)
{
    auto result = project;
    for (auto& source : result.sources) {
        source.fileStamp.reset();
    }
    return result;
}

qint64 monotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

struct DocumentController::RecoverySession {
    core::Id id;
    // Odczyt i zapis tokenu wyłącznie w kolejce z jednym wątkiem.
    storage::Recovery::Version copyVersion;
    // Migawka i licznik są używane wyłącznie przez kontroler.
    std::optional<core::Project> queuedSnapshot;
    quint64 sequence = 0;
    bool hasCopyWork = false;
};

DocumentController::DocumentController(QObject* parent) : QObject(parent)
{
    recoveryClock_ = monotonicMs;
    recoveryWorker_.setMaxThreadCount(1);
    recoveryTimer_.setTimerType(Qt::PreciseTimer);
    recoveryTimer_.setInterval(1000);
    connect(&recoveryTimer_, &QTimer::timeout, this, &DocumentController::checkRecovery);
}

DocumentController::~DocumentController()
{
    if (worker_.joinable()) {
        worker_.join();
    }
    recoveryWorker_.waitForDone();
}

void DocumentController::setEditor(EditorController* editor)
{
    if (editor_ == editor || busy_ || dialog_ != Dialog::None) {
        return;
    }
    if (editor_) {
        disconnect(editor_, nullptr, this, nullptr);
    }
    editor_ = editor;
    cleanProject_ = editor_ ? std::optional{persistentProject(editor_->project())} : std::nullopt;
    fileUrl_.clear();
    identity_.reset();
    action_ = Action::None;
    pendingUrl_.clear();
    error_.clear();
    dirty_ = false;
    recovered_ = false;
    if (editor_) {
        connect(editor_, &EditorController::projectChanged, this, &DocumentController::updateDirty);
    }
    resetRecoverySession();
    if (recoveryEnabled_ && editor_) {
        scanRecovery();
    }
    emit editorChanged();
    emit changed();
}

void DocumentController::setExporter(ExportController* exporter)
{
    exporter_ = exporter;
}

QString DocumentController::fileName() const
{
    return fileUrl_.isEmpty() ? tr("Bez nazwy") : fileUrl_.fileName();
}

void DocumentController::setRecoveryFileUrl(const QUrl& url)
{
    if (!busy_ && url != recoveryFileUrl_) {
        recoveryFileUrl_ = url;
        emit changed();
    }
}

QUrl DocumentController::recoveryFileUrl() const
{
    if (!recoveryFileUrl_.isEmpty()) {
        return recoveryFileUrl_;
    }
    if (!recoveryEnabled_ || !editor_) {
        return {};
    }
    const auto path = storage::Recovery::filePath(activeRecoveryDirectory_, editor_->project().id);
    return path.isEmpty() ? QUrl{} : QUrl::fromLocalFile(path);
}

void DocumentController::setRecoveryDirectory(const QUrl& directory)
{
    if (!recoveryEnabled_ && !recoveryBusy() && recoveryDirectory_ != directory) {
        recoveryDirectory_ = directory;
        emit recoveryChanged();
    }
}

void DocumentController::setRecoveryClock(std::function<qint64()> clock)
{
    if (!recoveryEnabled_) {
        recoveryClock_ = clock ? std::move(clock) : std::function<qint64()>(monotonicMs);
    }
}

void DocumentController::setRecoveryEnabled(bool enabled)
{
    if (recoveryEnabled_ == enabled || busy_ || recoveryBusy() || dialog_ != Dialog::None) {
        return;
    }
    recoveryEnabled_ = enabled;
    recoveryError_.clear();
    recoveryCandidates_.clear();
    if (enabled) {
        activeRecoveryDirectory_ = recoveryDirectory_.isEmpty()
            ? storage::Recovery::defaultDirectory() : localFile(recoveryDirectory_).toLocalFile();
        if (activeRecoveryDirectory_.isEmpty()) {
            recoveryError_ = tr("Katalog odzyskiwania jest niedostępny. Sprawdź jego lokalizację.");
        }
        resetRecoverySession();
        if (editor_ && !activeRecoveryDirectory_.isEmpty()) {
            scanRecovery();
        }
        recoveryTimer_.start();
    } else {
        recoveryTimer_.stop();
        recoverySession_.reset();
        activeRecoveryDirectory_.clear();
    }
    emit recoveryChanged();
    emit changed();
}

QVariantList DocumentController::recoveryCandidates() const
{
    QVariantList list;
    for (const auto& candidate : recoveryCandidates_) {
        const auto name = candidate.originalPath.isEmpty()
            ? tr("Bez nazwy") : QFileInfo(candidate.originalPath).fileName();
        list.append(QVariantMap{
            {QStringLiteral("projectId"), QString::fromStdString(candidate.project.id)},
            {QStringLiteral("name"), name},
            {QStringLiteral("originalPath"), candidate.originalPath},
            {QStringLiteral("savedAt"), QDateTime::fromMSecsSinceEpoch(candidate.savedAtMs)}
        });
    }
    return list;
}

void DocumentController::resetRecoverySession()
{
    recoverySession_.reset();
    if (recoveryEnabled_ && editor_ && !activeRecoveryDirectory_.isEmpty()) {
        recoverySession_ = std::make_shared<RecoverySession>();
        recoverySession_->id = editor_->project().id;
        lastRecoveryCheck_ = recoveryClock_();
    }
}

std::vector<QString> DocumentController::recoveryProtectedPaths() const
{
    std::vector<QString> paths{fileUrl_.toLocalFile(), recoveryFileUrl_.toLocalFile()};
    if (exporter_) {
        if (exporter_->busy()) {
            paths.push_back(exporter_->destination().toLocalFile());
        }
        exporter_->appendQueueDestinations(paths);
    }
    if (editor_) {
        for (const auto& source : editor_->project().sources) {
            paths.push_back(QString::fromStdWString(source.path.native()));
        }
    }
    return paths;
}

void DocumentController::checkRecovery()
{
    if (!recoverySession_ || !editor_ || busy_ || recoveryBusy()) {
        return;
    }
    const auto now = recoveryClock_();
    if (now < lastRecoveryCheck_) {
        lastRecoveryCheck_ = now;
    }
    if (quint64(now) - quint64(lastRecoveryCheck_) >= storage::Recovery::intervalMs) {
        lastRecoveryCheck_ = now;
        if (dirty_) {
            queueRecoveryCopy();
        }
    }
}

void DocumentController::queueRecoveryCopy()
{
    const auto session = recoverySession_;
    if (!session || !editor_) {
        return;
    }
    auto snapshot = persistentProject(editor_->project());
    if (session->id != snapshot.id || session->queuedSnapshot == snapshot) {
        return;
    }
    session->queuedSnapshot = snapshot;
    session->hasCopyWork = true;
    const auto sequence = ++session->sequence;
    const auto directory = activeRecoveryDirectory_;
    const auto original = fileUrl_.toLocalFile();
    auto protectedPaths = recoveryProtectedPaths();
    const auto timestamp = QDateTime::currentMSecsSinceEpoch();
    ++recoveryJobs_;
    recoveryWorker_.start([this, session, sequence, directory, original, originalVersion = identity_,
                           protectedPaths = std::move(protectedPaths), snapshot = std::move(snapshot), timestamp] {
        auto result = storage::Recovery::write(directory, snapshot, original, originalVersion, timestamp,
                                               session->copyVersion, protectedPaths);
        if (result) {
            session->copyVersion = std::move(result.identity);
        }
        QMetaObject::invokeMethod(this, [this, session, sequence, error = std::move(result.error)] {
            if (session != recoverySession_) {
                finishRecoveryJob();
                return;
            }
            if (!error.isEmpty() && sequence == session->sequence) {
                session->queuedSnapshot.reset();
            }
            finishRecoveryJob(error.isEmpty() ? QString{} : tr("Nie zapisano kopii odzyskiwania. %1").arg(error));
        }, Qt::QueuedConnection);
    });
    emit recoveryChanged();
}

void DocumentController::removeRecoveryCopy()
{
    const auto session = recoverySession_;
    if (!session || !session->hasCopyWork) {
        return;
    }
    session->hasCopyWork = false;
    session->queuedSnapshot.reset();
    const auto sequence = ++session->sequence;
    auto protectedPaths = recoveryProtectedPaths();
    ++recoveryJobs_;
    recoveryWorker_.start([this, session, sequence, directory = activeRecoveryDirectory_,
                           protectedPaths = std::move(protectedPaths)] {
        QString error;
        if (session->copyVersion) {
            error = storage::Recovery::discard(directory, session->id, session->copyVersion, protectedPaths);
            if (error.isEmpty()) {
                session->copyVersion.reset();
            }
        }
        QMetaObject::invokeMethod(this, [this, session, sequence, error] {
            if (!error.isEmpty() && sequence == session->sequence) {
                session->hasCopyWork = true;
            }
            finishRecoveryJob(error.isEmpty() ? QString{} : tr("Nie usunięto kopii odzyskiwania. %1").arg(error));
        }, Qt::QueuedConnection);
    });
    emit recoveryChanged();
}

void DocumentController::finishRecoveryJob(QString error)
{
    --recoveryJobs_;
    recoveryError_ = std::move(error);
    emit recoveryChanged();
    if (closeAfterRecovery_ && !recoveryBusy()) {
        closeAfterRecovery_ = false;
        busy_ = false;
        emit changed();
        if (editor_ && editor_->documentRevision() != closeRevision_ && dirty_) {
            request(Action::Close);
        } else {
            emit closeApproved();
        }
    }
}

void DocumentController::scanRecovery()
{
    busy_ = true;
    ++recoveryJobs_;
    recoveryWorker_.start([this, directory = activeRecoveryDirectory_] {
        auto candidates = storage::Recovery::scan(directory);
        QMetaObject::invokeMethod(this, [this, candidates = std::move(candidates)]() mutable {
            busy_ = false;
            recoveryCandidates_ = std::move(candidates);
            showRecoveryCandidates();
            finishRecoveryJob();
            emit changed();
        }, Qt::QueuedConnection);
    });
    emit changed();
    emit recoveryChanged();
}

void DocumentController::showRecoveryCandidates()
{
    if (recoveryCandidates_.empty() || !editor_ || dirty_) {
        dialog_ = Dialog::None;
    } else {
        dialog_ = Dialog::Recovery;
        emit recoveryRequested();
    }
}

void DocumentController::restoreRecovery(const QString& projectId)
{
    resolveRecovery(projectId, true);
}

void DocumentController::discardRecovery(const QString& projectId)
{
    resolveRecovery(projectId, false);
}

void DocumentController::postponeRecovery()
{
    if (dialog_ == Dialog::Recovery && !recoveryDecisionPending_) {
        dialog_ = Dialog::None;
        recoveryCandidates_.clear();
        emit recoveryChanged();
    }
}

void DocumentController::resolveRecovery(const QString& projectId, bool restore)
{
    if (dialog_ != Dialog::Recovery || recoveryDecisionPending_ || !editor_ || (restore && dirty_)) {
        return;
    }
    const auto id = projectId.toStdString();
    const auto selected = std::ranges::find_if(recoveryCandidates_,
        [&](const auto& candidate) { return candidate.project.id == id; });
    if (selected == recoveryCandidates_.end()) {
        return;
    }
    recoveryDecisionPending_ = true;
    ++recoveryJobs_;
    recoveryWorker_.start([this, id, restore, directory = activeRecoveryDirectory_, version = selected->copyVersion,
                           protectedPaths = recoveryProtectedPaths()] {
        std::optional<storage::Recovery::Candidate> recovered;
        QString error;
        if (restore) {
            recovered = storage::Recovery::read(directory, id);
            if (!recovered || !storage::Recovery::sameVersion(recovered->copyVersion, version)) {
                recovered.reset();
                error = tr("Kopia lub zapis ręczny zmieniły się na dysku. Uruchom aplikację ponownie, aby sprawdzić kopie.");
            }
        } else {
            error = storage::Recovery::discard(directory, id, version, protectedPaths);
        }
        QMetaObject::invokeMethod(this, [this, id, restore, recovered = std::move(recovered),
                                          error = std::move(error)]() mutable {
            recoveryDecisionPending_ = false;
            if (recovered && editor_ && !dirty_) {
                installing_ = true;
                const bool installed = editor_->replaceDocument(std::move(recovered->project));
                installing_ = false;
                if (installed) {
                    fileUrl_ = recovered->originalPath.isEmpty() ? QUrl{} : QUrl::fromLocalFile(recovered->originalPath);
                    identity_ = std::move(recovered->originalVersion);
                    cleanProject_.reset();
                    recovered_ = true;
                    dirty_ = true;
                    resetRecoverySession();
                    recoverySession_->copyVersion = std::move(recovered->copyVersion);
                    recoverySession_->queuedSnapshot = persistentProject(editor_->project());
                    recoverySession_->hasCopyWork = true;
                    recoveryCandidates_.clear();
                    dialog_ = Dialog::None;
                    emit changed();
                } else {
                    error = tr("Nie udało się odtworzyć projektu. Otwórz ponownie okno edytora.");
                }
            } else if (recovered) {
                error = tr("Projekt w edytorze ma niezapisane zmiany. Zapisz je przed odzyskaniem.");
            } else if (!restore && error.isEmpty()) {
                std::erase_if(recoveryCandidates_, [&](const auto& candidate) { return candidate.project.id == id; });
                if (recoveryCandidates_.empty()) {
                    dialog_ = Dialog::None;
                }
            }
            finishRecoveryJob(std::move(error));
        }, Qt::QueuedConnection);
    });
    emit recoveryChanged();
}

void DocumentController::newDocument()
{
    request(Action::New);
}

void DocumentController::open()
{
    request(Action::Open);
}

void DocumentController::openFile(const QUrl& url)
{
    if (dialog_ == Dialog::Open) {
        dialog_ = Dialog::None;
        if (editor_ && editor_->documentRevision() != openRevision_ && dirty_) {
            request(Action::Open, url);
        } else {
            beginLoad(url);
        }
    } else {
        request(Action::Open, url);
    }
}

void DocumentController::save()
{
    if (!editor_ || busy_ || dialog_ != Dialog::None) {
        return;
    }
    if (fileUrl_.isEmpty()) {
        saveAs();
    } else {
        beginSave(fileUrl_);
    }
}

void DocumentController::saveAs()
{
    if (!editor_ || busy_ || dialog_ != Dialog::None) {
        return;
    }
    error_.clear();
    dialog_ = Dialog::Save;
    emit changed();
    emit saveFileRequested();
}

void DocumentController::saveFile(const QUrl& url)
{
    if (!editor_ || busy_ || (dialog_ != Dialog::None && dialog_ != Dialog::Save)) {
        return;
    }
    dialog_ = Dialog::None;
    beginSave(url);
}

void DocumentController::requestClose()
{
    request(Action::Close);
}

void DocumentController::resolveUnsaved(Decision decision)
{
    if (dialog_ != Dialog::Unsaved) {
        return;
    }
    dialog_ = Dialog::None;
    switch (decision) {
    case Save:
        save();
        break;
    case Discard:
        proceed();
        break;
    case Cancel:
        action_ = Action::None;
        pendingUrl_.clear();
        break;
    }
}

void DocumentController::cancelFileDialog()
{
    if (dialog_ == Dialog::Open || dialog_ == Dialog::Save) {
        dialog_ = Dialog::None;
        action_ = Action::None;
        pendingUrl_.clear();
    }
}

void DocumentController::request(Action action, const QUrl& url)
{
    if (!editor_ || busy_ || dialog_ != Dialog::None) {
        return;
    }
    action_ = action;
    pendingUrl_ = url;
    error_.clear();
    if (dirty_) {
        dialog_ = Dialog::Unsaved;
        emit changed();
        emit unsavedChangesRequested();
    } else {
        proceed();
    }
}

void DocumentController::proceed()
{
    const auto action = std::exchange(action_, Action::None);
    const auto url = std::exchange(pendingUrl_, QUrl{});
    switch (action) {
    case Action::None:
        break;
    case Action::New: {
        installing_ = true;
        const bool installed = editor_->replaceDocument(core::Project{});
        installing_ = false;
        if (!installed) {
            fail(tr("Nie można utworzyć dokumentu. Otwórz ponownie okno edytora."));
            return;
        }
        removeRecoveryCopy();
        fileUrl_.clear();
        identity_.reset();
        cleanProject_ = persistentProject(editor_->project());
        recovered_ = false;
        dirty_ = false;
        resetRecoverySession();
        emit changed();
        break;
    }
    case Action::Open:
        if (url.isEmpty()) {
            dialog_ = Dialog::Open;
            openRevision_ = editor_->documentRevision();
            emit changed();
            emit openFileRequested();
        } else {
            beginLoad(url);
        }
        break;
    case Action::Close:
        removeRecoveryCopy();
        if (recoveryBusy()) {
            closeRevision_ = editor_->documentRevision();
            closeAfterRecovery_ = true;
            busy_ = true;
            emit changed();
        } else {
            emit closeApproved();
        }
        break;
    }
}

void DocumentController::updateDirty()
{
    if (installing_) {
        return;
    }
    if (recoverySession_ && editor_ && recoverySession_->id != editor_->project().id) {
        resetRecoverySession();
        emit changed();
    }
    const bool dirty = editor_ && (recovered_ || (cleanProject_ && persistentProject(editor_->project()) != *cleanProject_));
    if (dirty_ != dirty) {
        dirty_ = dirty;
        if (!dirty_) {
            removeRecoveryCopy();
        }
        emit changed();
    }
}

void DocumentController::beginLoad(const QUrl& url)
{
    const auto file = localFile(url);
    if (!editor_ || file.isEmpty() || !file.fileName().endsWith(QStringLiteral(".montaz"), Qt::CaseInsensitive)) {
        fail(tr("Nie można otworzyć projektu. Wskaż lokalny plik z rozszerzeniem .montaz."));
        return;
    }
    editor_->cancelRelink();
    const auto revision = editor_->documentRevision();
    error_.clear();
    busy_ = true;
    emit changed();
    try {
        worker_ = std::thread([this, file, revision] {
            auto result = storage::ProjectJson::load(file.toLocalFile());
            QMetaObject::invokeMethod(this, [this, file, revision, result = std::move(result)]() mutable {
                worker_.join();
                if (!result) {
                    fail(tr("Nie udało się otworzyć projektu. %1").arg(result.error));
                    return;
                }
                if (editor_ && editor_->documentRevision() != revision && dirty_) {
                    busy_ = false;
                    request(Action::Open, file);
                    return;
                }
                installing_ = true;
                const bool installed = editor_ && editor_->replaceDocument(std::move(*result.project),
                                                                            std::move(result.availability));
                installing_ = false;
                if (!installed) {
                    fail(tr("Nie można przełączyć dokumentu. Otwórz ponownie okno edytora."));
                    return;
                }
                removeRecoveryCopy();
                fileUrl_ = QUrl::fromLocalFile(QDir::cleanPath(file.toLocalFile()));
                identity_ = std::move(result.identity);
                cleanProject_ = persistentProject(editor_->project());
                busy_ = false;
                recovered_ = false;
                dirty_ = false;
                resetRecoverySession();
                emit changed();
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        fail(tr("Nie można rozpocząć odczytu projektu. Spróbuj ponownie."));
    }
}

void DocumentController::beginSave(const QUrl& url)
{
    auto file = localFile(url);
    if (file.isEmpty()) {
        fail(tr("Nie można zapisać projektu. Wskaż plik na lokalnym dysku."));
        return;
    }
    if (QFileInfo(file.toLocalFile()).suffix().isEmpty()) {
        file = QUrl::fromLocalFile(file.toLocalFile() + QStringLiteral(".montaz"));
    }
    const auto previous = sameName(file, fileUrl_) ? identity_ : nullptr;
    std::vector<QString> protectedPaths;
    if (!recoveryFileUrl().isEmpty()) {
        protectedPaths.push_back(recoveryFileUrl().toLocalFile());
    }
    if (recoveryEnabled_) {
        protectedPaths.push_back(storage::Recovery::filePath(activeRecoveryDirectory_, editor_->project().id));
    }
    if (exporter_) {
        if (exporter_->busy()) {
            protectedPaths.push_back(exporter_->destination().toLocalFile());
        }
        exporter_->appendQueueDestinations(protectedPaths);
    }
    auto snapshot = persistentProject(editor_->project());
    error_.clear();
    busy_ = true;
    emit changed();
    try {
        worker_ = std::thread([this, file, previous, snapshot = std::move(snapshot),
                               protectedPaths = std::move(protectedPaths)]() mutable {
            auto result = storage::ProjectJson::save(snapshot, file.toLocalFile(), previous, protectedPaths);
            QMetaObject::invokeMethod(this, [this, file, snapshot = std::move(snapshot),
                                              result = std::move(result)]() mutable {
                worker_.join();
                if (!result) {
                    fail(tr("Nie udało się zapisać projektu. %1").arg(result.error));
                    return;
                }
                fileUrl_ = QUrl::fromLocalFile(QDir::cleanPath(file.toLocalFile()));
                identity_ = std::move(result.identity);
                cleanProject_ = std::move(snapshot);
                busy_ = false;
                recovered_ = false;
                dirty_ = editor_ && persistentProject(editor_->project()) != *cleanProject_;
                if (dirty_ && recoverySession_) {
                    recoverySession_->queuedSnapshot.reset();
                    queueRecoveryCopy();
                } else {
                    removeRecoveryCopy();
                }
                emit changed();
                if (action_ != Action::None && dirty_) {
                    dialog_ = Dialog::Unsaved;
                    emit unsavedChangesRequested();
                } else {
                    proceed();
                }
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        fail(tr("Nie można rozpocząć zapisu projektu. Spróbuj ponownie."));
    }
}

void DocumentController::fail(QString error)
{
    action_ = Action::None;
    dialog_ = Dialog::None;
    pendingUrl_.clear();
    busy_ = false;
    error_ = std::move(error);
    emit changed();
}

} // namespace montaz::app
