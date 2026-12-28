#include "ClipModel.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

namespace montaz::app {
namespace {

qreal displayTime(core::TimeUs whole, core::Submicrosecond fraction)
{
    return static_cast<qreal>(whole) + static_cast<qreal>(fraction.numerator()) / fraction.denominator();
}

} // namespace

ClipModel::ClipModel(QObject* parent) : QAbstractListModel(parent)
{
    setObjectName(QStringLiteral("clipModel"));
}

int ClipModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant ClipModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid()
        || !checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return {};
    }
    return roleValue(rows_[index.row()], role);
}

QVariant ClipModel::roleValue(const Row& row, int role)
{
    switch (role) {
    case Qt::DisplayRole:
    case NameRole: return row.name;
    case ClipIdRole: return row.clipId;
    case SourceIdRole: return row.sourceId;
    case LinkIdRole: return row.linkId;
    case TrackRole: return static_cast<int>(row.track);
    case StartUsRole: return row.startUs;
    case EndUsRole: return row.endUs;
    case DurationUsRole: return row.endUs - row.startUs;
    case InUsRole: return row.inUs;
    case OutUsRole: return row.outUs;
    case StreamIndexRole: return row.streamIndex;
    case FreezeFrameRole: return row.isFreezeFrame;
    default: return {};
    }
}

const QHash<int, QByteArray>& ClipModel::roles()
{
    static const QHash<int, QByteArray> names{
        {ClipIdRole, "clipId"}, {SourceIdRole, "sourceId"}, {LinkIdRole, "linkId"},
        {NameRole, "name"}, {TrackRole, "track"}, {StartUsRole, "startUs"}, {EndUsRole, "endUs"},
        {DurationUsRole, "durationUs"}, {InUsRole, "inUs"}, {OutUsRole, "outUs"},
        {StreamIndexRole, "streamIndex"}, {FreezeFrameRole, "isFreezeFrame"}
    };
    return names;
}

QHash<int, QByteArray> ClipModel::roleNames() const
{
    return roles();
}

QVariantMap ClipModel::clipProperties(const Row& row)
{
    QVariantMap properties;
    const auto& names = roles();
    for (auto role = names.cbegin(); role != names.cend(); ++role) {
        properties.insert(QString::fromLatin1(role.value()), roleValue(row, role.key()));
    }
    properties.insert(QStringLiteral("isStill"), row.isStill);
    properties.insert(QStringLiteral("exactStartUs"), displayTime(row.startUs, row.startFraction));
    properties.insert(QStringLiteral("exactEndUs"), displayTime(row.endUs, row.endFraction));
    return properties;
}

QVariantMap ClipModel::clipById(const QString& clipId) const
{
    const auto row = rowsById_.constFind(clipId.toLower());
    return row == rowsById_.cend() ? QVariantMap{} : clipProperties(rows_[row.value()]);
}

QVariantList ClipModel::clipsInRange(int track, qint64 startUs, qint64 endUs) const
{
    if (track < 0 || track >= static_cast<int>(rowsByTrack_.size()) || endUs <= startUs) {
        return {};
    }
    // Na uporządkowanej ścieżce bez nakładania można wyszukać pierwszy koniec po lewej granicy.
    const auto& ordered = rowsByTrack_[track];
    auto clip = std::lower_bound(ordered.cbegin(), ordered.cend(), startUs,
                                [this](int index, qint64 time) {
        const auto& row = rows_[index];
        return row.endUs < time || (row.endUs == time && row.endFraction.numerator() == 0);
    });
    QVariantList visible;
    for (; clip != ordered.cend() && rows_[*clip].startUs < endUs; ++clip) {
        visible.append(clipProperties(rows_[*clip]));
    }
    return visible;
}

QVariantMap ClipModel::insertionTarget(qreal timeUs) const
{
    const auto& ordered = rowsByTrack_[Video];
    qreal marker = 0;
    QString before;
    if (!ordered.empty()) {
        const auto& last = rows_[ordered.back()];
        marker = displayTime(last.endUs, last.endFraction);
        const auto next = std::lower_bound(ordered.cbegin(), ordered.cend(), timeUs,
                                           [this](int index, qreal time) {
            const auto& row = rows_[index];
            return displayTime(row.startUs, row.startFraction) < time;
        });
        const auto consider = [&](int index) {
            const auto& row = rows_[index];
            const auto start = displayTime(row.startUs, row.startFraction);
            if (std::abs(start - timeUs) <= std::abs(marker - timeUs)) {
                marker = start;
                before = row.clipId;
            }
        };
        if (next != ordered.cend()) {
            consider(*next);
        }
        if (next != ordered.cbegin()) {
            consider(*std::prev(next));
        }
    }
    return {{QStringLiteral("markerUs"), marker}, {QStringLiteral("beforeVideoId"), before},
            {QStringLiteral("distanceUs"), std::abs(marker - timeUs)}};
}

