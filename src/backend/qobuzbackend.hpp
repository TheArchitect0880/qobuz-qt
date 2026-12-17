#pragma once

#include "qobuz_backend.h"

#include <QObject>
#include <QString>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>

/// Qt wrapper around the Rust qobuz-backend static library.
///
/// All signals are emitted on the Qt main thread regardless of which thread
/// the Rust callback fires on (marshalled via QMetaObject::invokeMethod with
/// Qt::QueuedConnection).
struct StoredAuthCredentials {
    QString token;
    QString refreshToken;
    qint64 expiresAt = 0;
};

enum class StoredAuthLoadResult {
    Found,
    NotFound,
    Error,
};

class QobuzBackend : public QObject
{
    Q_OBJECT

public:
    explicit QobuzBackend(QObject *parent = nullptr);
    ~QobuzBackend() override;
    bool isValid() const { return m_backend != nullptr; }

    // --- auth ---
    void login(const QString &email, const QString &password);
    void cancelLogin();
    void setToken(const QString &token);
    void restoreSession(const QString &token, const QString &refreshToken, qint64 expiresAt);
    void logout();
    void refreshAuth();
    void getUser();

    // OS credential store (never plaintext QSettings)
    StoredAuthLoadResult loadStoredAuth(StoredAuthCredentials &auth, QString *error = nullptr);
    bool storeStoredAuth(const StoredAuthCredentials &auth, QString *error = nullptr);
    bool deleteStoredAuth(QString *error = nullptr);

    // --- catalog ---
    void search(const QString &query, quint32 offset, quint32 limit, quint64 requestId);
    void mostPopularSearch(const QString &query, quint32 limit, quint64 requestId);
    void getDynamicSuggestions(const QJsonArray &listenedTrackIds, const QJsonArray &tracksToAnalyze, quint32 limit, quint64 requestId);
    quint64 getAlbum(const QString &albumId, bool background = false);
    void getArtist(qint64 artistId);
    void getArtistReleases(qint64 artistId, const QString &releaseType, quint32 limit = 50, quint32 offset = 0);
    quint64 getAlbumsTracks(const QStringList &albumIds);
    void getPlaylist(qint64 playlistId, quint32 offset = 0, quint32 limit = 500);
    void getPlaylistAll(qint64 playlistId);
    /// Drop stale album/artist/playlist navigation responses after leaving a page.
    void invalidatePendingNavigation();
    void getGenres();
    quint64 getFeaturedAlbums(const QString &genreIds, const QString &kind, quint32 limit = 50, quint32 offset = 0);
    quint64 getFeaturedPlaylists(const QString &genreIds, const QString &kind, quint32 limit = 25, quint32 offset = 0);
    quint64 discoverPlaylists(const QString &genreIds, const QString &tags = QString(), quint32 limit = 25, quint32 offset = 0);
    quint64 searchPlaylists(const QString &query, quint32 limit = 8, quint32 offset = 0);
    quint64 getAwards(quint32 limit = 50, quint32 offset = 0);
    quint64 getAwardAlbums(const QString &awardId, const QString &genreIds = QString(),
                        quint32 limit = 100, quint32 offset = 0);

    // --- favorites ---
    void getFavTracks(quint32 offset = 0, quint32 limit = 500);
    void getFavAlbums(quint32 offset = 0, quint32 limit = 100);
    void getFavArtists(quint32 offset = 0, quint32 limit = 100);
    quint64 getUserPlaylists(quint32 offset = 0, quint32 limit = 350);
    quint64 getTrackLyrics(qint64 trackId);

    // --- playback options ---
    void setReplayGain(bool enabled);
    void setGapless(bool enabled);
    void prefetchTrack(qint64 trackId, int formatId, quint64 requestId);
    void cancelPrefetch();

    // --- playlist management ---
    void createPlaylist(const QString &name);
    void renamePlaylist(qint64 playlistId, const QString &name);
    void duplicatePlaylist(qint64 playlistId, const QString &newName);
    void deletePlaylist(qint64 playlistId);
    void addTrackToPlaylist(qint64 playlistId, qint64 trackId);
    void deleteTrackFromPlaylist(qint64 playlistId, qint64 playlistTrackId);
    void subscribePlaylist(qint64 playlistId);
    void unsubscribePlaylist(qint64 playlistId);

    // --- fav modification ---
    void addFavTrack(qint64 trackId);
    void removeFavTrack(qint64 trackId);
    void addFavAlbum(const QString &albumId);
    void removeFavAlbum(const QString &albumId);
    void addFavArtist(qint64 artistId);
    void removeFavArtist(qint64 artistId);

    // --- downloads ---
    void downloadTrack(qint64 trackId, int formatId = 7);
    void downloadAlbum(const QString &albumId, int formatId = 7);
    void downloadPlaylist(qint64 playlistId, int formatId = 7);
    void retryDownload(const QString &kind, const QString &id,
                       const QJsonArray &trackIds,
                       const QJsonArray &playlistTrackIds,
                       int formatId = 7,
                       quint64 sourceTransferId = 0);
    void cancelDownload(quint64 transferId);
    void cancelAllDownloads();

