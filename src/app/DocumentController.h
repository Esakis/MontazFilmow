#pragma once

#include "app/EditorController.h"
#include "app/ExportController.h"
#include "storage/Recovery.h"

#include <QObject>
#include <QPointer>
#include <QUrl>
#include <QTimer>
#include <QThreadPool>
#include <QVariantList>
#include <QtQmlIntegration/qqmlintegration.h>

#include <thread>
#include <functional>

namespace montaz::app {

class DocumentController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(EditorController* editor READ editor WRITE setEditor NOTIFY editorChanged)
    Q_PROPERTY(ExportController* exporter READ exporter WRITE setExporter)
    Q_PROPERTY(QUrl fileUrl READ fileUrl NOTIFY changed)
    Q_PROPERTY(QString fileName READ fileName NOTIFY changed)
    Q_PROPERTY(QUrl recoveryFileUrl READ recoveryFileUrl WRITE setRecoveryFileUrl NOTIFY changed)
    Q_PROPERTY(bool recoveryEnabled READ recoveryEnabled WRITE setRecoveryEnabled NOTIFY recoveryChanged)
    Q_PROPERTY(QUrl recoveryDirectory READ recoveryDirectory WRITE setRecoveryDirectory NOTIFY recoveryChanged)
    Q_PROPERTY(QVariantList recoveryCandidates READ recoveryCandidates NOTIFY recoveryChanged)
    Q_PROPERTY(bool recoveryBusy READ recoveryBusy NOTIFY recoveryChanged)
    Q_PROPERTY(QString recoveryError READ recoveryError NOTIFY recoveryChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)

public:
    enum Decision { Save, Discard, Cancel };
    Q_ENUM(Decision)

    explicit DocumentController(QObject* parent = nullptr);
    ~DocumentController() override;

    [[nodiscard]] EditorController* editor() const { return editor_.data(); }
    void setEditor(EditorController* editor);
    [[nodiscard]] ExportController* exporter() const { return exporter_.data(); }
    void setExporter(ExportController* exporter);
    [[nodiscard]] QUrl fileUrl() const { return fileUrl_; }
    [[nodiscard]] QString fileName() const;
    [[nodiscard]] QUrl recoveryFileUrl() const;
    void setRecoveryFileUrl(const QUrl& url);
    [[nodiscard]] bool recoveryEnabled() const { return recoveryEnabled_; }
    void setRecoveryEnabled(bool enabled);
    [[nodiscard]] QUrl recoveryDirectory() const { return recoveryDirectory_; }
    void setRecoveryDirectory(const QUrl& directory);
    [[nodiscard]] QVariantList recoveryCandidates() const;
    [[nodiscard]] bool recoveryBusy() const { return recoveryJobs_ != 0; }
    [[nodiscard]] QString recoveryError() const { return recoveryError_; }
    // Zegar monotoniczny w milisekundach, ustawiany przed włączeniem odzyskiwania.
    void setRecoveryClock(std::function<qint64()> clock);
    Q_INVOKABLE void checkRecovery();
    Q_INVOKABLE void restoreRecovery(const QString& projectId);
    Q_INVOKABLE void discardRecovery(const QString& projectId);
    Q_INVOKABLE void postponeRecovery();
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    [[nodiscard]] bool busy() const noexcept { return busy_; }
    [[nodiscard]] QString error() const { return error_; }

    Q_INVOKABLE void newDocument();
    Q_INVOKABLE void open();
    Q_INVOKABLE void openFile(const QUrl& url);
    Q_INVOKABLE void save();
    Q_INVOKABLE void saveAs();
    Q_INVOKABLE void saveFile(const QUrl& url);
    Q_INVOKABLE void requestClose();
    Q_INVOKABLE void resolveUnsaved(Decision decision);
    Q_INVOKABLE void cancelFileDialog();

signals:
    void changed();
    void editorChanged();
    void openFileRequested();
    void saveFileRequested();
    void unsavedChangesRequested();
    void closeApproved();
    void recoveryChanged();
    void recoveryRequested();

private:
    enum class Action { None, New, Open, Close };
    enum class Dialog { None, Unsaved, Open, Save, Recovery };
    struct RecoverySession;
    void request(Action action, const QUrl& url = {});
    void proceed();
    void updateDirty();
    void beginLoad(const QUrl& url);
    void beginSave(const QUrl& url);
    void fail(QString error);
    void resetRecoverySession();
    void queueRecoveryCopy();
    void removeRecoveryCopy();
    void finishRecoveryJob(QString error = {});
    void showRecoveryCandidates();
    void scanRecovery();
    void resolveRecovery(const QString& projectId, bool restore);
    [[nodiscard]] std::vector<QString> recoveryProtectedPaths() const;

    QPointer<EditorController> editor_;
    QPointer<ExportController> exporter_;
    QUrl fileUrl_;
    QUrl recoveryFileUrl_;
    std::shared_ptr<const storage::ProjectJson::FileIdentity> identity_;
    std::optional<core::Project> cleanProject_;
    QString error_;
    Action action_ = Action::None;
    Dialog dialog_ = Dialog::None;
    QUrl pendingUrl_;
    quint64 openRevision_ = 0;
    bool dirty_ = false;
    bool busy_ = false;
    bool installing_ = false;
    bool recovered_ = false;
    std::thread worker_;
    QUrl recoveryDirectory_;
    bool recoveryEnabled_ = false;
    bool recoveryDecisionPending_ = false;
    bool closeAfterRecovery_ = false;
    quint64 closeRevision_ = 0;
    int recoveryJobs_ = 0;
    QString activeRecoveryDirectory_;
    QString recoveryError_;
    QTimer recoveryTimer_;
    QThreadPool recoveryWorker_;
    std::function<qint64()> recoveryClock_;
    qint64 lastRecoveryCheck_ = 0;
    std::shared_ptr<RecoverySession> recoverySession_;
    std::vector<storage::Recovery::Candidate> recoveryCandidates_;
};

} // namespace montaz::app
