#include "qobuzbackend.hpp"

#include "../util/settings.hpp"

#include <QJsonDocument>
#include <QJsonArray>
#include <QMetaObject>

namespace
{
QByteArray buildDownloadSettingsJson()
{
    const AppSettings &settings = AppSettings::instance();
    const QJsonObject obj{
        {QStringLiteral("folder"), settings.downloadFolder()},
        {QStringLiteral("source_subdirectories"), settings.downloadSourceSubdirectories()},
        {QStringLiteral("disc_subdirectories"), settings.downloadDiscSubdirectories()},
        {QStringLiteral("add_singles_to_folder"), settings.downloadAddSinglesToFolder()},
        {QStringLiteral("renumber_playlist_tracks"), settings.downloadRenumberPlaylistTracks()},
        {QStringLiteral("set_playlist_to_album"), settings.downloadSetPlaylistToAlbum()},
        {QStringLiteral("restrict_characters"), settings.downloadRestrictCharacters()},
        {QStringLiteral("truncate_to"), settings.downloadTruncateTo()},
        {QStringLiteral("folder_format"), settings.downloadFolderFormat()},
        {QStringLiteral("track_format"), settings.downloadTrackFormat()},
        {QStringLiteral("save_artwork"), settings.downloadSaveArtwork()},
        {QStringLiteral("embed_artwork"), settings.downloadEmbedArtwork()},
        {QStringLiteral("fetch_lyrics"), settings.downloadFetchLyrics()},
    };
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}
}

QobuzBackend::QobuzBackend(QObject *parent)
    : QObject(parent)
{
    m_backend = qobuz_backend_new(&QobuzBackend::eventTrampoline, this);
    if (!m_backend) {
        qCritical("Failed to initialize Qobuz backend");
        return;
    }

    m_positionTimer = new QTimer(this);
    m_positionTimer->setInterval(50);
    m_positionTimer->setTimerType(Qt::CoarseTimer);
    connect(m_positionTimer, &QTimer::timeout, this, &QobuzBackend::onPositionTick);
}

QobuzBackend::~QobuzBackend()
{
    if (m_backend) {
        qobuz_backend_free(m_backend);
        m_backend = nullptr;
    }
}

// ---- auth ----

void QobuzBackend::login(const QString &email, const QString &password)
{
    const quint64 requestId = m_nextRequestId++;
    m_activeLoginRequest = requestId;
    qobuz_backend_login_request(
        m_backend,
        email.toUtf8().constData(),
        password.toUtf8().constData(),
        requestId);
}

void QobuzBackend::cancelLogin()
{
    if (m_activeLoginRequest == 0)
        return;
    m_activeLoginRequest = 0;
    qobuz_backend_cancel_login(m_backend);
}

void QobuzBackend::setToken(const QString &token)
{
    qobuz_backend_set_token(m_backend, token.toUtf8().constData());
}

void QobuzBackend::restoreSession(const QString &token, const QString &refreshToken, qint64 expiresAt)
{
    qobuz_backend_restore_session(
        m_backend,
        token.toUtf8().constData(),
        refreshToken.toUtf8().constData(),
        static_cast<quint64>(qMax<qint64>(0, expiresAt)));
}

void QobuzBackend::logout()
{
    qobuz_backend_logout(m_backend);
}

void QobuzBackend::refreshAuth()
{
    qobuz_backend_refresh_auth(m_backend);
}

StoredAuthLoadResult QobuzBackend::loadStoredAuth(StoredAuthCredentials &auth, QString *error)
{
    auth = {};
    char *raw = qobuz_backend_load_auth();
    if (!raw) {
        if (error)
            *error = tr("Credential store returned no response");
        return StoredAuthLoadResult::Error;
    }
    const QByteArray bytes(raw);
    qobuz_backend_free_string(raw);

    const QJsonDocument doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) {
        if (error)
            *error = tr("Credential store returned invalid data");
        return StoredAuthLoadResult::Error;
    }
    const QJsonObject obj = doc.object();
    const QString status = obj["status"].toString();
    if (status == QStringLiteral("none"))
        return StoredAuthLoadResult::NotFound;
    if (status == QStringLiteral("error")) {
        if (error)
            *error = obj["error"].toString();
        return StoredAuthLoadResult::Error;
    }
    if (status != QStringLiteral("ok")) {
        if (error)
            *error = tr("Credential store returned an unknown status");
        return StoredAuthLoadResult::Error;
    }

    auth.token = obj["token"].toString();
    auth.refreshToken = obj["refresh_token"].toString();
    auth.expiresAt = static_cast<qint64>(obj["expires_at"].toDouble());
    if (auth.token.isEmpty() && auth.refreshToken.isEmpty())
        return StoredAuthLoadResult::NotFound;
    return StoredAuthLoadResult::Found;
}

