#include "maincontent.hpp"
#include "../util/album.hpp"
#include "../util/pagination.hpp"
#include "../util/style.hpp"

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QPushButton>
#include <QScrollBar>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QTimer>

MainContent::MainContent(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    m_stack = new QStackedWidget(this);
    layout->addWidget(m_stack);

    m_welcome = new QLabel(
        tr("<h2>Welcome to Qobuz</h2>"
           "<p>Select something from the library on the left to get started,<br>"
           "or use the search panel to find music.</p>"),
        this);
    m_welcome->setAlignment(Qt::AlignCenter);

    // Tracks page: context header + track list
    auto *tracksPage = new QWidget(this);
    auto *tracksLayout = new QVBoxLayout(tracksPage);
    tracksLayout->setContentsMargins(0, 0, 0, 0);
    tracksLayout->setSpacing(0);

    m_favTracksHeader = new QWidget(tracksPage);
    m_favTracksHeader->setObjectName(QStringLiteral("pageHeader"));
    m_favTracksHeader->setStyleSheet(AppStyle::pageHeaderStyle());
    auto *favHeaderLayout = new QHBoxLayout(m_favTracksHeader);
    favHeaderLayout->setContentsMargins(14, 10, 14, 10);
    favHeaderLayout->setSpacing(10);
    auto *favTitle = new QLabel(tr("Favorite Tracks"), m_favTracksHeader);
    AppStyle::configurePageTitle(favTitle);
    m_favTracksCount = new QLabel(m_favTracksHeader);
    AppStyle::configurePageCount(m_favTracksCount);
    favHeaderLayout->addWidget(favTitle);
    favHeaderLayout->addWidget(m_favTracksCount);
    favHeaderLayout->addStretch(1);
    m_favTracksHeader->hide();
    tracksLayout->addWidget(m_favTracksHeader);

    m_header = new TrackContextHeader(tracksPage);
    m_header->hide();
    m_playlistFilterBar = new QWidget(tracksPage);
    auto *filterLayout = new QHBoxLayout(m_playlistFilterBar);
    filterLayout->setContentsMargins(12, 5, 12, 5);
    filterLayout->setSpacing(8);
    m_playlistFilter = new QLineEdit(m_playlistFilterBar);
    m_playlistFilter->setPlaceholderText(tr("Find in playlist..."));
    m_playlistFilter->setClearButtonEnabled(true);
    m_playlistFilter->setAccessibleName(tr("Filter playlist tracks"));
    m_playlistFilterCount = new QLabel(m_playlistFilterBar);
    m_playlistFilterCount->setStyleSheet(QStringLiteral("color: #999999;"));
    m_playlistFilterCount->hide();
    filterLayout->addWidget(m_playlistFilter, 1);
    filterLayout->addWidget(m_playlistFilterCount);
    m_playlistFilterBar->hide();
    m_tracks = new List::Tracks(m_backend, queue, tracksPage);
    tracksLayout->addWidget(m_header);
    tracksLayout->addWidget(m_playlistFilterBar);
    tracksLayout->addWidget(m_tracks, 1);
    connect(m_playlistFilter, &QLineEdit::textChanged, this,
            [this](const QString &text) {
        m_tracks->setFilterText(text);
    });
    connect(m_tracks, &List::Tracks::filterChanged, this,
            [this](int visible, int total) {
        if (!m_playlistFilter || !m_playlistFilterCount)
            return;
        if (m_playlistFilter->text().trimmed().isEmpty()) {
            m_playlistFilterCount->hide();
            return;
        }
        m_playlistFilterCount->setText(visible == 0
            ? tr("No matching tracks")
            : tr("%1 of %2 tracks").arg(visible).arg(total));
        m_playlistFilterCount->show();
    });

    connect(m_tracks->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { maybeAutoLoadMoreFavTracks(); });
    connect(m_tracks->verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int, int) { scheduleFavTracksAutoLoadCheck(); });
    connect(m_stack, &QStackedWidget::currentChanged, this, [this](int index) {
        if (index == PageTracks && m_favTracksMode)
            scheduleFavTracksAutoLoadCheck();
    });

    m_favTracksFooter = new QWidget(tracksPage);
    auto *favFooterLayout = new QHBoxLayout(m_favTracksFooter);
    favFooterLayout->setContentsMargins(14, 4, 14, 8);
    favFooterLayout->setSpacing(10);
    m_favTracksStatus = new QLabel(m_favTracksFooter);
    m_favTracksStatus->setStyleSheet(QStringLiteral("color: #999999;"));
    m_favTracksStatus->setWordWrap(true);
    m_favTracksLoadMoreBtn = new QPushButton(tr("Load more tracks"), m_favTracksFooter);
    m_favTracksLoadMoreBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_favTracksLoadMoreBtn->setCursor(Qt::PointingHandCursor);
    favFooterLayout->addWidget(m_favTracksStatus, 1);
    favFooterLayout->addWidget(m_favTracksLoadMoreBtn);
    m_favTracksFooter->hide();
    tracksLayout->addWidget(m_favTracksFooter);
    connect(m_favTracksLoadMoreBtn, &QPushButton::clicked, this, [this] {
        if (m_favTracksLoadMoreFailed) {
            m_favTracksLoadMoreFailed = false;
            m_favTracksLoadingMore = true;
            updateFavTracksFooter();
            emit favTracksRetryRequested(m_favTracksNextOffset, 500);
            return;
        }
        if (m_favTracksLoadingMore || !m_favTracksHasMore)
            return;
        m_favTracksLoadingMore = true;
        m_favTracksLoadMoreFailed = false;
        updateFavTracksFooter();
        emit favTracksLoadMoreRequested(m_favTracksNextOffset, 500);
    });

    QObject::connect(m_header->playButton(),    &QPushButton::clicked,
                     [this] { m_tracks->playAll(false); });
    QObject::connect(m_header->shuffleButton(), &QPushButton::clicked,
                     [this] { m_tracks->playAll(true); });
    QObject::connect(m_header->subtitleButton(), &QPushButton::clicked,
                     [this] {
        const qint64 id = m_header->artistId();
        if (id > 0) emit artistRequested(id);
    });
    QObject::connect(m_header->followButton(), &QPushButton::clicked,
                     [this] {
        const qint64 id = m_header->playlistId();
        if (id <= 0 || m_header->playlistOwned())
            return;
        emit playlistFollowToggled(id, !m_header->playlistFollowed());
    });
    QObject::connect(m_header->downloadButton(), &QPushButton::clicked,
                     [this] {
        const QString albumId = m_header->albumId();
        if (!albumId.isEmpty()) {
            emit downloadAlbumRequested(albumId);
            return;
        }

        const qint64 playlistId = m_header->playlistId();
        if (playlistId > 0)
            emit downloadPlaylistRequested(playlistId);
    });
    QObject::connect(m_header->favButton(), &QPushButton::clicked,
                     [this] {
        const QString albumId = m_header->albumId();
        if (albumId.isEmpty())
            return;
        emit albumFavoriteToggled(albumId, !m_header->albumFaved());
    });
    m_header->setAwardCallback([this](const QJsonObject &award) {
        emit awardRequested(AlbumInfo::awardId(award),
                            AlbumInfo::awardName(award),
                            AlbumInfo::awardPublication(award));
    });

    m_favAlbumsView = new FavoriteAlbumsView(backend, queue, this);
    m_artistList = new FavoriteArtistsView(this);
    m_artistView = new ArtistView(backend, queue, this);
    m_genreBrowser = new GenreBrowserView(backend, queue, this);
    m_awardsView = new AwardsView(backend, queue, this);

    m_stack->addWidget(m_welcome);          // PageWelcome
    m_stack->addWidget(tracksPage);         // PageTracks
    m_stack->addWidget(m_favAlbumsView);    // PageAlbumList
    m_stack->addWidget(m_artistList);       // PageArtistList
    m_stack->addWidget(m_artistView);   // PageArtistDetail
    m_stack->addWidget(m_genreBrowser); // PageGenreBrowser
    m_stack->addWidget(m_awardsView);   // PageAwards

    m_stack->setCurrentIndex(PageWelcome);

    connect(m_favAlbumsView, &FavoriteAlbumsView::albumSelected, this, &MainContent::albumRequested);
    connect(m_favAlbumsView, &FavoriteAlbumsView::artistSelected, this, &MainContent::artistRequested);
    connect(m_favAlbumsView, &FavoriteAlbumsView::downloadAlbumRequested, this, &MainContent::downloadAlbumRequested);
    connect(m_favAlbumsView, &FavoriteAlbumsView::albumFavoriteToggled, this,
            [this](const QString &albumId, bool favorite) {
        if (!favorite)
            m_favAlbumsView->removeAlbum(albumId);
        emit albumFavoriteToggled(albumId, favorite);
    });
    connect(m_favAlbumsView, &FavoriteAlbumsView::loadMoreRequested, this,
            &MainContent::favAlbumsLoadMoreRequested);
    connect(m_favAlbumsView, &FavoriteAlbumsView::retryRequested, this,
            [this](int offset, int limit) { emit favAlbumsRetryRequested(offset, limit); });
    connect(m_artistList, &FavoriteArtistsView::artistSelected, this, &MainContent::artistRequested);
    connect(m_artistList, &FavoriteArtistsView::loadMoreRequested, this,
            &MainContent::favArtistsLoadMoreRequested);
    connect(m_artistList, &FavoriteArtistsView::retryRequested, this,
            [this](int offset, int limit) { emit favArtistsRetryRequested(offset, limit); });
    connect(m_artistView, &ArtistView::albumSelected,      this, &MainContent::albumRequested);
    connect(m_artistView, &ArtistView::artistRequested,    this, &MainContent::artistRequested);
    connect(m_artistView, &ArtistView::playTrackRequested, this, &MainContent::playTrackRequested);
    connect(m_artistView, &ArtistView::favTrackRequested,  this, &MainContent::favTrackRequested);
    connect(m_artistView, &ArtistView::albumFavoriteToggled, this, &MainContent::albumFavoriteToggled);
    connect(m_artistView, &ArtistView::downloadAlbumRequested, this, &MainContent::downloadAlbumRequested);
    connect(m_tracks, &List::Tracks::albumRequested,       this, &MainContent::albumRequested);
    connect(m_tracks, &List::Tracks::artistRequested,      this, &MainContent::artistRequested);
    connect(m_tracks, &List::Tracks::favTrackRequested,    this, &MainContent::favTrackRequested);
    connect(m_genreBrowser, &GenreBrowserView::albumSelected, this, &MainContent::albumRequested);
    connect(m_genreBrowser, &GenreBrowserView::artistSelected, this, &MainContent::artistRequested);
    connect(m_genreBrowser, &GenreBrowserView::playlistSelected, this, &MainContent::playlistRequested);
    connect(m_genreBrowser, &GenreBrowserView::playTrackRequested, this, &MainContent::playTrackRequested);
    connect(m_genreBrowser, &GenreBrowserView::downloadAlbumRequested, this, &MainContent::downloadAlbumRequested);
    connect(m_genreBrowser, &GenreBrowserView::albumFavoriteToggled, this, &MainContent::albumFavoriteToggled);
    connect(m_awardsView, &AwardsView::albumSelected, this, &MainContent::albumRequested);
    connect(m_awardsView, &AwardsView::artistSelected, this, &MainContent::artistRequested);
    connect(m_awardsView, &AwardsView::downloadAlbumRequested, this, &MainContent::downloadAlbumRequested);
    connect(m_awardsView, &AwardsView::albumFavoriteToggled, this, &MainContent::albumFavoriteToggled);
}

