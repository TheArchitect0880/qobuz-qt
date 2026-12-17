#include "backend/qobuzbackend.hpp"
#include "list/tracks.hpp"
#include "playqueue.hpp"
#include "util/settings.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QVector>
#include <cstdio>

namespace
{
int failures = 0;
int filterEvents = 0;
int playlistPageRequests = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

void settle()
{
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

QJsonObject track(int id, const QString &title, const QString &artist,
                  const QString &album, int position)
{
    return QJsonObject{
        {"id", id},
        {"title", title},
        {"position", position},
        {"duration", 180},
        {"streamable", true},
        {"performer", QJsonObject{{"id", 10 + id}, {"name", artist}}},
        {"album", QJsonObject{
            {"id", QStringLiteral("album-%1").arg(id)},
            {"title", album},
            {"artist", QJsonObject{{"name", artist}}},
        }},
    };
}

QJsonArray tracks()
{
    return QJsonArray{
        track(101, QStringLiteral("Alpha"), QStringLiteral("Artist One"),
              QStringLiteral("Record A"), 1),
        track(102, QStringLiteral("Beta"), QStringLiteral("Artist Two"),
              QStringLiteral("Record B"), 2),
        track(103, QStringLiteral("Gamma"), QStringLiteral("Artist One"),
              QStringLiteral("Record C"), 3),
        track(104, QStringLiteral("Delta"), QStringLiteral("Artist Three"),
              QStringLiteral("Record B"), 4),
    };
}

QJsonObject playlist(const QJsonArray &items, int offset = 0, int total = 4)
{
    return QJsonObject{
        {"id", 5},
        {"name", QStringLiteral("Test Playlist")},
        {"owner", QJsonObject{{"id", 7}}},
        {"tracks", QJsonObject{
            {"items", items},
            {"offset", offset},
            {"total", total},
        }},
    };
}

bool allRowsHidden(const QTreeView &view)
{
    return view.isRowHidden(0, QModelIndex())
        && view.isRowHidden(1, QModelIndex())
        && view.isRowHidden(2, QModelIndex())
        && view.isRowHidden(3, QModelIndex());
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

quint64 QobuzBackend::getAlbum(const QString &, bool)
{
    return 0;
}

void QobuzBackend::getPlaylist(qint64, quint32, quint32)
{
    ++playlistPageRequests;
}

void QobuzBackend::getPlaylistAll(qint64)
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
    PlayQueue queue;
    List::Tracks view(&backend, &queue);
    view.resize(720, 280);
    view.show();
    settle();
    view.loadPlaylist(playlist(tracks()));
    settle();

    check(view.totalTrackCount() == 4 && view.visibleTrackCount() == 4,
          "playlist starts with all tracks visible");
    check(!view.isRowHidden(0, QModelIndex())
              && !view.isRowHidden(3, QModelIndex()),
          "unfiltered playlist rows are visible");

    const int requestsBeforeEmpty = playlistPageRequests;
    view.loadPlaylist(playlist(QJsonArray(), 0, 0));
    settle();
    check(view.totalTrackCount() == 0
              && playlistPageRequests == requestsBeforeEmpty,
          "empty playlist does not repeatedly refetch page zero");

    view.loadPlaylist(playlist(tracks()));
    settle();
    QObject::connect(&view, &List::Tracks::filterChanged, &view,
                     [](int, int) { ++filterEvents; });

    view.setFilterText(QStringLiteral("beta"));
    settle();
    check(view.visibleTrackCount() == 1 && view.totalTrackCount() == 4,
          "title filter reports one matching track out of four");
    check(view.isRowHidden(0, QModelIndex())
              && !view.isRowHidden(1, QModelIndex())
              && view.isRowHidden(2, QModelIndex())
              && view.isRowHidden(3, QModelIndex()),
          "title filter hides nonmatching rows");
    check(filterEvents > 0, "filter changes notify the playlist header");

    view.setFilterText(QStringLiteral("ARTIST two"));
    settle();
    check(view.visibleTrackCount() == 1 && !view.isRowHidden(1, QModelIndex()),
          "artist filter is case-insensitive");

    view.setFilterText(QStringLiteral("record b"));
    settle();
    check(view.visibleTrackCount() == 2 && view.isRowHidden(0, QModelIndex())
              && view.isRowHidden(2, QModelIndex()),
          "album filter keeps both matching tracks");

    view.setFilterText(QStringLiteral("no-such-track"));
    settle();
    check(view.visibleTrackCount() == 0 && allRowsHidden(view),
          "nonmatching filter hides every track");

    view.setFilterText(QString());
    settle();
    check(view.visibleTrackCount() == 4 && !view.isRowHidden(0, QModelIndex())
              && !view.isRowHidden(3, QModelIndex()),
          "clearing the filter restores every row");

    // Filtered playback still uses the complete playlist in playlist order.
    QVector<qint64> playedTracks;
    QObject::connect(&view, &List::Tracks::playTrackRequested, &view,
                     [&](qint64 id) { playedTracks.append(id); });
    view.setFilterText(QStringLiteral("gamma"));
    settle();
    check(view.visibleTrackCount() == 1, "single filtered row is selected");
    view.playAll(false);
    settle();
    check(playedTracks.size() == 1 && playedTracks.first() == 101,
          "Play all starts the full playlist from the first track");
    check(queue.totalSize() == 4,
          "filtering does not shorten the playback queue");
    queue.commitEntry(queue.startEntryUid());
    check(queue.upcomingTracks().size() == 3
              && static_cast<qint64>(queue.upcomingTracks().first()["id"].toDouble()) == 102,
          "queue preserves original playlist order while filtered");

    // A filtered playlist keeps applying the filter to newly loaded pages.
    view.setFilterText(QStringLiteral("epsilon"));
    settle();
    check(view.visibleTrackCount() == 0, "new track is not present before appending");
    const QJsonArray page{QJsonObject{
        {"id", 105},
        {"title", QStringLiteral("Epsilon")},
        {"position", 5},
        {"duration", 120},
        {"streamable", true},
        {"performer", QJsonObject{{"id", 20}, {"name", QStringLiteral("Artist Four")}}},
        {"album", QJsonObject{{"id", "album-5"}, {"title", QStringLiteral("Record D")}}},
    }};
    view.appendPlaylistPage(playlist(page, 4, 5));
    settle();
    check(view.totalTrackCount() == 5 && view.visibleTrackCount() == 1,
          "appended playlist page is filtered immediately");
    check(!view.isRowHidden(4, QModelIndex()) && view.isRowHidden(0, QModelIndex()),
          "newly appended matching track is visible under an active filter");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("playlist_filter_test: all checks passed\n");
    return 0;
}
