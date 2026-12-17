#pragma once

#include "../backend/qobuzbackend.hpp"
#include "../util/settings.hpp"

#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVector>
#include <QWidget>

class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

namespace List
{
    /// Left-sidebar library panel with favorite pages, playlists, and browse shortcuts.
    class Library : public QWidget
    {
        Q_OBJECT

    public:
        enum class ActiveItem {
            None,
            FavTracks,
            FavAlbums,
            FavArtists,
            Playlist,
            BrowseGenres,
            BrowseAwards,
            BrowsePlaylists,
        };

        explicit Library(QobuzBackend *backend, QWidget *parent = nullptr);

        void refresh();
        void clearUserData();

        void setFavTrackCount(int count);
        void setFavAlbumCount(int count);
        void setFavArtistCount(int count);
        void setActiveItem(ActiveItem item, qint64 playlistId = 0);

    signals:
        /// Emitted when the user selects a node that should load tracks.
        void favTracksRequested();
        void favAlbumsRequested();
        void favArtistsRequested();
        void browseGenresRequested();
        void browseAwardsRequested();
        void browsePlaylistsRequested();
        void playlistRequested(qint64 playlistId, const QString &name);
        void playlistDownloadRequested(qint64 playlistId, const QString &name);
        void playlistRenameRequested(qint64 playlistId, const QString &name);
        void playlistDuplicateRequested(qint64 playlistId, const QString &name);
        /// Emitted after playlists are loaded so others can cache the list.
        void userPlaylistsChanged(const QVector<QPair<qint64, QString>> &playlists);
        /// Emitted with all user playlist IDs (owned + subscribed).
        void userPlaylistIdsChanged(const QSet<qint64> &playlistIds);
        /// Emitted when the currently open playlist was deleted.
        void openPlaylistDeleted();

    private slots:
        void onUserPlaylistsLoaded(const QJsonObject &result);
        void onItemActivated(QTreeWidgetItem *item, int column);
        void onContextMenuRequested(const QPoint &pos);
        void onFilterChanged(const QString &text);

    private:
        QobuzBackend *m_backend = nullptr;
        QLineEdit    *m_filterEdit = nullptr;
        QTreeWidget  *m_tree = nullptr;

        QTreeWidgetItem *m_myLibNode        = nullptr;
        QTreeWidgetItem *m_favTracksNode    = nullptr;
        QTreeWidgetItem *m_favAlbumsNode    = nullptr;
        QTreeWidgetItem *m_favArtistsNode   = nullptr;
        QTreeWidgetItem *m_playlistsNode    = nullptr;
        QTreeWidgetItem *m_browseNode       = nullptr;
        QTreeWidgetItem *m_genresNode       = nullptr;
        QTreeWidgetItem *m_awardsNode       = nullptr;
        QTreeWidgetItem *m_browsePlaylistsNode = nullptr;

        QHash<qint64, QTreeWidgetItem *> m_playlistItems;
        QHash<qint64, QString> m_pendingOwnedPlaylists;
        quint64 m_playlistsRequestId = 0;

        int m_favTrackCount  = -1;
        int m_favAlbumCount  = -1;
        int m_favArtistCount = -1;
        qint64 m_openPlaylistId = 0;

        ActiveItem m_activeItem = ActiveItem::None;
        qint64     m_activePlaylistId = 0;

        QString m_lastActivatedKey;
        qint64  m_lastActivatedMs = 0;

        bool m_myLibExpanded     = true;
        bool m_playlistsExpanded = true;
        bool m_browseExpanded    = true;

        void buildStaticNodes();
        void updateCount(QTreeWidgetItem *item, int count);
        void updatePlaylistCount();
        void updateActiveSelection();
        void upsertPlaylistItem(qint64 id, const QString &name, bool isOwner);
        void notifyPlaylistListsChanged();
        void applyFilter();
        void restoreExpansionStates();
        void activateItem(QTreeWidgetItem *item);
    };
}
