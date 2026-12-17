#include "tracks.hpp"
#include "../util/settings.hpp"
#include "../util/trackinfo.hpp"
#include "../util/albumqueuehelper.hpp"

#include <QHeaderView>
#include <QMenu>
#include <QAction>
#include <QScrollBar>

namespace List
{

Tracks::Tracks(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QTreeView(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    m_model = new TrackListModel(this);
    m_albumQueueHelper = new AlbumQueueHelper(m_backend, m_queue, this);
    setModel(m_model);

    setRootIsDecorated(false);
    setAlternatingRowColors(true);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setSortingEnabled(true);
    setContextMenuPolicy(Qt::CustomContextMenu);
    sortByColumn(TrackListModel::ColNumber, Qt::AscendingOrder);

    header()->setStretchLastSection(false);
    header()->setSectionResizeMode(TrackListModel::ColTitle,    QHeaderView::Stretch);
    header()->setSectionResizeMode(TrackListModel::ColArtist,   QHeaderView::Stretch);
    header()->setSectionResizeMode(TrackListModel::ColAlbum,    QHeaderView::Stretch);
    header()->setSectionResizeMode(TrackListModel::ColNumber,   QHeaderView::ResizeToContents);
    header()->setSectionResizeMode(TrackListModel::ColDuration, QHeaderView::ResizeToContents);

    connect(this, &QTreeView::doubleClicked,
            this, &Tracks::onDoubleClicked);
    connect(this, &QTreeView::customContextMenuRequested,
            this, &Tracks::onContextMenu);
    connect(m_model, &QAbstractItemModel::modelReset, this, [this] {
        for (int row : m_model->discHeaderRows())
            setFirstColumnSpanned(row, {}, true);
        setSortingEnabled(!m_model->hasMultipleDiscs());
        applyFilter();
    });
    connect(m_model, &QAbstractItemModel::rowsInserted, this, [this] {
        applyFilter();
    });
    connect(m_model, &QAbstractItemModel::rowsRemoved, this, [this] {
        applyFilter();
    });
    connect(m_model, &QAbstractItemModel::layoutChanged, this, [this] {
        applyFilter();
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged,
            this, [this](int) { maybeLoadMorePlaylistTracks(); });

    connect(m_backend, &QobuzBackend::playlistLoaded, this,
            [this](const QJsonObject &playlist) {
        if (!m_pendingPlayAll)
            return;

        const qint64 id = static_cast<qint64>(playlist["id"].toDouble());
        if (id != m_playlistId)
            return;

        if (!playlist["full_load"].toBool())
            return;

        m_pendingPlayAll = false;
        const bool shuffle = m_pendingPlayAllShuffle;
        m_pendingPlayAllShuffle = false;
        int startRow = m_pendingPlayRow;
        const qint64 wantedTrackId = m_pendingPlayTrackId;
        m_pendingPlayRow = 0;
        m_pendingPlayTrackId = 0;

        const QJsonArray items = playlist["tracks"].toObject()["items"].toArray();
        if (items.isEmpty())
            return;

        const qint64 wantedPlaylistTrackId = m_pendingPlayPlaylistTrackId;
        m_pendingPlayPlaylistTrackId = 0;
        if (wantedPlaylistTrackId > 0) {
            for (int i = 0; i < items.size(); ++i) {
                if (static_cast<qint64>(items[i].toObject()["playlist_track_id"].toDouble())
                    == wantedPlaylistTrackId) {
                    startRow = i;
                    break;
                }
            }
        } else if (wantedTrackId > 0) {
            for (int i = 0; i < items.size(); ++i) {
                if (static_cast<qint64>(items[i].toObject()["id"].toDouble()) == wantedTrackId) {
                    startRow = i;
                    break;
                }
            }
        }
        m_fullLoadConsumedPlaylistId = id;

        m_applyingPendingPlay = true;
        m_queue->setContext(items, startRow);
        if (shuffle && !m_queue->shuffleEnabled())
            m_queue->shuffleNow();
        m_applyingPendingPlay = false;

        const quint64 startUid = m_queue->startEntryUid();
        const QJsonObject first = m_queue->trackForEntry(startUid);
        const qint64 firstId = static_cast<qint64>(first["id"].toDouble());
        if (firstId > 0)
            emit playTrackRequested(firstId);
    });

    connect(m_queue, &PlayQueue::queueChanged, this, [this] {
        if (m_pendingPlayAll && !m_applyingPendingPlay
            && m_queue->contextGeneration() != m_pendingContextGeneration)
            clearPendingPlay();
    });

}

void Tracks::clearPendingPlay()
{
    m_pendingPlayAll = false;
    m_pendingPlayAllShuffle = false;
    m_pendingPlayRow = 0;
    m_pendingPlayTrackId = 0;
    m_pendingPlayPlaylistTrackId = 0;
    m_pendingContextGeneration = 0;
}

bool Tracks::takePlaybackFullLoad(qint64 playlistId)
{
    if (m_fullLoadConsumedPlaylistId != playlistId)
        return false;
    m_fullLoadConsumedPlaylistId = 0;
    return true;
}

void Tracks::loadTracks(const QJsonArray &tracks)
{
    m_pendingRestoreTrackId = 0;
    m_pendingRestoreScroll = 0;
    m_pendingRestoreActive = false;
    setPlaylistContext(0);
    clearPendingPlay();
    setFilterText(QString());
    setColumnHidden(TrackListModel::ColAlbum, false);
    m_model->setTracks(tracks, false, /*useSequential=*/true);
}

void Tracks::appendTracks(const QJsonArray &tracks)
{
    if (tracks.isEmpty())
        return;
    m_model->appendTracks(tracks, false, /*useSequential=*/true);
    applyPendingRestore();
}

void Tracks::loadAlbum(const QJsonObject &album)
{
    m_pendingRestoreTrackId = 0;
    m_pendingRestoreScroll = 0;
    m_pendingRestoreActive = false;
    setPlaylistContext(0);
    clearPendingPlay();
    setFilterText(QString());
    setColumnHidden(TrackListModel::ColAlbum, true);
    const QJsonArray items = album["tracks"].toObject()["items"].toArray();
    m_model->setTracks(items); // album: use track_number
}

void Tracks::loadPlaylist(const QJsonObject &playlist)
{
    m_pendingRestoreTrackId = 0;
    m_pendingRestoreScroll = 0;
    m_pendingRestoreActive = false;
    clearPendingPlay();
    setFilterText(QString());
    setColumnHidden(TrackListModel::ColAlbum, false);
    const qint64 id     = static_cast<qint64>(playlist["id"].toDouble());
    const qint64 ownId  = static_cast<qint64>(playlist["owner"].toObject()["id"].toDouble());
    const qint64 myId   = AppSettings::instance().userId();
    const bool isOwned  = (myId > 0 && ownId == myId);
    setPlaylistContext(id, isOwned);
    const QJsonObject tracksObj = playlist["tracks"].toObject();
    const QJsonArray items = tracksObj["items"].toArray();
    const int offset = tracksObj["offset"].toInt(0);
    m_playlistTrackTotal = tracksObj["total"].toInt(items.size());
    m_playlistLoadedCount = offset + items.size();
    m_playlistLoadingMore = false;
    m_playlistLoadFailed = false;
    m_model->setTracks(items, /*usePosition=*/true);
    maybeLoadMorePlaylistTracks();
}

void Tracks::appendPlaylistPage(const QJsonObject &playlist)
{
    if (m_playlistId <= 0)
        return;

    const qint64 id = static_cast<qint64>(playlist["id"].toDouble());
    if (id != m_playlistId)
        return;

    const QJsonObject tracksObj = playlist["tracks"].toObject();
    const QJsonArray items = tracksObj["items"].toArray();
    const int offset = tracksObj["offset"].toInt(m_playlistLoadedCount);
    const int total = tracksObj["total"].toInt(m_playlistTrackTotal);

    if (total > 0)
        m_playlistTrackTotal = total;

    // Ignore stale/duplicate pages.
    if (offset < m_playlistLoadedCount) {
        m_playlistLoadingMore = false;
        return;
    }

    if (!items.isEmpty()) {
        m_model->appendTracks(items, /*usePosition=*/true);
        m_playlistLoadedCount = offset + items.size();
        m_playlistLoadFailed = false;
    } else {
        // An empty page before the advertised total must not refetch the same
        // offset in a tight loop.
        m_playlistLoadedCount = qMax(m_playlistLoadedCount, offset);
        if (m_playlistTrackTotal > m_playlistLoadedCount)
            m_playlistLoadFailed = true;
    }

    m_playlistLoadingMore = false;
    applyPendingRestore();
    maybeLoadMorePlaylistTracks();
}

void Tracks::loadSearchTracks(const QJsonArray &tracks)
{
    m_pendingRestoreTrackId = 0;
    m_pendingRestoreScroll = 0;
    m_pendingRestoreActive = false;
    setPlaylistContext(0);
    clearPendingPlay();
    setFilterText(QString());
    setColumnHidden(TrackListModel::ColAlbum, false);
    m_model->setTracks(tracks, false, /*useSequential=*/true);
}

void Tracks::setFilterText(const QString &text)
{
    const QString needle = text.trimmed();
    if (needle == m_filterText)
        return;
    m_filterText = needle;
    applyFilter();
}

void Tracks::applyFilter()
{
    if (!m_model)
        return;
    const int rows = m_model->rowCount();
    const bool active = !m_filterText.isEmpty();
    QVector<bool> visibleRows(rows, !active);
    int visibleTracks = 0;
    int totalTracks = 0;

    for (int row = 0; row < rows; ++row) {
        const TrackItem &item = m_model->trackAt(row);
        if (item.isDiscHeader)
            continue;
        ++totalTracks;
        const bool match = !active
            || item.title.contains(m_filterText, Qt::CaseInsensitive)
            || item.artist.contains(m_filterText, Qt::CaseInsensitive)
            || item.album.contains(m_filterText, Qt::CaseInsensitive);
        visibleRows[row] = match;
        if (match)
            ++visibleTracks;
    }
    if (active) {
        for (int row = 0; row < rows; ++row) {
            if (!m_model->trackAt(row).isDiscHeader)
                continue;
            bool showHeader = false;
            for (int next = row + 1; next < rows; ++next) {
                if (m_model->trackAt(next).isDiscHeader)
                    break;
                if (visibleRows[next]) {
                    showHeader = true;
                    break;
                }
            }
            visibleRows[row] = showHeader;
        }
    }

    for (int row = 0; row < rows; ++row)
        setRowHidden(row, QModelIndex(), !visibleRows[row]);

    if (selectionModel()) {
        const QModelIndexList selected = selectionModel()->selectedRows();
        for (const QModelIndex &index : selected) {
            if (index.isValid() && index.row() >= 0 && index.row() < rows
                && !visibleRows[index.row()]) {
                selectionModel()->select(
                    index,
                    QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
            }
        }
    }

    m_visibleTrackCount = visibleTracks;
    m_totalTrackCount = totalTracks;
    emit filterChanged(m_visibleTrackCount, m_totalTrackCount);
    if (active)
        maybeLoadMorePlaylistTracks();
}

void Tracks::onPlaylistPageFailed(qint64 playlistId, int offset, const QString &)
{
    if (playlistId != m_playlistId || offset != m_playlistLoadedCount)
        return;
    m_playlistLoadingMore = false;
    m_playlistLoadFailed = true;
}

void Tracks::setPlaylistContext(qint64 playlistId, bool isOwned)
{
    if (m_playlistId != playlistId) {
        clearPendingPlay();
        m_playlistLoadingMore = false;
    }
    m_playlistId = playlistId;
    m_playlistIsOwned = isOwned;
    if (playlistId <= 0) {
        m_playlistTrackTotal = 0;
        m_playlistLoadedCount = 0;
    }
}

void Tracks::setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists)
{
    m_userPlaylists = playlists;
}

qint64 Tracks::selectedTrackId() const
{
    if (!currentIndex().isValid())
        return 0;
    return m_model->data(currentIndex(), TrackListModel::TrackIdRole).toLongLong();
}

int Tracks::verticalScrollPosition() const
{
    return verticalScrollBar() ? verticalScrollBar()->value() : 0;
}

void Tracks::restoreViewState(qint64 trackId, int scrollPosition)
{
    m_pendingRestoreTrackId = qMax<qint64>(0, trackId);
    m_pendingRestoreScroll = qMax(0, scrollPosition);
    m_pendingRestoreActive = true;
    applyPendingRestore();
}

void Tracks::applyPendingRestore()
{
    if (!m_pendingRestoreActive)
        return;
    bool trackFound = m_pendingRestoreTrackId <= 0;
    if (m_pendingRestoreTrackId > 0) {
        for (int row = 0; row < m_model->rowCount(); ++row) {
            const QModelIndex idx = m_model->index(row, TrackListModel::ColTitle);
            if (m_model->data(idx, TrackListModel::TrackIdRole).toLongLong()
                == m_pendingRestoreTrackId) {
                setCurrentIndex(idx);
                trackFound = true;
                break;
            }
        }
    }
    if (trackFound && verticalScrollBar()) {
        verticalScrollBar()->setValue(qMin(m_pendingRestoreScroll,
                                           verticalScrollBar()->maximum()));
        m_pendingRestoreTrackId = 0;
        m_pendingRestoreScroll = 0;
        m_pendingRestoreActive = false;
        return;
    }
    // The selected item is on a later page; sit at the current bottom so
    // playlist pagination fetches the page containing it.
    if (verticalScrollBar())
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
}

void Tracks::setPlayingTrackId(qint64 id)
{
    m_model->setPlayingId(id);
}

void Tracks::setFavTrackIds(const QSet<qint64> &ids)
{
    m_model->setFavIds(ids);
}

void Tracks::addFavTrackId(qint64 id)
{
    m_model->addFavId(id);
}

void Tracks::removeFavTrackId(qint64 id)
{
    m_model->removeFavId(id);
}

void Tracks::playAll(bool shuffle)
{
    const QJsonArray tracks = m_model->currentTracksJson();
    if (tracks.isEmpty()) return;

    clearPendingPlay();
    if (m_playlistId > 0 && m_playlistTrackTotal > tracks.size()) {
        m_pendingPlayAll = true;
        m_pendingPlayAllShuffle = shuffle;
        m_pendingPlayRow = 0;
        m_pendingPlayTrackId = 0;
        m_pendingPlayPlaylistTrackId = 0;
        m_pendingContextGeneration = m_queue->contextGeneration();
        m_backend->getPlaylistAll(m_playlistId);
        return;
    }

    m_queue->setContext(tracks, 0);
    // Shuffle once without touching the global shuffle flag — so a subsequent
    // double-click on a track plays in normal order (unless global shuffle is on).
    if (shuffle && !m_queue->shuffleEnabled())
        m_queue->shuffleNow();
    const QJsonObject first = m_queue->trackForEntry(m_queue->startEntryUid());
    const qint64 firstId = static_cast<qint64>(first["id"].toDouble());
    if (firstId > 0)
        emit playTrackRequested(firstId);
}

void Tracks::maybeLoadMorePlaylistTracks()
{
    if (m_playlistId <= 0)
        return;
    if (m_pendingPlayAll || m_playlistLoadFailed)
        return;
    if (m_playlistLoadingMore)
        return;
    if (m_playlistLoadedCount >= m_playlistTrackTotal)
        return;

    QScrollBar *bar = verticalScrollBar();
    if (!bar)
        return;

    // Start prefetching before the absolute bottom so paging feels seamless.
    constexpr int kPrefetchPx = 180;
    if (bar->maximum() > 0 && bar->value() < (bar->maximum() - kPrefetchPx))
        return;

    m_playlistLoadingMore = true;
    m_backend->getPlaylist(m_playlistId, static_cast<quint32>(m_playlistLoadedCount), 500);
}


void Tracks::onDoubleClicked(const QModelIndex &index)
{
    const qint64 id = m_model->data(index, TrackListModel::TrackIdRole).toLongLong();
    if (id > 0) {
        // Compute filtered row (disc headers excluded from currentTracksJson)
        int filteredRow = 0;
        for (int r = 0; r < index.row(); ++r)
            if (!m_model->trackAt(r).isDiscHeader) ++filteredRow;
        const QJsonArray tracks = m_model->currentTracksJson();
        const qint64 playlistTrackId =
            m_model->data(index, TrackListModel::PlaylistTrackIdRole).toLongLong();
        clearPendingPlay();
        if (m_playlistId > 0 && m_playlistTrackTotal > tracks.size()) {
            m_pendingPlayAll = true;
            m_pendingPlayRow = filteredRow;
            m_pendingPlayTrackId = id;
            m_pendingPlayPlaylistTrackId = playlistTrackId;
            m_pendingContextGeneration = m_queue->contextGeneration();
            m_backend->getPlaylistAll(m_playlistId);
            return;
        }
        m_queue->setContext(tracks, filteredRow);
        emit playTrackRequested(id);
    }
}

void Tracks::onContextMenu(const QPoint &pos)
{
    const QModelIndex index = indexAt(pos);
    if (!index.isValid()) return;

    const qint64      id        = m_model->data(index, TrackListModel::TrackIdRole).toLongLong();
    if (id <= 0) return;  // disc header row
    const QJsonObject trackJson = m_model->data(index, TrackListModel::TrackJsonRole).toJsonObject();

    // Collect selected tracks for multi-select actions
    QList<QJsonObject> selectedTracks;
    const QModelIndexList selected = selectionModel()->selectedRows();
    for (const QModelIndex &sel : selected) {
        const qint64 selId = m_model->data(sel, TrackListModel::TrackIdRole).toLongLong();
        if (selId <= 0) continue;
        selectedTracks.append(m_model->data(sel, TrackListModel::TrackJsonRole).toJsonObject());
    }
    if (selectedTracks.isEmpty())
        selectedTracks.append(trackJson);

    const int selCount = selectedTracks.size();

    QMenu menu(this);

    auto *playNow  = menu.addAction(QIcon(":/res/icons/media-playback-start.svg"), tr("Play now"));
    auto *playNext = menu.addAction(QIcon(":/res/icons/media-skip-forward.svg"),
        selCount > 1 ? tr("Play next (%1 tracks)").arg(selCount) : tr("Play next"));
    auto *addQueue = menu.addAction(QIcon(":/res/icons/media-playlist-append.svg"),
        selCount > 1 ? tr("Add to queue (%1 tracks)").arg(selCount) : tr("Add to queue"));
    auto *download = menu.addAction(
        QIcon(":/res/icons/download.svg"),
        selCount > 1 ? tr("Download selected (%1 tracks)").arg(selCount) : tr("Download track"));
    menu.addSeparator();

    const bool isFav = m_model->isFav(id);
    if (isFav) {
        auto *remFav = menu.addAction(QIcon(":/res/icons/non-starred-symbolic.svg"), tr("Remove from favorites"));
        connect(remFav, &QAction::triggered, this, [this, id] {
            emit favTrackRequested(id, false);
        });
    } else {
        auto *addFav = menu.addAction(QIcon(":/res/icons/starred-symbolic.svg"), tr("Add to favorites"));
        connect(addFav, &QAction::triggered, this, [this, id] {
            emit favTrackRequested(id, true);
        });
    }

    // Compute filtered row for multi-disc albums (disc headers excluded from currentTracksJson)
    int filteredRow = 0;
    for (int r = 0; r < index.row(); ++r)
        if (!m_model->trackAt(r).isDiscHeader) ++filteredRow;
    const qint64 clickedPlaylistTrackId =
        m_model->data(index, TrackListModel::PlaylistTrackIdRole).toLongLong();
    connect(playNow, &QAction::triggered, this, [this, id, filteredRow, clickedPlaylistTrackId] {
        const QJsonArray tracks = m_model->currentTracksJson();
        clearPendingPlay();
        if (m_playlistId > 0 && m_playlistTrackTotal > tracks.size()) {
            m_pendingPlayAll = true;
            m_pendingPlayRow = filteredRow;
            m_pendingPlayTrackId = id;
            m_pendingPlayPlaylistTrackId = clickedPlaylistTrackId;
            m_pendingContextGeneration = m_queue->contextGeneration();
            m_backend->getPlaylistAll(m_playlistId);
            return;
        }
        m_queue->setContext(tracks, filteredRow);
        emit playTrackRequested(id);
    });
    connect(playNext, &QAction::triggered, this, [this, selectedTracks] {
        m_queue->playNextBatch(QJsonArray::fromVariantList(
            QVariantList(selectedTracks.begin(), selectedTracks.end())));
    });
    connect(addQueue, &QAction::triggered, this, [this, selectedTracks] {
        for (const auto &t : selectedTracks)
            m_queue->addToQueue(t);
    });
    connect(download, &QAction::triggered, this, [this, selectedTracks] {
        QVector<qint64> trackIds;
        trackIds.reserve(selectedTracks.size());
        for (const QJsonObject &track : selectedTracks) {
            const qint64 trackId = static_cast<qint64>(track["id"].toDouble());
            if (trackId > 0)
                trackIds.append(trackId);
        }
        if (!trackIds.isEmpty())
            emit downloadTracksRequested(trackIds);
    });

    // Open album / queue album
    const QString albumId = m_model->trackAt(index.row()).albumId;
    if (!albumId.isEmpty()) {
        menu.addSeparator();
        auto *openAlbum = menu.addAction(
            QIcon(":/res/icons/view-media-album-cover.svg"),
            tr("Open album: %1").arg(QString(m_model->trackAt(index.row()).album).replace(QLatin1Char('&'), QStringLiteral("&&"))));
        connect(openAlbum, &QAction::triggered, this, [this, albumId] {
            emit albumRequested(albumId);
        });
        auto *albumNext = menu.addAction(
            QIcon(":/res/icons/media-skip-forward.svg"), tr("Play album next"));
        connect(albumNext, &QAction::triggered, this, [this, albumId] {
            m_albumQueueHelper->request(albumId, AlbumQueueHelper::PlayNext);
        });
        auto *albumQueue = menu.addAction(
            QIcon(":/res/icons/media-playlist-append.svg"), tr("Add album to queue"));
        connect(albumQueue, &QAction::triggered, this, [this, albumId] {
            m_albumQueueHelper->request(albumId, AlbumQueueHelper::AddToQueue);
        });
    }

    // Open artist
    const qint64 artistId = static_cast<qint64>(
        trackJson["performer"].toObject()["id"].toDouble());
    if (artistId > 0) {
        const QString artistName = trackJson["performer"].toObject()["name"].toString();
        auto *openArtist = menu.addAction(
            QIcon(":/res/icons/view-media-artist.svg"),
            tr("Open artist: %1").arg(QString(artistName).replace(QLatin1Char('&'), QStringLiteral("&&"))));
        connect(openArtist, &QAction::triggered, this, [this, artistId] {
            emit artistRequested(artistId);
        });
    }

    // Playlist management
    if (!m_userPlaylists.isEmpty()) {
        menu.addSeparator();
        auto *addToPlMenu = menu.addMenu(
            QIcon(":/res/icons/media-playlist-append.svg"), tr("Add to playlist"));
        for (const auto &pl : m_userPlaylists) {
            const qint64  plId   = pl.first;
            const QString plName = pl.second;
            auto *act = addToPlMenu->addAction(QString(plName).replace(QLatin1Char('&'), QStringLiteral("&&")));
            connect(act, &QAction::triggered, this, [this, id, plId] {
                emit addToPlaylistRequested(id, plId);
            });
        }
    }

    if (m_playlistId > 0 && m_playlistIsOwned) {
        const qint64 playlistTrackId =
            m_model->data(index, TrackListModel::PlaylistTrackIdRole).toLongLong();
        if (playlistTrackId > 0) {
            if (m_userPlaylists.isEmpty()) menu.addSeparator();
            auto *remFromPl = menu.addAction(QIcon(":/res/icons/list-remove.svg"), tr("Remove from this playlist"));
            const qint64 curPlaylistId = m_playlistId;
            connect(remFromPl, &QAction::triggered, this, [this, curPlaylistId, playlistTrackId] {
                emit removeFromPlaylistRequested(curPlaylistId, playlistTrackId);
                m_model->removeTrackByPlaylistId(playlistTrackId);
            });
        }
    }

    // Track info
    menu.addSeparator();
    auto *infoAction = menu.addAction(tr("Track info..."));
    connect(infoAction, &QAction::triggered, this, [this, trackJson] {
        TrackInfoDialog::show(trackJson, this);
    });

    menu.exec(viewport()->mapToGlobal(pos));
}

} // namespace List
