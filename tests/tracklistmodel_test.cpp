#include "model/tracklistmodel.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPersistentModelIndex>
#include <QVector>
#include <cstdio>

namespace
{
int failures = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

QJsonObject track(int id, int playlistTrackId, const QString &title)
{
    return QJsonObject{
        {"id", id},
        {"playlist_track_id", playlistTrackId},
        {"title", title},
        {"duration", 120},
        {"track_number", id},
        {"streamable", true},
    };
}

QVector<int> ids(TrackListModel &model)
{
    QVector<int> result;
    for (int row = 0; row < model.rowCount(); ++row)
        result.append(static_cast<int>(model.data(model.index(row, TrackListModel::ColTitle),
                                                   TrackListModel::TrackIdRole).toLongLong()));
    return result;
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    TrackListModel model;
    const QJsonArray list{
        track(1, 101, QStringLiteral("Beta")),
        track(2, 102, QStringLiteral("Alpha")),
        track(3, 103, QStringLiteral("Alpha")),
        track(4, 104, QStringLiteral("Gamma")),
    };
    model.setTracks(list, /*usePosition=*/true);

    model.sort(TrackListModel::ColTitle, Qt::AscendingOrder);
    check(ids(model) == QVector<int>({2, 3, 1, 4}),
          "ascending sort keeps equal titles in stable order");

    model.sort(TrackListModel::ColTitle, Qt::DescendingOrder);
    check(ids(model) == QVector<int>({4, 1, 2, 3}),
          "descending sort reverses without corrupting equal-title ordering");

    check(model.removeTrackByPlaylistId(103),
          "playlist-track removal finds the requested occurrence");
    check(ids(model) == QVector<int>({4, 1, 2}),
          "playlist-track removal removes only the matching duplicate");
    check(model.trackAt(2).playlistTrackId == 102,
          "remaining duplicate keeps its own playlist-track id");
    check(!model.removeTrackByPlaylistId(999),
          "unknown playlist-track id is a no-op");

    // Sorting/re-appending keeps a selection attached to the same occurrence.
    {
        TrackListModel sorted;
        sorted.setTracks(QJsonArray{track(1, 201, QStringLiteral("Beta")),
                                    track(2, 202, QStringLiteral("Gamma"))},
                         true);
        sorted.sort(TrackListModel::ColTitle, Qt::AscendingOrder);
        const QModelIndex selected = sorted.index(0, TrackListModel::ColTitle);
        QPersistentModelIndex persistent(selected);
        check(sorted.data(persistent, TrackListModel::TrackIdRole).toInt() == 1,
              "selection starts on Beta");
        QJsonObject alpha = track(3, 203, QStringLiteral("Alpha"));
        sorted.appendTracks(QJsonArray{alpha}, true);
        check(sorted.data(persistent, TrackListModel::TrackIdRole).toInt() == 1,
              "sorted append keeps the selection on the same track");
        check(persistent.row() == 1,
              "selection row follows the moved track");
    }

    // Paged favorite lists append rows with continuing sequential numbering.
    {
        TrackListModel paged;
        paged.setTracks(QJsonArray{track(10, 0, QStringLiteral("One")),
                                  track(11, 0, QStringLiteral("Two"))},
                        false, true);
        paged.setFavIds({11});
        paged.appendTracks(QJsonArray{track(12, 0, QStringLiteral("Three"))},
                           false, true);
        check(ids(paged) == QVector<int>({10, 11, 12}),
              "appendTracks keeps earlier rows in order");
        check(paged.data(paged.index(2, TrackListModel::ColNumber),
                         Qt::DisplayRole).toInt() == 3,
              "appended favorite rows continue sequential numbering");
        check(paged.isFav(11), "favorite markers survive appending a page");
    }

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("tracklistmodel_test: all checks passed\n");
    return 0;
}
