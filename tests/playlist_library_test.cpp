#include "backend/qobuzbackend.hpp"
#include "list/library.hpp"
#include "util/settings.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QVector>
#include <cstdio>

namespace
{
int failures = 0;
int refreshCalls = 0;
quint64 nextPlaylistRequestId = 1;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

QJsonObject playlistJson(qint64 id, const QString &name, qint64 ownerId)
{
    return QJsonObject{
        {"id", id},
        {"name", name},
        {"owner", QJsonObject{{"id", ownerId}}},
    };
}

QJsonObject playlistsResult(quint64 requestId,
                            const QVector<QJsonObject> &items)
{
    QJsonArray array;
    for (const QJsonObject &item : items)
        array.append(item);
    return QJsonObject{
        {"items", array},
        {"total", array.size()},
        {"_request_id", static_cast<qint64>(requestId)},
    };
}

bool treeContainsPlaylist(const List::Library &library, const QString &name)
{
    auto *tree = library.findChild<QTreeWidget *>();
    if (!tree)
        return false;
    for (QTreeWidgetItem *group : {tree->topLevelItem(0), tree->topLevelItem(1),
                                   tree->topLevelItem(2)}) {
        if (!group)
            continue;
        for (int i = 0; i < group->childCount(); ++i) {
            if (group->child(i)->text(0) == name)
                return true;
        }
    }
    return false;
}

bool containsPlaylist(const QVector<QPair<qint64, QString>> &playlists,
                      qint64 id, const QString &name)
{
    for (const auto &entry : playlists) {
        if (entry.first == id && entry.second == name)
            return true;
    }
    return false;
}
}

QobuzBackend::QobuzBackend(QObject *parent)
    : QObject(parent)
{
}

QobuzBackend::~QobuzBackend() = default;

void QobuzBackend::onEvent(int, const QString &)
{
}

void QobuzBackend::onPositionTick()
{
}

quint64 QobuzBackend::getUserPlaylists(quint32, quint32)
{
    ++refreshCalls;
    return nextPlaylistRequestId++;
}

void QobuzBackend::createPlaylist(const QString &)
{
}

void QobuzBackend::deletePlaylist(qint64)
{
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QTemporaryDir configDir;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, configDir.path());
    AppSettings::instance().setUserId(7);

    QobuzBackend backend;
    List::Library library(&backend);
    QVector<QPair<qint64, QString>> editablePlaylists;
    QSet<qint64> playlistIds;
    QObject::connect(&library, &List::Library::userPlaylistsChanged,
                     [&](const QVector<QPair<qint64, QString>> &playlists) {
        editablePlaylists = playlists;
    });
    QObject::connect(&library, &List::Library::userPlaylistIdsChanged,
                     [&](const QSet<qint64> &ids) { playlistIds = ids; });

    library.refresh();
    const quint64 oldRequest = nextPlaylistRequestId - 1;

    // Creating a playlist updates the sidebar and editable menus immediately,
    // before the background refresh response returns.
    emit backend.playlistCreated(playlistJson(200, QStringLiteral("New Playlist"), 7));
    const quint64 newRequest = nextPlaylistRequestId - 1;
    check(refreshCalls == 2, "creating a playlist still triggers a refresh");
    check(treeContainsPlaylist(library, QStringLiteral("New Playlist")),
          "created playlist appears in the sidebar immediately");
    check(containsPlaylist(editablePlaylists, 200, QStringLiteral("New Playlist")),
          "created playlist appears in add-to-playlist menus immediately");
    check(playlistIds.contains(200),
          "created playlist id is available immediately");

    // A reply from the refresh started before creation must not remove it.
    QMetaObject::invokeMethod(
        &library, "onUserPlaylistsLoaded", Qt::DirectConnection,
        Q_ARG(QJsonObject, playlistsResult(
            oldRequest,
            {playlistJson(100, QStringLiteral("Old Playlist"), 7)})));
    check(treeContainsPlaylist(library, QStringLiteral("New Playlist")),
          "stale refresh reply does not remove the created playlist");
    check(containsPlaylist(editablePlaylists, 200, QStringLiteral("New Playlist")),
          "stale refresh reply keeps the created playlist in menus");

    // Even a lagging fresh reply that does not yet list the new playlist must
    // keep the locally confirmed creation visible.
    QMetaObject::invokeMethod(
        &library, "onUserPlaylistsLoaded", Qt::DirectConnection,
        Q_ARG(QJsonObject, playlistsResult(
            newRequest,
            {playlistJson(100, QStringLiteral("Old Playlist"), 7)})));
    check(treeContainsPlaylist(library, QStringLiteral("New Playlist")),
          "lagging refresh reply preserves the created playlist");
    check(containsPlaylist(editablePlaylists, 200, QStringLiteral("New Playlist")),
          "lagging refresh reply preserves the created playlist in menus");

    // Once a new refresh includes it, the playlist is not duplicated.
    library.refresh();
    const quint64 latestRequest = nextPlaylistRequestId - 1;
    QMetaObject::invokeMethod(
        &library, "onUserPlaylistsLoaded", Qt::DirectConnection,
        Q_ARG(QJsonObject, playlistsResult(
            latestRequest,
            {playlistJson(100, QStringLiteral("Old Playlist"), 7),
             playlistJson(200, QStringLiteral("New Playlist"), 7)})));
    auto *tree = library.findChild<QTreeWidget *>();
    int playlistRows = 0;
    if (tree) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem *group = tree->topLevelItem(i);
            if (group && group->text(0) == QStringLiteral("Playlists"))
                playlistRows = group->childCount();
        }
    }
    check(playlistRows == 2,
          "refreshed playlist listing does not duplicate the created playlist");

    // Duplicated playlists get the same immediate sidebar/menu update.
    emit backend.playlistDuplicated(playlistJson(300, QStringLiteral("Old Playlist (copy)"), 7));
    check(treeContainsPlaylist(library, QStringLiteral("Old Playlist (copy)")),
          "duplicated playlist appears in the sidebar immediately");
    check(containsPlaylist(editablePlaylists, 300,
                           QStringLiteral("Old Playlist (copy)")),
          "duplicated playlist appears in menus immediately");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("playlist_library_test: all checks passed\n");
    return 0;
}