bool QobuzBackend::storeStoredAuth(const StoredAuthCredentials &auth, QString *error)
{
    const QByteArray token = auth.token.toUtf8();
    const QByteArray refresh = auth.refreshToken.toUtf8();
    char *raw = qobuz_backend_store_auth(
        token.constData(),
        refresh.constData(),
        static_cast<quint64>(qMax<qint64>(0, auth.expiresAt)));
    if (!raw)
        return true;
    if (error)
        *error = QString::fromUtf8(raw);
    qobuz_backend_free_string(raw);
    return false;
}

bool QobuzBackend::deleteStoredAuth(QString *error)
{
    char *raw = qobuz_backend_delete_auth();
    if (!raw)
        return true;
    if (error)
        *error = QString::fromUtf8(raw);
    qobuz_backend_free_string(raw);
    return false;
}

void QobuzBackend::getUser()
{
    qobuz_backend_get_user(m_backend);
}

// ---- catalog ----

void QobuzBackend::search(const QString &query, quint32 offset, quint32 limit, quint64 requestId)
{
    qobuz_backend_search(m_backend, query.toUtf8().constData(), offset, limit, requestId);
}

void QobuzBackend::mostPopularSearch(const QString &query, quint32 limit, quint64 requestId)
{
    qobuz_backend_most_popular_search(m_backend, query.toUtf8().constData(), limit, requestId);
}

void QobuzBackend::getDynamicSuggestions(const QJsonArray &listenedTrackIds, const QJsonArray &tracksToAnalyze, quint32 limit, quint64 requestId)
{
    const QByteArray listened = QJsonDocument(listenedTrackIds).toJson(QJsonDocument::Compact);
    const QByteArray analyze = QJsonDocument(tracksToAnalyze).toJson(QJsonDocument::Compact);
    qobuz_backend_get_dynamic_suggestions(
        m_backend,
        listened.constData(),
        analyze.constData(),
        limit,
        requestId);
}

quint64 QobuzBackend::getAlbum(const QString &albumId, bool background)
{
    const quint64 requestId = m_nextRequestId++;
    if (!background)
        m_latestNavRequest = requestId;
    qobuz_backend_get_album(
        m_backend,
        albumId.toUtf8().constData(),
        background,
        requestId);
    return requestId;
}

void QobuzBackend::getArtist(qint64 artistId)
{
    const quint64 requestId = m_nextRequestId++;
    m_latestNavRequest = requestId;
    qobuz_backend_get_artist(m_backend, artistId, requestId);
}

void QobuzBackend::getArtistReleases(qint64 artistId, const QString &releaseType, quint32 limit, quint32 offset)
{
    qobuz_backend_get_artist_releases(m_backend, artistId,
                                      releaseType.toUtf8().constData(), limit, offset);
}

quint64 QobuzBackend::getAlbumsTracks(const QStringList &albumIds)
{
    const quint64 requestId = m_nextRequestId++;
    const QJsonArray arr = QJsonArray::fromStringList(albumIds);
    const QByteArray json = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    qobuz_backend_get_albums_tracks(m_backend, json.constData(), requestId);
    return requestId;
}

void QobuzBackend::getPlaylist(qint64 playlistId, quint32 offset, quint32 limit)
{
    const quint64 requestId = m_nextRequestId++;
    if (offset == 0)
        m_latestNavRequest = requestId;
    qobuz_backend_get_playlist(m_backend, playlistId, offset, limit, requestId);
}

void QobuzBackend::getPlaylistAll(qint64 playlistId)
{
    const quint64 requestId = m_nextRequestId++;
    m_latestNavRequest = requestId;
    qobuz_backend_get_playlist_all(m_backend, playlistId, requestId);
}

