#pragma once

#include "backend/qobuzbackend.hpp"
#include "playqueue.hpp"
#include "playbackcontroller.hpp"
#include "view/maintoolbar.hpp"
#include "view/maincontent.hpp"
#include "view/transferspanel.hpp"
#include "view/context/view.hpp"
#include "view/queuepanel.hpp"
#include "view/sidepanel/view.hpp"
#include "list/library.hpp"
#include "scrobbler/lastfm.hpp"

#include <QMainWindow>
#include <QDockWidget>
#include <QJsonObject>
#include <QJsonArray>
#include <QVector>
#include <QSet>
#include <QPair>
#include <QString>
#include <QByteArray>
#include <QHash>
#include <QSize>
#include <utility>

class Mpris;
class LyricsDock;
class QCloseEvent;
class QEvent;
class QAction;
class QTimer;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QobuzBackend *backend, QWidget *parent = nullptr);
    ~MainWindow() override;
    static QSize defaultSize() { return {1100, 700}; }

protected:
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onLoginSuccess(const QString &token, const QString &refreshToken, qint64 expiresAt, const QJsonObject &user);
    void onLoginError(const QString &error);

    void onFavTracksLoaded(const QJsonObject &result);
    void onFavAlbumsLoaded(const QJsonObject &result);
    void onFavArtistsLoaded(const QJsonObject &result);
    void onFavTracksFailed(const QString &error, int offset);
    void onFavAlbumsFailed(const QString &error, int offset);
    void onFavArtistsFailed(const QString &error, int offset);
    void onAlbumLoaded(const QJsonObject &album);
    void onArtistLoaded(const QJsonObject &artist);
    void onPlaylistLoaded(const QJsonObject &playlist);

    void onTrackChanged(const QJsonObject &track);
    void onPlayTrackRequested(qint64 trackId);
    void onSearchAlbumSelected(const QString &albumId);
    void onSearchArtistSelected(qint64 artistId);
    void onSearchToggled(bool visible);
    void onPlaylistCreated(const QJsonObject &playlist);
    void onUserPlaylistsChanged(const QVector<QPair<qint64, QString>> &playlists);
    void onDownloadStarted(const QJsonObject &info);
    void onDownloadProgress(const QJsonObject &info);
    void onDownloadFinished(const QJsonObject &info);
    void onDownloadFailed(const QJsonObject &info);
    void resetLayout();

    void showLoginDialog();
    void showSettingsDialog();

private:
    QobuzBackend       *m_backend     = nullptr;
    PlayQueue          *m_queue       = nullptr;
    PlaybackController *m_playbackController = nullptr;
    QVector<QPair<qint64, QString>> m_userPlaylists;
    QSet<qint64> m_userPlaylistIds;
    QSet<QString> m_favAlbumIds;
    QSet<qint64> m_favArtistIds;
    QSet<qint64> m_favTrackIds;
    int m_favTrackTotal = 0;
    int m_favAlbumTotal = 0;
    int m_favArtistTotal = 0;
    bool m_showFavTracksOnLoad = false;
    bool m_showFavAlbumsOnLoad = false;
    bool m_showFavArtistsOnLoad = false;
    bool m_restoringSessionRefresh = false;
    bool m_restorePending = false;
    bool m_rememberLogin = true;
    bool m_signedIn = false;
    bool m_loginDialogOpen = false;
    QTimer *m_queueSaveTimer = nullptr;
    QTimer *m_queuePositionTimer = nullptr;
    quint64 m_restoredPositionMs = 0;
    qint64 m_lastPositionCheckpoint = -1;
    qint64 m_lastPositionCheckpointUser = -1;
    quint64 m_lastPositionCheckpointUid = 0;
    bool m_suppressQueueSaves = false;
    bool m_queueStateRestored = false;

    enum class NavType {
        Welcome,
        Album,
        Playlist,
        FavTracks,
        FavAlbums,
        FavArtists,
        Artist,
        Genres,
        Awards,
        Playlists,
    };
    struct NavEntry {
        NavType type = NavType::Welcome;
        QString id;
        qint64 numericId = 0;
        qint64 selectedTrackId = 0;
        int scrollPosition = 0;
        QString artistFilter;
        QString awardName;
        QString awardPublication;

        NavEntry() = default;
        NavEntry(NavType t, QString i, qint64 n)
            : type(t), id(std::move(i)), numericId(n) {}
    };
    NavEntry m_currentNav;
    QVector<NavEntry> m_navHistory;
    QVector<NavEntry> m_forwardHistory;
    qint64 m_pendingRestoreTrackId = 0;
    int m_pendingRestoreScroll = 0;
    QString m_pendingRestoreArtistFilter;
    int m_pendingRestoreArtistScroll = 0;
    MainToolBar     *m_toolBar     = nullptr;
    MainContent     *m_content     = nullptr;
    List::Library   *m_library     = nullptr;
    Context::View   *m_contextView = nullptr;
    QueuePanel      *m_queuePanel  = nullptr;
    LyricsDock      *m_lyricsDock  = nullptr;
    TransfersPanel  *m_transfersPanel = nullptr;
    SidePanel::View *m_sidePanel   = nullptr;
    QDockWidget     *m_libraryDock = nullptr;
    LastFmScrobbler *m_scrobbler   = nullptr;
    Mpris           *m_mpris       = nullptr;
    QAction         *m_signInAction  = nullptr;
    QAction         *m_signOutAction = nullptr;
    QByteArray       m_defaultWindowState;
    QHash<QString, QSize> m_dockSizes;

    void setupMenuBar();
    void setupDocks();
    void setupScrobbler();
    void setupGapless();
    void setupMpris();
    void connectBackendSignals();
    void connectLibrarySignals();
    void connectContentSignals();
    void connectToolbarSignals();
    void tryRestoreSession();
    void continueRestoredSession();
    void restoreQueueState();
    void scheduleQueueSave();
    void saveQueueState();
    void saveQueuePosition();
    void openLoginDialog(const QString &message = QString());
    void signOut();
    void handleAuthRefreshSuccess(const QString &token, const QString &refreshToken, qint64 expiresAt);
    void handleAuthRefreshFailed(const QString &error);
    void handleAuthExpired(const QString &reason);
    void persistStoredAuth(const QString &token, const QString &refreshToken, qint64 expiresAt);
    void clearStoredAuth(bool reportErrors);
    void updateAuthActions();
    void clearUserData();
    void restoreWindowLayout();
    void saveWindowLayout() const;
    QVector<QDockWidget *> layoutDocks() const;
    void restoreDockSizes();
    void rememberDockSize(QDockWidget *dock);
    int currentLibraryDockWidth() const;
    void restoreLibraryDockWidth(int width);
    void navigateTo(NavEntry entry);
    void captureNavState(NavEntry &entry) const;
    void goBack();
    void goForward();
    void restoreNav(const NavEntry &entry);
    void updateNavigationActions();
    void updateLibraryActiveItem();
    void setTrackFavorite(qint64 trackId, bool favorite);
    void setAlbumFavorite(const QString &albumId, bool favorite);
};
