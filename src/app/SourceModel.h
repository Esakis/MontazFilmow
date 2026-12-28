#pragma once

#include <QAbstractListModel>
#include <QString>
#include <QtQmlIntegration/qqmlintegration.h>

#include <vector>

namespace montaz::app {

class SourceModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Model biblioteki udostępnia kontroler edytora.")

public:
    enum Role {
        SourceIdRole = Qt::UserRole + 1,
        NameRole,
        PathRole,
        DurationUsRole,
        WidthRole,
        HeightRole,
        HasVideoRole,
        HasAudioRole,
        StatusRole,
        ErrorRole,
        WarningRole,
        AvailabilityRole,
        IsStillRole
    };
    Q_ENUM(Role)

    enum Status { Pending, Ready, Failed };
    Q_ENUM(Status)
    enum Availability { Unknown, Available, Missing, Unreadable };
    Q_ENUM(Availability)

    explicit SourceModel(QObject* parent = nullptr);
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

private:
    friend class EditorController;

    struct Row {
        QString sourceId;
        QString name;
        QString path;
        qint64 durationUs = 0;
        int width = 0;
        int height = 0;
        bool hasVideo = false;
        bool hasAudio = false;
        bool isStill = false;
        Status status = Pending;
        QString error;
        QString warning;
        Availability availability = Unknown;
    };

    int append(Row row);
    void clear();
    void update(int row, Row value);
    void remove(int row);
    void moveUp(int from, int to);
    std::vector<Row> rows_;
};

} // namespace montaz::app
