#pragma once

#include "../list/tracks.hpp"
#include "../backend/qobuzbackend.hpp"
#include "../playqueue.hpp"
#include "albumlistview.hpp"
#include "favartistsview.hpp"
#include "favalbumsview.hpp"
#include "awardsview.hpp"
#include "artistview.hpp"
#include "genrebrowser.hpp"
#include "trackcontextheader.hpp"

#include <QWidget>
#include <QLabel>
#include <QStackedWidget>
#include <QJsonObject>
#include <QJsonArray>
#include <QSet>

class QLineEdit;

class MainContent : public QWidget
{
    Q_OBJECT

public:
    explicit MainContent(QobuzBackend *backend, PlayQueue *queue, QWidget *parent = nullptr);

    List::Tracks *tracksList() const { return m_tracks; }

    void showWelcome();
    void showAlbum(const QJsonObject &album);
    void showPlaylist(const QJsonObject &playlist, bool isFollowed, bool isOwned);
    void showFavTracks(const QJsonObject &result);
    void showFavTracksLoading();
    void showFavTracksError(const QString &error);
    void onFavTracksLoadMoreFailed(const QString &error);
    void showSearchTracks(const QJsonArray &tracks);
    void showFavAlbums(const QJsonObject &result);
    void showFavAlbumsLoading();
    void showFavAlbumsError(const QString &error);
    void setFavAlbumsLoadMoreError(const QString &error);
    void showFavArtists(const QJsonObject &result);
    void showFavArtistsLoading();
    void showFavArtistsError(const QString &error);
    void setFavArtistsLoadMoreError(const QString &error);
    void showArtist(const QJsonObject &artist);
    void updateArtistReleases(const QString &releaseType, const QJsonArray &items, bool hasMore, int offset, qint64 artistId);
    void onArtistReleasesFailed(const QString &releaseType, qint64 artistId, int offset, const QString &error);
    void setFavAlbumIds(const QSet<QString> &ids);
    void setFavArtistIds(const QSet<qint64> &ids);
    void onDeepShuffleTracks(const QJsonArray &tracks, quint64 requestId);
    void cancelPendingDeepShuffle();
    void showGenreBrowser();
    void showAwards(const QString &awardId = QString(),
                    const QString &awardName = QString(),
                    const QString &publicationName = QString());
    void showPlaylistBrowser();
    void setCurrentPlaylistFollowed(bool followed);
    void setCurrentPlaylistName(qint64 playlistId, const QString &name);

    ArtistView *artistView() const { return m_artistView; }

protected:
    void showEvent(QShowEvent *event) override;

signals:
    void albumRequested(const QString &albumId);
    void artistRequested(qint64 artistId);
    void albumFavoriteToggled(const QString &albumId, bool favorite);
    void playlistRequested(qint64 playlistId);
    void playlistFollowToggled(qint64 playlistId, bool follow);
    void downloadAlbumRequested(const QString &albumId);
    void downloadPlaylistRequested(qint64 playlistId);
    void playTrackRequested(qint64 trackId);
    void favTrackRequested(qint64 trackId, bool favorite);
    void awardRequested(const QString &awardId, const QString &awardName,
                        const QString &publicationName);
    void favTracksLoadMoreRequested(int offset, int limit);
    void favTracksRetryRequested(int offset, int limit);
    void favAlbumsLoadMoreRequested(int offset, int limit);
    void favAlbumsRetryRequested(int offset, int limit);
    void favArtistsLoadMoreRequested(int offset, int limit);
    void favArtistsRetryRequested(int offset, int limit);

private:
    enum StackPage {
        PageWelcome      = 0,
        PageTracks       = 1,
        PageAlbumList    = 2,
        PageArtistList   = 3,
        PageArtistDetail = 4,
        PageGenreBrowser = 5,
        PageAwards       = 6,
    };

    QobuzBackend        *m_backend    = nullptr;
    QStackedWidget      *m_stack      = nullptr;
    QLabel              *m_welcome    = nullptr;
    List::Tracks        *m_tracks     = nullptr;
    TrackContextHeader  *m_header     = nullptr;
    QWidget             *m_playlistFilterBar = nullptr;
    QLineEdit           *m_playlistFilter = nullptr;
    QLabel              *m_playlistFilterCount = nullptr;
    FavoriteAlbumsView  *m_favAlbumsView = nullptr;
    FavoriteArtistsView *m_artistList = nullptr;
    ArtistView          *m_artistView = nullptr;
    GenreBrowserView    *m_genreBrowser = nullptr;
    AwardsView          *m_awardsView = nullptr;

    QWidget             *m_favTracksHeader = nullptr;
    QLabel              *m_favTracksCount = nullptr;
    QWidget             *m_favTracksFooter = nullptr;
    QLabel              *m_favTracksStatus = nullptr;
    QPushButton         *m_favTracksLoadMoreBtn = nullptr;
    int                  m_favTracksNextOffset = 0;
    int                  m_favTracksTotal = 0;
    bool                 m_favTracksHasMore = false;
    bool                 m_favTracksLoadingMore = false;
    bool                 m_favTracksLoadMoreFailed = false;
    bool                 m_favTracksMode = false;
    QSet<QString>        m_favAlbumIds;

    void updateFavTracksFooter();
    void hideFavTracksChrome();
    void hidePlaylistFilter();
    void maybeAutoLoadMoreFavTracks();
    void scheduleFavTracksAutoLoadCheck();
};