void MainContent::showWelcome()
{
    hidePlaylistFilter();
    m_stack->setCurrentIndex(PageWelcome);
}

void MainContent::hidePlaylistFilter()
{
    if (!m_playlistFilterBar)
        return;
    m_playlistFilterBar->hide();
    if (m_playlistFilter) {
        const QSignalBlocker blocker(m_playlistFilter);
        m_playlistFilter->clear();
    }
    if (m_playlistFilterCount) {
        m_playlistFilterCount->clear();
        m_playlistFilterCount->hide();
    }
    if (m_tracks)
        m_tracks->setFilterText(QString());
}

void MainContent::showAlbum(const QJsonObject &album)
{
    hideFavTracksChrome();
    QString albumId = album["id"].toString();
    if (albumId.isEmpty() && album["id"].isDouble())
        albumId = QString::number(static_cast<qint64>(album["id"].toDouble()));
    m_header->setAlbum(album, m_favAlbumIds.contains(albumId));
    m_tracks->loadAlbum(album);
    m_stack->setCurrentIndex(PageTracks);
}

void MainContent::showPlaylist(const QJsonObject &playlist, bool isFollowed, bool isOwned)
{
    hideFavTracksChrome();
    m_header->setPlaylist(playlist, isFollowed, isOwned);
    if (m_playlistFilterBar) {
        {
            const QSignalBlocker blocker(m_playlistFilter);
            m_playlistFilter->clear();
        }
        m_playlistFilterCount->clear();
        m_playlistFilterCount->hide();
        m_playlistFilterBar->show();
    }
    m_tracks->loadPlaylist(playlist);
    m_stack->setCurrentIndex(PageTracks);
}

