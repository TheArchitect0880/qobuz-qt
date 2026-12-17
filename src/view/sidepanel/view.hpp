#pragma once

#include "../../backend/qobuzbackend.hpp"
#include "../../playqueue.hpp"
#include "../../util/albumqueuehelper.hpp"

#include <QWidget>
#include <QDockWidget>
#include <QTabWidget>
#include <QLineEdit>
#include <QTreeWidget>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <QPair>
#include <QSet>
class QLabel;
class QPushButton;
class QShowEvent;

namespace SidePanel
{
    class SearchTab : public QWidget
    {
        Q_OBJECT
    public:
        explicit SearchTab(QobuzBackend *backend, PlayQueue *queue, QWidget *parent = nullptr);

        void focusSearchBox();
        void clearResults();
        void setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists);
        void setFavTrackIds(const QSet<qint64> &ids) { m_favTrackIds = ids; }
        void setFavAlbumIds(const QSet<QString> &ids) { m_favAlbumIds = ids; }

    protected:
        void showEvent(QShowEvent *event) override;

    signals:
        void albumSelected(const QString &albumId);
        void artistSelected(qint64 artistId);
        void trackPlayRequested(qint64 trackId);
        void addToPlaylistRequested(qint64 trackId, qint64 playlistId);
        void favTrackRequested(qint64 trackId, bool favorite);
        void favAlbumRequested(const QString &albumId);
        void unfavAlbumRequested(const QString &albumId);
        void downloadTrackRequested(qint64 trackId);
        void downloadAlbumRequested(const QString &albumId);

    private slots:
        void onSearchResult(const QJsonObject &result);
        void onMostPopularResult(const QJsonObject &result);
        void onSearchFailed(quint64 requestId, const QString &kind, const QString &error);
        void onSearchSubmit();
        void onItemDoubleClicked(QTreeWidgetItem *item, int column);
        void onLoadMoreClicked();

    private:
        QobuzBackend     *m_backend    = nullptr;
        PlayQueue        *m_queue      = nullptr;
        AlbumQueueHelper *m_albumQueueHelper = nullptr;
        QLineEdit        *m_searchBox  = nullptr;
        QPushButton      *m_searchBtn  = nullptr;
        QLabel           *m_statusLabel = nullptr;
        QTabWidget       *m_resultTabs = nullptr;
        QTreeWidget      *m_topResults = nullptr;
        QTreeWidget      *m_trackResults  = nullptr;
        QTreeWidget      *m_albumResults  = nullptr;
        QTreeWidget      *m_artistResults = nullptr;
        QPushButton      *m_loadMoreBtn = nullptr;
        QVector<QPair<qint64, QString>> m_userPlaylists;
        QSet<qint64>      m_favTrackIds;
        QSet<QString>     m_favAlbumIds;
        quint64           m_searchRequestId = 0;
        bool              m_pendingSearch = false;
        bool              m_pendingPopular = false;
        QString           m_searchError;
        QString           m_searchQuery;
        quint32           m_nextSearchOffset = 0;
        bool              m_loadingMore = false;
        bool              m_loadMoreFailed = false;
        bool              m_lastPageEmpty = false;
        QString           m_loadMoreError;
        int               m_trackTotal = -1;
        int               m_albumTotal = -1;
        int               m_artistTotal = -1;
        QSet<qint64>      m_trackResultIds;
        QSet<QString>     m_albumResultIds;
        QSet<qint64>      m_artistResultIds;
        QString           m_lastActivatedKey;
        qint64            m_lastActivatedMs = 0;

        void updateSearchStatus();
        void appendTrackResults(const QJsonArray &items);
        void appendAlbumResults(const QJsonArray &items);
        void appendArtistResults(const QJsonArray &items);
        QTreeWidget *currentPagedTree() const;
        bool activeCategoryHasMore() const;
        void updateSearchLoadMore();
        void maybeLoadMoreAtEnd();
        void requestNextSearchPage();

        void onTopResultContextMenu(const QPoint &pos);
        void onTrackContextMenu(const QPoint &pos);
        void onAlbumContextMenu(const QPoint &pos);
        void onArtistContextMenu(const QPoint &pos);
        void showTrackContextMenu(QTreeWidget *tree, const QPoint &pos);
        void showAlbumContextMenu(QTreeWidget *tree, const QPoint &pos);
        void showArtistContextMenu(QTreeWidget *tree, const QPoint &pos);
        void showTrackInfo(const QJsonObject &track);
    };

    class View : public QDockWidget
    {
        Q_OBJECT
    public:
        explicit View(QobuzBackend *backend, PlayQueue *queue, QWidget *parent = nullptr);

        SearchTab *searchTab() const { return m_search; }
        void focusSearchBox() { m_search->focusSearchBox(); }

    signals:
        void albumSelected(const QString &albumId);
        void artistSelected(qint64 artistId);
        void trackPlayRequested(qint64 trackId);
        void addToPlaylistRequested(qint64 trackId, qint64 playlistId);
        void favTrackRequested(qint64 trackId, bool favorite);
        void favAlbumRequested(const QString &albumId);
        void unfavAlbumRequested(const QString &albumId);
        void downloadTrackRequested(qint64 trackId);
        void downloadAlbumRequested(const QString &albumId);

    private:
        SearchTab *m_search = nullptr;
    };
}
