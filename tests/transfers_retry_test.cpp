#include "view/transferspanel.hpp"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QTimer>
#include <QTreeWidget>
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

void settle()
{
    for (int i = 0; i < 6; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

QTreeWidgetItem *transferRow(QTreeWidget *tree, quint64 transferId)
{
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = tree->topLevelItem(i);
        if (item && item->data(0, Qt::UserRole + 1).toULongLong() == transferId)
            return item;
    }
    return nullptr;
}

bool triggerRetryMenu(TransfersPanel &panel, QTreeWidget *tree,
                      QTreeWidgetItem *item, QJsonObject *request)
{
    if (!tree || !item)
        return false;
    const QRect rect = tree->visualItemRect(item);
    if (!rect.isValid())
        return false;
    QObject::connect(&panel, &TransfersPanel::retryFailedRequested, &panel,
                     [request](const QJsonObject &info) { *request = info; });
    bool found = false;
    QTimer::singleShot(0, &panel, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (!action->text().contains(QStringLiteral("Retry failed")))
                continue;
            found = true;
            action->trigger();
            menu->close();
            return;
        }
        menu->close();
    });
    QMetaObject::invokeMethod(&panel, "onContextMenuRequested",
                              Qt::DirectConnection,
                              Q_ARG(QPoint, rect.center()));
    QCoreApplication::processEvents();
    return found;
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    TransfersPanel panel;
    panel.resize(720, 320);
    panel.show();
    settle();

    panel.onTransferStarted(QJsonObject{
        {"kind", QStringLiteral("album")},
        {"id", QStringLiteral("album-1")},
        {"transfer_id", 42},
        {"label", QStringLiteral("Test Album")},
        {"status", QStringLiteral("running")},
        {"total_tracks", 3},
        {"format_id", 7},
    });
    panel.onTransferProgress(QJsonObject{
        {"kind", QStringLiteral("album")},
        {"id", QStringLiteral("album-1")},
        {"transfer_id", 42},
        {"status", QStringLiteral("running")},
        {"current", 2},
        {"total_tracks", 3},
        {"track_title", QStringLiteral("Second Track")},
        {"failed_tracks", 1},
    });
    panel.onTransferFinished(QJsonObject{
        {"kind", QStringLiteral("album")},
        {"id", QStringLiteral("album-1")},
        {"transfer_id", 42},
        {"label", QStringLiteral("Test Album")},
        {"status", QStringLiteral("completed")},
        {"path", QStringLiteral("/tmp/Test Album")},
        {"current", 3},
        {"total_tracks", 3},
        {"failed_tracks", 1},
        {"failed_items", QJsonArray{QJsonObject{
            {"track_id", 222},
            {"title", QStringLiteral("Bad Song")},
            {"error", QStringLiteral("network down")},
        }}},
    });
    settle();

    auto *tree = panel.findChild<QTreeWidget *>();
    check(tree != nullptr, "transfers panel has a tree");
    if (!tree)
        return 1;
    QTreeWidgetItem *albumRow = transferRow(tree, 42);
    check(albumRow && albumRow->text(1).contains(QStringLiteral("Completed with errors")),
          "partially completed album shows completed with errors");
    check(albumRow && albumRow->text(2).contains(QStringLiteral("1 failed")),
          "transfer progress includes failed track count");
    check(albumRow && albumRow->childCount() == 1,
          "failed tracks are listed beneath the transfer");
    if (albumRow && albumRow->childCount() == 1) {
        QTreeWidgetItem *child = albumRow->child(0);
        check(child->text(0).contains(QStringLiteral("Bad Song")),
              "failed track row shows the track title");
        check(child->text(1) == QStringLiteral("Failed"),
              "failed track row shows Failed status");
        check(child->text(3) == QStringLiteral("network down"),
              "failed track row shows the failure reason");
    }

    QJsonObject retryRequest;
    check(triggerRetryMenu(panel, tree, albumRow, &retryRequest),
          "failed transfer context menu offers Retry failed track");
    check(retryRequest["kind"].toString() == QStringLiteral("album")
              && retryRequest["id"].toString() == QStringLiteral("album-1")
              && retryRequest["format_id"].toInt() == 7,
          "retry request retains the original transfer source and format");
    const QJsonArray retryIds = retryRequest["track_ids"].toArray();
    check(retryIds.size() == 1 && retryIds.at(0).toInt() == 222,
          "retry request contains only the failed track id");
    check(retryRequest.contains(QStringLiteral("playlist_track_ids")),
          "retry request carries playlist occurrence ids");
    check(retryRequest["source_transfer_id"].toInteger() == 42,
          "retry request identifies the originating failed transfer");

    // A failed single-track transfer also exposes one failed item and retry.
    panel.onTransferStarted(QJsonObject{
        {"kind", QStringLiteral("track")},
        {"id", QStringLiteral("333")},
        {"transfer_id", 43},
        {"label", QStringLiteral("Lonely Track")},
        {"status", QStringLiteral("running")},
        {"total_tracks", 1},
        {"format_id", 5},
    });
    panel.onTransferFailed(QJsonObject{
        {"kind", QStringLiteral("track")},
        {"id", QStringLiteral("333")},
        {"transfer_id", 43},
        {"status", QStringLiteral("failed")},
        {"error", QStringLiteral("503 service unavailable")},
    });
    settle();
    QTreeWidgetItem *trackRow = transferRow(tree, 43);
    check(trackRow && trackRow->childCount() == 1,
          "failed single track lists its failure");
    if (trackRow && trackRow->childCount() == 1) {
        QTreeWidgetItem *child = trackRow->child(0);
        check(child->text(0).contains(QStringLiteral("Lonely Track"))
                  && child->text(3).contains(QStringLiteral("503")),
              "single-track failure includes title and reason");
    }
    QJsonObject trackRetry;
    check(triggerRetryMenu(panel, tree, trackRow, &trackRetry),
          "failed single track offers retry");
    check(trackRetry["kind"].toString() == QStringLiteral("track")
              && trackRetry["id"].toString() == QStringLiteral("333")
              && trackRetry["format_id"].toInt() == 5
              && trackRetry["track_ids"].toArray().size() == 1
              && trackRetry["track_ids"].toArray().at(0).toInt() == 333,
          "single-track retry targets only that track");

    // Cancelled/failed playlist attempts keep accumulated failed occurrences,
    // including duplicates of the same recording.
    panel.onTransferStarted(QJsonObject{
        {"kind", QStringLiteral("playlist")},
        {"id", QStringLiteral("55")},
        {"transfer_id", 44},
        {"label", QStringLiteral("Commute")},
        {"status", QStringLiteral("running")},
        {"total_tracks", 4},
        {"format_id", 6},
    });
    panel.onTransferCancelled(QJsonObject{
        {"kind", QStringLiteral("playlist")},
        {"id", QStringLiteral("55")},
        {"transfer_id", 44},
        {"status", QStringLiteral("cancelled")},
        {"label", QStringLiteral("Commute")},
        {"error", QStringLiteral("download cancelled")},
        {"total_tracks", 4},
        {"failed_tracks", 2},
        {"failed_items", QJsonArray{
            QJsonObject{{"track_id", 777}, {"playlist_track_id", 9001},
                        {"title", QStringLiteral("One Song")},
                        {"error", QStringLiteral("HTTP 503")}},
            QJsonObject{{"track_id", 777}, {"playlist_track_id", 9002},
                        {"title", QStringLiteral("One Song")},
                        {"error", QStringLiteral("HTTP 503")}},
        }},
    });
    settle();
    QTreeWidgetItem *cancelRow = transferRow(tree, 44);
    check(cancelRow && cancelRow->childCount() == 2,
          "cancelled playlist lists all failed occurrences");
    QJsonObject playlistRetry;
    check(triggerRetryMenu(panel, tree, cancelRow, &playlistRetry),
          "cancelled playlist with failures offers retry");
    const QJsonArray playlistOccurrences =
        playlistRetry["playlist_track_ids"].toArray();
    check(playlistRetry["kind"].toString() == QStringLiteral("playlist")
              && playlistRetry["track_ids"].toArray().size() == 1
              && playlistOccurrences.size() == 2
              && playlistOccurrences.at(0).toInt() == 9001
              && playlistOccurrences.at(1).toInt() == 9002,
          "playlist retry targets each failed occurrence");
    check(playlistRetry["format_id"].toInt() == 6,
          "playlist retry retains the original format");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("transfers_retry_test: all checks passed\n");
    return 0;
}
