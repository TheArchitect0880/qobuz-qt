#pragma once

#include "../list/tracks.hpp"
#include "../backend/qobuzbackend.hpp"
#include "../playqueue.hpp"

#include <QWidget>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QVector>

class QAction;
class QButtonGroup;
class QHideEvent;
class QShowEvent;
class QListWidget;
class QMenu;
class QScrollArea;
class QListWidgetItem;
class QTimer;
class ArtistAlbumGrid;
class AlbumQueueHelper;

struct ArtistReleaseState {
    QJsonArray items;
    bool loaded = false;
    bool loading = false;
    bool failed = false;
    bool hasMore = false;
    int nextOffset = 0;
    QString error;
};

/// Artist detail page with a compact header, top tracks, and a cover-art
/// discography grid with release-type filters.
class ArtistView : public QWidget
{
    Q_OBJECT

public:
    explicit ArtistView(QobuzBackend *backend, PlayQueue *queue, QWidget *parent = nullptr);

    void setArtist(const QJsonObject &artist);
    void setReleases(const QString &releaseType, const QJsonArray &items,
                     bool hasMore = false, int offset = 0, qint64 artistId = 0);
    void setReleasesFailed(const QString &releaseType, qint64 artistId,
                           int offset, const QString &error);
    void setFavArtistIds(const QSet<qint64> &ids);
    void setFavAlbumIds(const QSet<QString> &ids);
    void setFavTrackIds(const QSet<qint64> &ids);
    void addFavTrackId(qint64 id);
    void removeFavTrackId(qint64 id);
    void setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists);
    void setPlayingTrackId(qint64 id);
    void onDeepShuffleTracks(const QJsonArray &tracks, quint64 requestId);
    void cancelPendingDeepShuffle();

    QString currentFilter() const { return m_currentFilter; }
    int verticalScrollPosition() const;
    void restoreViewState(const QString &filter, int scrollPosition);

signals:
    void albumSelected(const QString &albumId);
    void artistRequested(qint64 artistId);
    void playTrackRequested(qint64 trackId);
    void favTrackRequested(qint64 trackId, bool favorite);
    void downloadTracksRequested(const QVector<qint64> &trackIds);
    void addToPlaylistRequested(qint64 trackId, qint64 playlistId);
    void albumFavoriteToggled(const QString &albumId, bool favorite);
    void artistFavoriteChanged(qint64 artistId, bool favorite);
    void downloadAlbumRequested(const QString &albumId);

protected:
    void hideEvent(QHideEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    QobuzBackend *m_backend = nullptr;
    PlayQueue    *m_queue   = nullptr;
    qint64        m_artistId = 0;

    // Header
    QLabel                *m_artLabel    = nullptr;
    QLabel                *m_nameLabel   = nullptr;
    QLabel                *m_bioLabel    = nullptr;
    QPushButton           *m_bioReadMore = nullptr;
    QPushButton           *m_playBtn     = nullptr;
    QPushButton           *m_shuffleBtn  = nullptr;
    QPushButton           *m_favBtn      = nullptr;
    QMenu                 *m_shuffleMenu = nullptr;
    QAction               *m_shuffleTopAction = nullptr;
    QAction               *m_shuffleAllAction = nullptr;
    AlbumQueueHelper      *m_albumQueueHelper = nullptr;
    QString                m_currentArtUrl;
    QString                m_pendingPortraitUrl;
    QStringList            m_portraitCandidates;
    QString                m_bioFullText;
    bool                   m_isFaved     = false;
    QSet<qint64>           m_favArtistIds;
    QSet<QString>          m_favAlbumIds;

    // Scroll / content
    QScrollArea *m_scroll = nullptr;

    // Top tracks
    QWidget      *m_topTracksSection = nullptr;
    QPushButton  *m_topTracksToggle  = nullptr;
    List::Tracks *m_topTracks        = nullptr;
    QPushButton  *m_topTracksMoreBtn = nullptr;
    QJsonArray    m_topTracksData;
    bool          m_topTracksExpanded = false;

    // Discography
    QButtonGroup *m_filterGroup = nullptr;
    QHash<QString, QPushButton *> m_filterButtons;
    QHash<QString, ArtistReleaseState> m_releases;
    ArtistAlbumGrid *m_albumGrid = nullptr;
    QLabel          *m_releaseStatus  = nullptr;
    QPushButton     *m_releaseRetryBtn = nullptr;
    QPushButton     *m_loadMoreBtn     = nullptr;
    QString          m_currentFilter = QStringLiteral("album");
    bool             m_userSelectedFilter = false;
    int              m_pendingScrollRestore = -1;

    // Covers
    QSet<QString> m_pendingCovers;
    QSet<QString> m_failedCovers;
    QHash<QString, QVector<QListWidgetItem *>> m_coverItems;
    QTimer *m_coverResizeTimer = nullptr;
    QTimer *m_coverViewportTimer = nullptr;

    // Deep shuffle correlation
    quint64 m_deepShuffleRequestId = 0;

    // Avoid double-opening an album when both doubleClicked and activated fire.
    QString m_lastActivatedAlbumId;
    qint64  m_lastActivatedMs = 0;

    static QStringList releaseTypes();
    static QString releaseTypeLabel(const QString &type);

    void updateTopTracksLayout();
    void updateTopTracksSection();
    void updateFilterButtons();
    void setCurrentFilter(const QString &type, bool userInitiated);
    void rebuildAlbumGrid();
    void updateReleaseStatus();
    void updateDiscographyUi();
    void scheduleScrollRestore();
    void requestReleasePage(const QString &type, int offset);
    void maybeSelectInitialFilter();
    void updateShuffleAvailability();
    void showBioDialog();

    void queueCoverFetch(const QString &url);
    void scheduleVisibleCovers();
    void refreshVisibleCovers();
    void applyCoverToGrid(const QString &url, const QPixmap &pixmap);
    void refreshCoverPixmaps();
    void activateAlbumItem(QListWidgetItem *item);
    void onAlbumContextMenu(const QPoint &pos);
    QStringList portraitCandidates(const QJsonObject &artist) const;
    void requestNextPortrait();

    QStringList allAlbumIds() const;
    void setFaved(bool faved);
};