void MainContent::hideFavTracksChrome()
{
    m_favTracksMode = false;
    m_favTracksHeader->hide();
    m_favTracksFooter->hide();
    m_favTracksLoadingMore = false;
    m_favTracksLoadMoreFailed = false;
    hidePlaylistFilter();
}

void MainContent::maybeAutoLoadMoreFavTracks()
{
    if (!m_favTracksMode || m_favTracksLoadingMore
        || m_favTracksLoadMoreFailed || !m_favTracksHasMore)
        return;
    if (!isVisible() || m_stack->currentIndex() != PageTracks)
        return;
    if (!AutoPagination::atScrollEnd(m_tracks->verticalScrollBar()))
        return;
    m_favTracksLoadingMore = true;
    m_favTracksLoadMoreFailed = false;
    updateFavTracksFooter();
    emit favTracksLoadMoreRequested(m_favTracksNextOffset, 500);
}

void MainContent::scheduleFavTracksAutoLoadCheck()
{
    QTimer::singleShot(0, this, [this] { maybeAutoLoadMoreFavTracks(); });
}

void MainContent::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_favTracksMode)
        scheduleFavTracksAutoLoadCheck();
}

void MainContent::updateFavTracksFooter()
{
    const bool show = m_favTracksLoadingMore || m_favTracksHasMore
        || m_favTracksLoadMoreFailed;
    m_favTracksFooter->setVisible(show);
    if (!show) {
        m_favTracksStatus->clear();
        return;
    }
    if (m_favTracksLoadingMore) {
        m_favTracksStatus->setText(tr("Loading more favorite tracks…"));
        m_favTracksStatus->setStyleSheet(QStringLiteral("color: #999999;"));
        m_favTracksLoadMoreBtn->hide();
        return;
    }
    if (m_favTracksLoadMoreFailed) {
        m_favTracksStatus->setText(tr("Couldn't load more favorite tracks."));
        m_favTracksStatus->setStyleSheet(QStringLiteral("color: #d97777;"));
        m_favTracksLoadMoreBtn->setText(tr("Retry"));
        m_favTracksLoadMoreBtn->show();
        m_favTracksLoadMoreBtn->setEnabled(true);
        return;
    }
    m_favTracksStatus->clear();
    m_favTracksLoadMoreBtn->setText(tr("Load more tracks"));
    m_favTracksLoadMoreBtn->show();
    m_favTracksLoadMoreBtn->setEnabled(true);
}