void QobuzBackend::invalidatePendingNavigation()
{
    // Reserve a request id no in-flight response can match.
    m_latestNavRequest = m_nextRequestId++;
}

void QobuzBackend::getGenres()
{
    qobuz_backend_get_genres(m_backend);
}

quint64 QobuzBackend::getFeaturedAlbums(const QString &genreIds, const QString &kind, quint32 limit, quint32 offset)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_get_featured_albums(m_backend, genreIds.toUtf8().constData(), kind.toUtf8().constData(), limit, offset, requestId);
    return requestId;
}

quint64 QobuzBackend::getFeaturedPlaylists(const QString &genreIds, const QString &kind, quint32 limit, quint32 offset)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_get_featured_playlists(m_backend, genreIds.toUtf8().constData(), kind.toUtf8().constData(), limit, offset, requestId);
    return requestId;
}

quint64 QobuzBackend::discoverPlaylists(const QString &genreIds, const QString &tags, quint32 limit, quint32 offset)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_discover_playlists(
        m_backend,
        genreIds.toUtf8().constData(),
        tags.toUtf8().constData(),
        limit,
        offset,
        requestId);
    return requestId;
}

quint64 QobuzBackend::searchPlaylists(const QString &query, quint32 limit, quint32 offset)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_search_playlists(m_backend, query.toUtf8().constData(), limit, offset, requestId);
    return requestId;
}

quint64 QobuzBackend::getAwards(quint32 limit, quint32 offset)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_get_awards(m_backend, limit, offset, requestId);
    return requestId;
}

quint64 QobuzBackend::getAwardAlbums(const QString &awardId, const QString &genreIds,
                                  quint32 limit, quint32 offset)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_get_award_albums(
        m_backend,
        awardId.toUtf8().constData(),
        genreIds.toUtf8().constData(),
        limit,
        offset,
        requestId);
    return requestId;
}

// ---- favorites ----

void QobuzBackend::getFavTracks(quint32 offset, quint32 limit)
{
    m_latestFavTracksRequest = m_nextRequestId++;
    qobuz_backend_get_fav_tracks(m_backend, offset, limit, m_latestFavTracksRequest);
}

void QobuzBackend::getFavAlbums(quint32 offset, quint32 limit)
{
    m_latestFavAlbumsRequest = m_nextRequestId++;
    qobuz_backend_get_fav_albums(m_backend, offset, limit, m_latestFavAlbumsRequest);
}

void QobuzBackend::getFavArtists(quint32 offset, quint32 limit)
{
    m_latestFavArtistsRequest = m_nextRequestId++;
    qobuz_backend_get_fav_artists(m_backend, offset, limit, m_latestFavArtistsRequest);
}

quint64 QobuzBackend::getUserPlaylists(quint32 offset, quint32 limit)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_get_user_playlists(m_backend, offset, limit, requestId);
    return requestId;
}

quint64 QobuzBackend::getTrackLyrics(qint64 trackId)
{
    const quint64 requestId = m_nextRequestId++;
    qobuz_backend_get_track_lyrics(m_backend, trackId, requestId);
    return requestId;
}

// ---- playback options ----

void QobuzBackend::setReplayGain(bool enabled)
{
    qobuz_backend_set_replaygain(m_backend, enabled);
}

void QobuzBackend::setGapless(bool enabled)
{
    qobuz_backend_set_gapless(m_backend, enabled);
}

void QobuzBackend::prefetchTrack(qint64 trackId, int formatId, quint64 requestId)
{
    qobuz_backend_prefetch_track(m_backend, trackId, formatId, requestId);
}

void QobuzBackend::cancelPrefetch()
{
    qobuz_backend_cancel_prefetch(m_backend);
}

// ---- playlist management ----

void QobuzBackend::createPlaylist(const QString &name)
{
    qobuz_backend_create_playlist(m_backend, name.toUtf8().constData());
}

void QobuzBackend::renamePlaylist(qint64 playlistId, const QString &name)
{
    qobuz_backend_rename_playlist(m_backend, playlistId, name.toUtf8().constData());
}

void QobuzBackend::duplicatePlaylist(qint64 playlistId, const QString &newName)
{
    qobuz_backend_duplicate_playlist(m_backend, playlistId, newName.toUtf8().constData());
}

void QobuzBackend::deletePlaylist(qint64 playlistId)
{
    qobuz_backend_delete_playlist(m_backend, playlistId);
}

