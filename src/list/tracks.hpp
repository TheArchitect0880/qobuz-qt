#pragma once

#include "../model/tracklistmodel.hpp"
#include "../backend/qobuzbackend.hpp"
#include "../playqueue.hpp"
#include "../util/albumqueuehelper.hpp"

#include <QTreeView>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <QPair>
#include <QString>
#include <QSet>

namespace List
{
    class Tracks : public QTreeView
    {
        Q_OBJECT

    public:
        explicit Tracks(QobuzBackend *backend, PlayQueue *queue, QWidget *parent = nullptr);

        void loadTracks(const QJsonArray &tracks);
        void appendTracks(const QJsonArray &tracks);
        void loadAlbum(const QJsonObject &album);
        void loadPlaylist(const QJsonObject &playlist);
        void appendPlaylistPage(const QJsonObject &playlist);
        void loadSearchTracks(const QJsonArray &tracks);

        /// Called when the backend fires EV_TRACK_CHANGED so the playing row is highlighted.
        void setPlayingTrackId(qint64 id);

        /// Populate favorite track IDs so the star indicator and context menu reflect fav status.
        void setFavTrackIds(const QSet<qint64> &ids);
        void addFavTrackId(qint64 id);
        void removeFavTrackId(qint64 id);

        /// Start playing all tracks in the current view from the beginning.
        /// If shuffle is true, enables shuffle mode before starting.
        void playAll(bool shuffle = false);

        /// Set which playlist is currently displayed (0 = none).
        /// isOwned controls whether "Remove from this playlist" is shown.
        void setPlaylistContext(qint64 playlistId, bool isOwned = false);
        qint64 playlistId() const { return m_playlistId; }
        /// Provide the user's playlist list for the "Add to playlist" submenu.
        void setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists);
        qint64 selectedTrackId() const;
        int verticalScrollPosition() const;
        void restoreViewState(qint64 trackId, int scrollPosition);

        /// Filter visible tracks without changing model order or playback context.
        void setFilterText(const QString &text);
        QString filterText() const { return m_filterText; }
        int visibleTrackCount() const { return m_visibleTrackCount; }
        int totalTrackCount() const { return m_totalTrackCount; }
        void onPlaylistPageFailed(qint64 playlistId, int offset, const QString &error);
        bool takePlaybackFullLoad(qint64 playlistId);

    signals:
        void playTrackRequested(qint64 trackId);
        void downloadTracksRequested(const QVector<qint64> &trackIds);
        void addToPlaylistRequested(qint64 trackId, qint64 playlistId);
        void removeFromPlaylistRequested(qint64 playlistId, qint64 playlistTrackId);
        void favTrackRequested(qint64 trackId, bool favorite);
        void albumRequested(const QString &albumId);
        void artistRequested(qint64 artistId);
        void filterChanged(int visibleCount, int totalCount);

    private:
        TrackListModel   *m_model   = nullptr;
        QobuzBackend     *m_backend = nullptr;
        PlayQueue        *m_queue   = nullptr;
        AlbumQueueHelper *m_albumQueueHelper = nullptr;
        qint64          m_playlistId = 0;
        int             m_playlistTrackTotal = 0;
        int             m_playlistLoadedCount = 0;
        bool            m_playlistIsOwned = false;
        bool            m_playlistLoadingMore = false;
        bool            m_pendingPlayAll = false;
        bool            m_pendingPlayAllShuffle = false;
        bool            m_applyingPendingPlay = false;
        int             m_pendingPlayRow = 0;
        qint64          m_pendingPlayTrackId = 0;
        qint64          m_pendingPlayPlaylistTrackId = 0;
        qint64          m_fullLoadConsumedPlaylistId = 0;
        quint64         m_pendingContextGeneration = 0;
        QVector<QPair<qint64, QString>> m_userPlaylists;
        QString         m_filterText;
        int             m_visibleTrackCount = 0;
        int             m_totalTrackCount = 0;
        bool            m_playlistLoadFailed = false;
        qint64          m_pendingRestoreTrackId = 0;
        int             m_pendingRestoreScroll = 0;
        bool            m_pendingRestoreActive = false;

        void maybeLoadMorePlaylistTracks();
        void clearPendingPlay();
        void applyFilter();
        void applyPendingRestore();

        void onDoubleClicked(const QModelIndex &index);
        void onContextMenu(const QPoint &pos);
    };
}