void MainContent::showFavTracksLoading()
{
    m_header->hide();
    hidePlaylistFilter();
    m_tracks->loadTracks(QJsonArray());
    m_favTracksNextOffset = 0;
    m_favTracksTotal = 0;
    m_favTracksHasMore = false;
    m_favTracksLoadingMore = false;
    m_favTracksLoadMoreFailed = false;
    m_favTracksMode = true;
    m_favTracksHeader->show();
    m_favTracksCount->setText(tr("Loading…"));
    updateFavTracksFooter();
    m_stack->setCurrentIndex(PageTracks);
}

void MainContent::showFavTracksError(const QString &error)
{
    m_header->hide();
    hidePlaylistFilter();
    m_tracks->loadTracks(QJsonArray());
    m_favTracksHeader->show();
    m_favTracksCount->setText(QString());
    m_favTracksNextOffset = 0;
    m_favTracksTotal = 0;
    m_favTracksHasMore = false;
    m_favTracksLoadingMore = false;
    m_favTracksLoadMoreFailed = true;
    m_favTracksMode = true;
    m_favTracksFooter->show();
    m_favTracksStatus->setText(tr("Couldn't load favorite tracks: %1").arg(error));
    m_favTracksStatus->setStyleSheet(QStringLiteral("color: #d97777;"));
    m_favTracksLoadMoreBtn->setText(tr("Retry"));
    m_favTracksLoadMoreBtn->show();
    m_favTracksLoadMoreBtn->setEnabled(true);
    m_stack->setCurrentIndex(PageTracks);
}

void MainContent::onFavTracksLoadMoreFailed(const QString &error)
{
    Q_UNUSED(error);
    m_favTracksLoadingMore = false;
    m_favTracksLoadMoreFailed = true;
    updateFavTracksFooter();
}

void MainContent::showFavTracks(const QJsonObject &result)
{
    const int offset = result["offset"].toInt(0);
    const QJsonArray items = result["items"].toArray();
    const int total = result["total"].toInt(offset + items.size());
    hideFavTracksChrome();
    m_favTracksMode = true;
    m_header->hide();
    if (offset <= 0)
        m_tracks->loadTracks(items);
    else
        m_tracks->appendTracks(items);
    m_favTracksTotal = qMax(0, total);
    m_favTracksNextOffset = offset + items.size();
    m_favTracksHasMore = !items.isEmpty() && m_favTracksNextOffset < m_favTracksTotal;
    m_favTracksHeader->show();
    m_favTracksCount->setText(m_favTracksTotal == 1
        ? tr("1 track") : tr("%1 tracks").arg(m_favTracksTotal));
    updateFavTracksFooter();
    m_stack->setCurrentIndex(PageTracks);
    scheduleFavTracksAutoLoadCheck();
}