void QobuzBackend::addTrackToPlaylist(qint64 playlistId, qint64 trackId)
{
    qobuz_backend_add_track_to_playlist(m_backend, playlistId, trackId);
}

void QobuzBackend::deleteTrackFromPlaylist(qint64 playlistId, qint64 playlistTrackId)
{
    qobuz_backend_delete_track_from_playlist(m_backend, playlistId, playlistTrackId);
}

void QobuzBackend::subscribePlaylist(qint64 playlistId)
{
    qobuz_backend_subscribe_playlist(m_backend, playlistId);
}

void QobuzBackend::unsubscribePlaylist(qint64 playlistId)
{
    qobuz_backend_unsubscribe_playlist(m_backend, playlistId);
}

// ---- fav modification ----

void QobuzBackend::addFavTrack(qint64 trackId)
{
    qobuz_backend_add_fav_track(m_backend, trackId);
}

void QobuzBackend::removeFavTrack(qint64 trackId)
{
    qobuz_backend_remove_fav_track(m_backend, trackId);
}

void QobuzBackend::addFavAlbum(const QString &albumId)
{
    qobuz_backend_add_fav_album(m_backend, albumId.toUtf8().constData());
}

void QobuzBackend::removeFavAlbum(const QString &albumId)
{
    qobuz_backend_remove_fav_album(m_backend, albumId.toUtf8().constData());
}

void QobuzBackend::addFavArtist(qint64 artistId)
{
    qobuz_backend_add_fav_artist(m_backend, artistId);
}

void QobuzBackend::removeFavArtist(qint64 artistId)
{
    qobuz_backend_remove_fav_artist(m_backend, artistId);
}

void QobuzBackend::downloadTrack(qint64 trackId, int formatId)
{
    const QByteArray json = buildDownloadSettingsJson();
    qobuz_backend_download_track(m_backend, trackId, formatId, json.constData());
}

void QobuzBackend::downloadAlbum(const QString &albumId, int formatId)
{
    const QByteArray json = buildDownloadSettingsJson();
    qobuz_backend_download_album(m_backend, albumId.toUtf8().constData(), formatId, json.constData());
}

void QobuzBackend::downloadPlaylist(qint64 playlistId, int formatId)
{
    const QByteArray json = buildDownloadSettingsJson();
    qobuz_backend_download_playlist(m_backend, playlistId, formatId, json.constData());
}

void QobuzBackend::retryDownload(const QString &kind, const QString &id,
                                 const QJsonArray &trackIds,
                                 const QJsonArray &playlistTrackIds,
                                 int formatId,
                                 quint64 sourceTransferId)
{
    const QByteArray idsJson = QJsonDocument(trackIds).toJson(QJsonDocument::Compact);
    const QByteArray playlistIdsJson =
        QJsonDocument(playlistTrackIds).toJson(QJsonDocument::Compact);
    const QByteArray settingsJson = buildDownloadSettingsJson();
    qobuz_backend_retry_download(
        m_backend,
        kind.toUtf8().constData(),
        id.toUtf8().constData(),
        formatId,
        idsJson.constData(),
        playlistIdsJson.constData(),
        settingsJson.constData(),
        sourceTransferId);
}

void QobuzBackend::cancelDownload(quint64 transferId)
{
    qobuz_backend_cancel_download(m_backend, transferId);
}

void QobuzBackend::cancelAllDownloads()
{
    qobuz_backend_cancel_all_downloads(m_backend);
}

// ---- playback ----

void QobuzBackend::playTrack(qint64 trackId, int formatId, quint64 requestId)
{
    qobuz_backend_play_track(m_backend, trackId, formatId, requestId);
}

void QobuzBackend::cancelPlaybackRequest(quint64 requestId)
{
    qobuz_backend_cancel_playback_request(m_backend, requestId);
}

void QobuzBackend::pause()
{
    qobuz_backend_pause(m_backend);
}

void QobuzBackend::resume()
{
    qobuz_backend_resume(m_backend);
}

void QobuzBackend::stop()
{
    qobuz_backend_stop(m_backend);
}

void QobuzBackend::setVolume(int volume)
{
    qobuz_backend_set_volume(m_backend, static_cast<quint8>(qBound(0, volume, 100)));
}