    // --- playback ---
    void playTrack(qint64 trackId, int formatId, quint64 requestId);
    void cancelPlaybackRequest(quint64 requestId);
    void pause();
    void resume();
    void stop();
    void setVolume(int volume);
    void seek(quint64 positionSecs);
    void seekMs(quint64 positionMs);

    quint64 position() const;
    quint64 positionMs() const;
    quint64 duration() const;
    int     volume() const;
    /// 1 = playing, 2 = paused, 0 = idle
    int     state() const;

signals:
    // auth
    void loginSuccess(const QString &token, const QString &refreshToken, qint64 expiresAt, const QJsonObject &user);
    void authRefreshSuccess(const QString &token, const QString &refreshToken, qint64 expiresAt);
    void authRefreshFailed(const QString &error);
    void authExpired(const QString &reason);
    void loginError(const QString &error);
    void userLoaded(const QJsonObject &user);

    // catalog
    void searchResult(const QJsonObject &result);
    void mostPopularResult(const QJsonObject &result);
    void searchFailed(quint64 requestId, const QString &kind, const QString &error);
    void albumLoaded(const QJsonObject &album);
    void albumLookupLoaded(const QJsonObject &album);
    void artistLoaded(const QJsonObject &artist);
    void artistReleasesLoaded(const QString &releaseType, const QJsonArray &items, bool hasMore, int offset, qint64 artistId);
    void artistReleasesFailed(const QString &releaseType, qint64 artistId, int offset, const QString &error);
    void deepShuffleTracksLoaded(const QJsonArray &tracks, quint64 requestId);
    void dynamicSuggestionsLoaded(const QJsonObject &result);
    void genresLoaded(const QJsonObject &result);
    void featuredAlbumsLoaded(const QJsonObject &result);
    void featuredPlaylistsLoaded(const QJsonObject &result);
    void discoverPlaylistsLoaded(const QJsonObject &result);
    void playlistSearchLoaded(const QJsonObject &result);
    void awardsLoaded(const QJsonObject &result);
    void awardsFailed(const QString &error, int offset);
    void awardAlbumsLoaded(const QJsonObject &result);
    void awardAlbumsFailed(const QString &awardId, const QString &genreIds,
                           int offset, const QString &error, quint64 requestId);
    void playlistLoaded(const QJsonObject &playlist);
    void playlistPageFailed(qint64 playlistId, int offset, const QString &error);
    void playlistCreated(const QJsonObject &playlist);
    void playlistUpdated(qint64 playlistId, const QString &name);
    void playlistDuplicated(const QJsonObject &playlist);
    void playlistDeleted(const QJsonObject &result);
    void playlistTrackAdded(qint64 playlistId);
    void playlistSubscribed(qint64 playlistId);
    void playlistUnsubscribed(qint64 playlistId);

    // favorites
    void favTracksLoaded(const QJsonObject &result);
    void favAlbumsLoaded(const QJsonObject &result);
    void favArtistsLoaded(const QJsonObject &result);
    void favTracksFailed(const QString &error, int offset);
    void favAlbumsFailed(const QString &error, int offset);
    void favArtistsFailed(const QString &error, int offset);
    void userPlaylistsLoaded(const QJsonObject &result);

    // playback
    void trackChanged(const QJsonObject &track);
    void trackLyricsLoaded(qint64 trackId, const QString &lyrics, quint64 requestId);
    void trackLyricsFailed(qint64 trackId, const QString &error, quint64 requestId);
    void stateChanged(const QString &state);
    void positionChanged(quint64 position, quint64 duration);
    void trackFinished();
    void trackTransitioned();
    void playbackStarted(quint64 requestId, qint64 trackId);
    void playbackFinished(quint64 requestId, qint64 trackId, const QString &reason, const QString &error);
    void prefetchReady(quint64 requestId);
    void prefetchFailed(quint64 requestId, const QString &error);

    // errors
    void error(const QString &message);
    void downloadStarted(const QJsonObject &info);
    void downloadProgress(const QJsonObject &info);
    void downloadFinished(const QJsonObject &info);
    void downloadFailed(const QJsonObject &info);
    void downloadCancelled(const QJsonObject &info);

private slots:
    Q_INVOKABLE void onEvent(int eventType, const QString &json);
    void onPositionTick();

public:
    void manuallyEmitTrackChanged(const QJsonObject &track) {
        emit trackChanged(track);
    }

private:
    QobuzBackendOpaque *m_backend = nullptr;
    QTimer *m_positionTimer = nullptr;
    quint64 m_nextRequestId = 1;
    quint64 m_latestNavRequest = 0;
    quint64 m_latestFavTracksRequest = 0;
    quint64 m_latestFavAlbumsRequest = 0;
    quint64 m_latestFavArtistsRequest = 0;
    quint64 m_activeLoginRequest = 0;

    // Static trampoline called from Rust threads
    static void eventTrampoline(void *userdata, int eventType, const char *json);
};