void MainContent::showSearchTracks(const QJsonArray &tracks)
{
    hideFavTracksChrome();
    m_header->hide();
    m_tracks->loadSearchTracks(tracks);
    m_stack->setCurrentIndex(PageTracks);
}

void MainContent::showFavAlbums(const QJsonObject &result)
{
    m_favAlbumsView->setPageResult(result);
    m_stack->setCurrentIndex(PageAlbumList);
}

void MainContent::showFavAlbumsLoading()
{
    m_favAlbumsView->showLoading();
    m_stack->setCurrentIndex(PageAlbumList);
}

void MainContent::showFavAlbumsError(const QString &error)
{
    m_favAlbumsView->showError(error);
    m_stack->setCurrentIndex(PageAlbumList);
}

void MainContent::showFavArtists(const QJsonObject &result)
{
    m_artistList->setPageResult(result);
    m_stack->setCurrentIndex(PageArtistList);
}

void MainContent::setFavAlbumsLoadMoreError(const QString &error)
{
    m_favAlbumsView->setLoadMoreError(error);
}

void MainContent::showFavArtistsLoading()
{
    m_artistList->showLoading();
    m_stack->setCurrentIndex(PageArtistList);
}

void MainContent::showFavArtistsError(const QString &error)
{
    m_artistList->showError(error);
    m_stack->setCurrentIndex(PageArtistList);
}

void MainContent::setFavArtistsLoadMoreError(const QString &error)
{
    m_artistList->setLoadMoreError(error);
}

void MainContent::showArtist(const QJsonObject &artist)
{
    m_artistView->setArtist(artist);
    m_stack->setCurrentIndex(PageArtistDetail);
}

void MainContent::updateArtistReleases(const QString &releaseType, const QJsonArray &items, bool hasMore, int offset, qint64 artistId)
{
    m_artistView->setReleases(releaseType, items, hasMore, offset, artistId);
}

void MainContent::onArtistReleasesFailed(const QString &releaseType, qint64 artistId, int offset, const QString &error)
{
    m_artistView->setReleasesFailed(releaseType, artistId, offset, error);
}

void MainContent::setFavArtistIds(const QSet<qint64> &ids)
{
    m_artistView->setFavArtistIds(ids);
}

void MainContent::setFavAlbumIds(const QSet<QString> &ids)
{
    m_favAlbumIds = ids;
    const QString shownAlbumId = m_header->albumId();
    if (!shownAlbumId.isEmpty())
        m_header->setAlbumFaved(m_favAlbumIds.contains(shownAlbumId));
    m_artistView->setFavAlbumIds(m_favAlbumIds);
    m_awardsView->setFavAlbumIds(m_favAlbumIds);
    m_genreBrowser->setFavAlbumIds(m_favAlbumIds);
}

void MainContent::onDeepShuffleTracks(const QJsonArray &tracks, quint64 requestId)
{
    if (m_genreBrowser->tryHandleDeepShuffleTracks(tracks, requestId))
        return;
    m_artistView->onDeepShuffleTracks(tracks, requestId);
}

void MainContent::cancelPendingDeepShuffle()
{
    m_genreBrowser->cancelPendingDeepShuffle();
    m_artistView->cancelPendingDeepShuffle();
}

void MainContent::showGenreBrowser()
{
    m_genreBrowser->ensureGenresLoaded();
    m_genreBrowser->setBrowseMode(GenreBrowserView::BrowseMode::Genres);
    m_stack->setCurrentIndex(PageGenreBrowser);
}

void MainContent::showAwards(const QString &awardId, const QString &awardName,
                             const QString &publicationName)
{
    m_awardsView->showAwards(awardId, awardName, publicationName);
    m_stack->setCurrentIndex(PageAwards);
}

void MainContent::showPlaylistBrowser()
{
    m_genreBrowser->ensureGenresLoaded();
    m_genreBrowser->setBrowseMode(GenreBrowserView::BrowseMode::PlaylistSearch);
    m_stack->setCurrentIndex(PageGenreBrowser);
}

void MainContent::setCurrentPlaylistFollowed(bool followed)
{
    m_header->setPlaylistFollowed(followed);
}

void MainContent::setCurrentPlaylistName(qint64 playlistId, const QString &name)
{
    if (playlistId > 0 && m_header->playlistId() == playlistId)
        m_header->setPlaylistName(name);
}
