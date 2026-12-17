#pragma once

#include "../backend/qobuzbackend.hpp"
#include "../playqueue.hpp"
#include "albumlistview.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QStackedWidget;
class AlbumGridView;
class AlbumQueueHelper;

/// Favorite albums page: responsive cover grid (or list) with sorting and
/// album actions such as play next, queue, download, and unfavorite.
class FavoriteAlbumsView : public QWidget
{
    Q_OBJECT

public:
    explicit FavoriteAlbumsView(QobuzBackend *backend, PlayQueue *queue,
                                QWidget *parent = nullptr);

    void showLoading();
    void showError(const QString &error);
    void setAlbums(const QJsonArray &albums, int total = -1);
    void setPageResult(const QJsonObject &result);
    void setLoadMoreError(const QString &error);
    void removeAlbum(const QString &albumId);

signals:
    void albumSelected(const QString &albumId);
    void artistSelected(qint64 artistId);
    void albumFavoriteToggled(const QString &albumId, bool favorite);
    void downloadAlbumRequested(const QString &albumId);
    void loadMoreRequested(int offset, int limit);
    void retryRequested(int offset, int limit);

protected:
    void showEvent(QShowEvent *event) override;

private:
    enum SortKey {
        SortDefault = 0,
        SortTitle,
        SortArtist,
        SortYear,
    };

    QobuzBackend *m_backend = nullptr;
    PlayQueue    *m_queue   = nullptr;
    AlbumQueueHelper *m_albumQueueHelper = nullptr;

    QLabel         *m_countLabel = nullptr;
    QComboBox      *m_sortCombo = nullptr;
    QPushButton    *m_directionBtn = nullptr;
    QPushButton    *m_gridBtn = nullptr;
    QPushButton    *m_listBtn = nullptr;
    QStackedWidget *m_stack = nullptr;
    AlbumGridView  *m_grid = nullptr;
    AlbumListView  *m_list = nullptr;
    QWidget        *m_statusPage = nullptr;
    QLabel         *m_statusLabel = nullptr;
    QPushButton    *m_retryBtn = nullptr;
    QPushButton    *m_loadMoreBtn = nullptr;

    QJsonArray m_albums;
    QSet<QString> m_albumIds;
    int m_total = 0;
    int m_nextOffset = 0;
    bool m_hasMore = false;
    bool m_loadingMore = false;
    bool m_loadMoreFailed = false;
    bool m_rebuilding = false;
    SortKey m_sortKey = SortDefault;
    bool m_descending = false;
    bool m_gridMode = true;
    quint64 m_rebuildGeneration = 0;

    QString m_lastActivatedAlbumId;
    qint64  m_lastActivatedMs = 0;

    QJsonArray sortedAlbums() const;
    QJsonObject albumById(const QString &albumId) const;
    void rebuildViews(bool preserveScroll = false);
    void rebuildGrid();
    void rebuildList();
    void updateSortControls();
    void updateCountLabel();
    void updateLoadMore();
    void requestLoadMore();
    void maybeLoadMoreAtEnd();
    void scheduleAutoLoadCheck();
    QString albumIdOf(const QJsonObject &album) const;

    void activateAlbum(const QString &albumId);
    void showContextMenu(const QString &albumId, const QPoint &globalPos);
};
