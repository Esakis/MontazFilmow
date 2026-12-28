#include "SourceModel.h"

#include <algorithm>
#include <utility>

namespace montaz::app {

void SourceModel::clear()
{
    beginResetModel();
    rows_.clear();
    endResetModel();
}

SourceModel::SourceModel(QObject* parent) : QAbstractListModel(parent)
{
    setObjectName(QStringLiteral("sourceModel"));
}

int SourceModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant SourceModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid()
        || !checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return {};
    }

    const auto& row = rows_[index.row()];
    switch (role) {
    case Qt::DisplayRole:
    case NameRole: return row.name;
    case SourceIdRole: return row.sourceId;
    case PathRole: return row.path;
    case IsStillRole: return row.isStill;
    case DurationUsRole: return row.durationUs;
    case WidthRole: return row.width;
    case HeightRole: return row.height;
    case HasVideoRole: return row.hasVideo;
    case HasAudioRole: return row.hasAudio;
    case StatusRole: return static_cast<int>(row.status);
    case ErrorRole: return row.error;
    case WarningRole: return row.warning;
    case AvailabilityRole: return static_cast<int>(row.availability);
    default: return {};
    }
}

QHash<int, QByteArray> SourceModel::roleNames() const
{
    return {{SourceIdRole, "sourceId"}, {NameRole, "name"}, {PathRole, "path"},
            {DurationUsRole, "durationUs"}, {IsStillRole, "isStill"}, {WidthRole, "videoWidth"}, {HeightRole, "videoHeight"},
            {HasVideoRole, "hasVideo"}, {HasAudioRole, "hasAudio"}, {StatusRole, "status"},
            {ErrorRole, "error"}, {WarningRole, "warning"}, {AvailabilityRole, "availability"}};
}

int SourceModel::append(Row row)
{
    const int position = rowCount();
    beginInsertRows({}, position, position);
    rows_.push_back(std::move(row));
    endInsertRows();
    return position;
}

void SourceModel::update(int row, Row value)
{
    rows_[row] = std::move(value);
    const auto item = index(row);
    emit dataChanged(item, item);
}

void SourceModel::remove(int row)
{
    beginRemoveRows({}, row, row);
    rows_.erase(rows_.begin() + row);
    endRemoveRows();
}

void SourceModel::moveUp(int from, int to)
{
    if (beginMoveRows({}, from, from, {}, to)) {
        std::rotate(rows_.begin() + to, rows_.begin() + from, rows_.begin() + from + 1);
        endMoveRows();
    }
}

} // namespace montaz::app