void QobuzBackend::seek(quint64 positionSecs)
{
    qobuz_backend_seek(m_backend, positionSecs);
    if (m_positionTimer && !m_positionTimer->isActive() && state() == 2) {
        QTimer::singleShot(80, this, [this] {
            emit positionChanged(position(), duration());
        });
    }
}

void QobuzBackend::seekMs(quint64 positionMs)
{
    qobuz_backend_seek_ms(m_backend, positionMs);
    if (m_positionTimer && !m_positionTimer->isActive() && state() == 2) {
        QTimer::singleShot(80, this, [this] {
            emit positionChanged(position(), duration());
        });
    }
}

quint64 QobuzBackend::position() const { return qobuz_backend_get_position(m_backend); }
quint64 QobuzBackend::positionMs() const { return qobuz_backend_get_position_ms(m_backend); }
quint64 QobuzBackend::duration() const { return qobuz_backend_get_duration(m_backend); }
int     QobuzBackend::volume()   const { return qobuz_backend_get_volume(m_backend); }
int     QobuzBackend::state()    const { return qobuz_backend_get_state(m_backend); }

// ---- private slots ----

void QobuzBackend::onPositionTick()
{
    if (state() == 0) {
        if (m_positionTimer)
            m_positionTimer->stop();
        return;
    }
    emit positionChanged(position(), duration());
}

