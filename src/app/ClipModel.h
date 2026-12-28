#pragma once

#include "core/Project.h"
#include "TimelineScale.h"

#include <QAbstractListModel>
#include <QString>
#include <QVariant>
#include <QtQmlIntegration/qqmlintegration.h>

#include <array>

namespace montaz::app {

class ClipModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Model klipów udostępnia kontroler edytora.")

public:
    enum Role {
        ClipIdRole = Qt::UserRole + 1,
        SourceIdRole,
        LinkIdRole,
        NameRole,
        TrackRole,
        StartUsRole,
        EndUsRole,
        DurationUsRole,
        InUsRole,
        OutUsRole,
        StreamIndexRole,
        FreezeFrameRole
    };
    Q_ENUM(Role)

    enum Track { Video, Original, Music, Voice };
    Q_ENUM(Track)

    explicit ClipModel(QObject* parent = nullptr);
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

    // Mapy zawierają te same klucze co role modelu. Brak UUID zwraca pustą mapę.
    Q_INVOKABLE QVariantMap clipById(const QString& clipId) const;
    // Klipy przecinające [startUs, endUs), uporządkowane po początku na danej ścieżce.
    Q_INVOKABLE QVariantList clipsInRange(int track, qint64 startUs, qint64 endUs) const;

private:
    friend class EditorController;

    struct Row {
        QString clipId;
        QString sourceId;
        QString linkId;
        QString name;
        Track track;
        qint64 startUs;
        qint64 endUs;
        qint64 inUs;
        qint64 outUs;
        int streamIndex;
        core::Submicrosecond startFraction;
        core::Submicrosecond endFraction;
        bool isStill = false;
        bool isFreezeFrame = false;
    };

    [[nodiscard]] QVariantMap insertionTarget(qreal timeUs) const;
    void appendSnapTargets(std::vector<TimelineScale::SnapTarget>& targets, qreal timeUs,
                           qreal radiusUs, const QString& clipId, const QString& linkId) const;
    void setProject(const core::Project& project);
    static QVariant roleValue(const Row& row, int role);
    static QVariantMap clipProperties(const Row& row);
    static const QHash<int, QByteArray>& roles();

    std::vector<Row> rows_;
    QHash<QString, int> rowsById_;
    QHash<QString, QString> originalsByLinkId_;
    std::array<std::vector<int>, 4> rowsByTrack_;
};

} // namespace montaz::app