void ClipModel::appendSnapTargets(std::vector<TimelineScale::SnapTarget>& targets, qreal timeUs,
                                 qreal radiusUs, const QString& clipId, const QString& linkId) const
{
    // Round the search bounds outwards because the index compares absolute display times.
    constexpr auto infinity = std::numeric_limits<qreal>::infinity();
    const auto radius = std::nextafter(TimelineScale::snapRadiusWithRoundoff(timeUs, radiusUs), infinity);
    const auto firstUs = std::nextafter(timeUs - radius, -infinity);
    const auto lastUs = std::nextafter(timeUs + radius, infinity);
    for (const auto& ordered : rowsByTrack_) {
        auto current = std::lower_bound(ordered.cbegin(), ordered.cend(), firstUs,
                                        [this](int index, qreal time) {
            const auto& row = rows_[index];
            return displayTime(row.endUs, row.endFraction) < time;
        });
        for (; current != ordered.cend(); ++current) {
            const auto& row = rows_[*current];
            const auto start = displayTime(row.startUs, row.startFraction);
            if (start > lastUs) {
                break;
            }
            if (row.clipId == clipId
                || (!linkId.isEmpty() && row.linkId.compare(linkId, Qt::CaseInsensitive) == 0)) {
                continue;
            }
            if (start >= firstUs) {
                targets.push_back({{row.startUs, row.startFraction}, TimelineScale::SnapKind::ClipStart,
                                   row.clipId});
            }
            if (displayTime(row.endUs, row.endFraction) <= lastUs) {
                targets.push_back({{row.endUs, row.endFraction}, TimelineScale::SnapKind::ClipEnd,
                                   row.clipId});
            }
        }
    }
}

void ClipModel::setProject(const core::Project& project)
{
    QHash<QString, const core::Source*> sources;
    sources.reserve(project.sources.size());
    for (const auto& source : project.sources) {
        sources.insert(QString::fromStdString(source.id).toLower(), &source);
    }

    std::vector<Row> rows;
    QHash<QString, int> rowsById;
    QHash<QString, QString> originalsByLinkId;
    std::array<std::vector<int>, 4> rowsByTrack;
    rows.reserve(project.clips.size());
    rowsById.reserve(project.clips.size());
    for (const auto& clip : project.clips) {
        const QString clipId = QString::fromStdString(clip.id);
        const QString sourceId = QString::fromStdString(clip.sourceId);
        const QString linkId = clip.linkId ? QString::fromStdString(*clip.linkId) : QString{};
        const auto track = static_cast<Track>(clip.track);
        const auto row = static_cast<int>(rows.size());
        rowsById.insert(clipId.toLower(), row);
        rowsByTrack[track].push_back(row);
        if (track == Original && !linkId.isEmpty()) {
            originalsByLinkId.insert(linkId.toLower(), clipId);
        }
        const auto end = core::clipEndTime(clip);
        const auto* source = sources.value(sourceId.toLower());
        auto name = source ? QString::fromStdWString(source->path.filename().wstring()) : QString{};
        if (clip.freezeFrame) {
            name = tr("Zamrożenie · %1").arg(name);
        }
        rows.push_back({clipId, sourceId, linkId, name, track, clip.startUs, end.wholeUs,
                        clip.inUs, clip.outUs, clip.streamIndex, clip.startFraction, end.fraction,
                        source && source->isStill, clip.freezeFrame.has_value()});
    }
    for (auto& ordered : rowsByTrack) {
        std::ranges::sort(ordered, [&rows](int left, int right) {
            return core::PreciseTimeUs{rows[left].startUs, rows[left].startFraction}
                < core::PreciseTimeUs{rows[right].startUs, rows[right].startFraction};
        });
    }

    beginResetModel();
    rows_ = std::move(rows);
    rowsById_ = std::move(rowsById);
    originalsByLinkId_ = std::move(originalsByLinkId);
    rowsByTrack_ = std::move(rowsByTrack);
    endResetModel();
}

} // namespace montaz::app