void QobuzBackend::onEvent(int eventType, const QString &json)
{
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isObject()) {
        emit error(tr("Malformed response from backend"));
        return;
    }
    const QJsonObject obj = doc.object();

    switch (eventType) {
    case EV_LOGIN_OK:
    case EV_LOGIN_ERR: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        if (requestId != 0 && requestId != m_activeLoginRequest)
            break;
        if (requestId != 0)
            m_activeLoginRequest = 0;
        if (eventType == EV_LOGIN_OK) {
            emit loginSuccess(
                obj["token"].toString(),
                obj["refresh_token"].toString(),
                static_cast<qint64>(obj["expires_at"].toDouble()),
                obj["user"].toObject());
        } else {
            emit loginError(obj["error"].toString());
        }
        break;
    }
    case EV_AUTH_REFRESH_OK:
        emit authRefreshSuccess(
            obj["token"].toString(),
            obj["refresh_token"].toString(),
            static_cast<qint64>(obj["expires_at"].toDouble()));
        break;
    case EV_AUTH_REFRESH_FAILED:
        emit authRefreshFailed(obj["error"].toString());
        break;
    case EV_AUTH_EXPIRED:
        emit authExpired(obj["error"].toString());
        break;
    case EV_SEARCH_OK:
        emit searchResult(obj);
        break;
    case EV_MOST_POPULAR_OK:
        emit mostPopularResult(obj);
        break;
    case EV_SEARCH_ERR: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const QString message = obj["error"].toString();
        if (requestId != 0)
            emit searchFailed(requestId, obj["_kind"].toString(), message);
        else
            emit error(message);
        break;
    }
    case EV_ALBUM_OK: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const bool background = obj["_background"].toBool();
        if (background) {
            emit albumLookupLoaded(obj);
        } else if (requestId == 0 || requestId == m_latestNavRequest) {
            emit albumLookupLoaded(obj);
            emit albumLoaded(obj);
        }
        break;
    }
    case EV_ALBUM_ERR: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const bool background = obj["_background"].toBool();
        if (background)
            emit error(tr("Could not queue album: %1").arg(obj["error"].toString()));
        else if (requestId == 0 || requestId == m_latestNavRequest)
            emit error(obj["error"].toString());
        break;
    }
    case EV_ARTIST_OK: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        if (requestId == 0 || requestId == m_latestNavRequest)
            emit artistLoaded(obj);
        break;
    }
    case EV_ARTIST_RELEASES_OK:
        emit artistReleasesLoaded(
            obj["release_type"].toString(),
            obj["items"].toArray(),
            obj["has_more"].toBool(),
            obj["offset"].toInt(),
            static_cast<qint64>(obj["artist_id"].toDouble())
        );
        break;
    case EV_ARTIST_RELEASES_ERR:
        emit artistReleasesFailed(
            obj["release_type"].toString(),
            static_cast<qint64>(obj["artist_id"].toDouble()),
            obj["offset"].toInt(),
            obj["error"].toString()
        );
        break;
    case EV_DEEP_SHUFFLE_OK:
        emit deepShuffleTracksLoaded(
            obj["tracks"].toArray(),
            static_cast<quint64>(obj["_request_id"].toDouble())
        );
        break;
    case EV_DYNAMIC_SUGGEST_OK:
        emit dynamicSuggestionsLoaded(obj);
        break;
    case EV_GENRES_OK:
        emit genresLoaded(obj);
        break;
    case EV_FEATURED_ALBUMS_OK:
        emit featuredAlbumsLoaded(obj);
        break;
    case EV_FEATURED_PLAYLISTS_OK:
        emit featuredPlaylistsLoaded(obj);
        break;
    case EV_DISCOVER_PLAYLISTS_OK:
        emit discoverPlaylistsLoaded(obj);
        break;
    case EV_PLAYLIST_SEARCH_OK:
        emit playlistSearchLoaded(obj);
        break;
    case EV_AWARDS_OK:
        emit awardsLoaded(obj);
        break;
    case EV_AWARDS_ERR:
        emit awardsFailed(obj["error"].toString(), obj["offset"].toInt());
        break;
    case EV_AWARD_ALBUMS_OK:
        emit awardAlbumsLoaded(obj);
        break;
    case EV_AWARD_ALBUMS_ERR:
        emit awardAlbumsFailed(
            obj["award_id"].toString(),
            obj["genre_ids"].toString(),
            obj["offset"].toInt(),
            obj["error"].toString(),
            static_cast<quint64>(obj["_request_id"].toDouble()));
        break;
    case EV_ARTIST_ERR: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        if (requestId == 0 || requestId == m_latestNavRequest)
            emit error(obj["error"].toString());
        break;
    }
    case EV_PLAYLIST_OK: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const int offset = obj["tracks"].toObject()["offset"].toInt(0);
        if (offset == 0 && requestId != 0 && requestId != m_latestNavRequest)
            break;
        emit playlistLoaded(obj);
        break;
    }
    case EV_PLAYLIST_ERR: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const int offset = obj["offset"].toInt(0);
        if (requestId == 0 || requestId == m_latestNavRequest || offset == 0) {
            emit error(obj["error"].toString());
            if (offset > 0) {
                emit playlistPageFailed(
                    static_cast<qint64>(obj["playlist_id"].toDouble()),
                    offset, obj["error"].toString());
            }
        } else {
            emit playlistPageFailed(
                static_cast<qint64>(obj["playlist_id"].toDouble()),
                offset, obj["error"].toString());
        }
        break;
    }
    case EV_FAV_TRACKS_OK:
    case EV_FAV_ALBUMS_OK:
    case EV_FAV_ARTISTS_OK: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const quint64 latest = eventType == EV_FAV_TRACKS_OK
            ? m_latestFavTracksRequest
            : eventType == EV_FAV_ALBUMS_OK ? m_latestFavAlbumsRequest
                                            : m_latestFavArtistsRequest;
        if (requestId != 0 && requestId != latest)
            break;
        if (eventType == EV_FAV_TRACKS_OK)
            emit favTracksLoaded(obj);
        else if (eventType == EV_FAV_ALBUMS_OK)
            emit favAlbumsLoaded(obj);
        else
            emit favArtistsLoaded(obj);
        break;
    }
    case EV_FAV_TRACKS_ERR:
    case EV_FAV_ALBUMS_ERR:
    case EV_FAV_ARTISTS_ERR: {
        const quint64 requestId = static_cast<quint64>(obj["_request_id"].toDouble());
        const quint64 latest = eventType == EV_FAV_TRACKS_ERR
            ? m_latestFavTracksRequest
            : eventType == EV_FAV_ALBUMS_ERR ? m_latestFavAlbumsRequest
                                             : m_latestFavArtistsRequest;
        if (requestId != 0 && requestId != latest)
            break;
        if (eventType == EV_FAV_TRACKS_ERR)
            emit favTracksFailed(obj["error"].toString(), obj["offset"].toInt());
        else if (eventType == EV_FAV_ALBUMS_ERR)
            emit favAlbumsFailed(obj["error"].toString(), obj["offset"].toInt());
        else
            emit favArtistsFailed(obj["error"].toString(), obj["offset"].toInt());
        break;
    }
    case EV_PLAYLISTS_OK:
        emit userPlaylistsLoaded(obj);
        break;
    case EV_TRACK_CHANGED:
        emit trackChanged(obj);
        break;
    case EV_TRACK_LYRICS_OK:
        emit trackLyricsLoaded(
            static_cast<qint64>(obj["track_id"].toDouble()),
            obj["lyrics"].toString(),
            static_cast<quint64>(obj["_request_id"].toDouble()));
        break;
    case EV_TRACK_LYRICS_ERR:
        emit trackLyricsFailed(
            static_cast<qint64>(obj["track_id"].toDouble()),
            obj["error"].toString(),
            static_cast<quint64>(obj["_request_id"].toDouble()));
        break;
    case EV_STATE_CHANGED: {
        const QString state = obj["state"].toString();
        if (state == QStringLiteral("playing")) {
            if (m_positionTimer && !m_positionTimer->isActive()) {
                m_positionTimer->start();
                emit positionChanged(position(), duration());
            }
        } else if (m_positionTimer) {
            m_positionTimer->stop();
        }
        emit stateChanged(state);
        break;
    }
    case EV_PLAYBACK_STARTED:
        emit playbackStarted(
            static_cast<quint64>(obj["request_id"].toDouble()),
            static_cast<qint64>(obj["track_id"].toDouble()));
        break;
    case EV_PLAYBACK_FINISHED: {
        const QString reason = obj["reason"].toString();
        const QString error = obj["error"].toString();
        emit playbackFinished(
            static_cast<quint64>(obj["request_id"].toDouble()),
            static_cast<qint64>(obj["track_id"].toDouble()),
            reason,
            error);
        if (reason == QStringLiteral("eof"))
            emit trackFinished();
        break;
    }
    case EV_PREFETCH_READY:
        emit prefetchReady(static_cast<quint64>(obj["request_id"].toDouble()));
        break;
    case EV_PREFETCH_FAILED:
        emit prefetchFailed(
            static_cast<quint64>(obj["request_id"].toDouble()),
            obj["error"].toString());
        break;
    case EV_PLAYLIST_CREATED:
        emit playlistCreated(obj);
        break;
    case EV_PLAYLIST_UPDATED:
        emit playlistUpdated(
            static_cast<qint64>(obj["playlist_id"].toDouble()),
            obj["name"].toString());
        break;
    case EV_PLAYLIST_DUPLICATED:
        emit playlistDuplicated(obj);
        break;
    case EV_PLAYLIST_DELETED:
        emit playlistDeleted(obj);
        break;
    case EV_PLAYLIST_TRACK_ADDED:
        emit playlistTrackAdded(static_cast<qint64>(obj["playlist_id"].toDouble()));
        break;
    case EV_PLAYLIST_SUBSCRIBED:
        emit playlistSubscribed(static_cast<qint64>(obj["playlist_id"].toDouble()));
        break;
    case EV_PLAYLIST_UNSUBSCRIBED:
        emit playlistUnsubscribed(static_cast<qint64>(obj["playlist_id"].toDouble()));
        break;
    case EV_USER_OK:
        emit userLoaded(obj);
        break;
    case EV_DOWNLOAD_STARTED:
        emit downloadStarted(obj);
        break;
    case EV_DOWNLOAD_PROGRESS:
        emit downloadProgress(obj);
        break;
    case EV_DOWNLOAD_FINISHED:
        emit downloadFinished(obj);
        break;
    case EV_DOWNLOAD_FAILED:
        emit downloadFailed(obj);
        break;
    case EV_DOWNLOAD_CANCELLED:
        emit downloadCancelled(obj);
        break;
    case EV_GENERIC_ERR:
    case EV_TRACK_URL_ERR:
        emit error(obj["error"].toString());
        break;
    default:
        break;
    }
}

// ---- static trampoline ----

void QobuzBackend::eventTrampoline(void *userdata, int eventType, const char *json)
{
    auto *self = static_cast<QobuzBackend *>(userdata);
    // Marshal from Rust thread → Qt main thread
    QMetaObject::invokeMethod(
        self,
        "onEvent",
        Qt::QueuedConnection,
        Q_ARG(int, eventType),
        Q_ARG(QString, QString::fromUtf8(json))
    );
}
