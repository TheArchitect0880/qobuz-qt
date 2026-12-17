#include "view.hpp"
#include "../../util/album.hpp"
#include "../../util/clipboard.hpp"
#include "../../util/colors.hpp"
#include "../../util/pagination.hpp"
#include "../../util/style.hpp"
#include "../../util/trackinfo.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QHeaderView>
#include <QFont>
#include <QJsonArray>
#include <QMenu>
#include <QScrollBar>
#include <QShowEvent>
#include <QDateTime>
#include <QLabel>
#include <QTimer>

static constexpr int IdRole   = Qt::UserRole + 1;
static constexpr int TypeRole = Qt::UserRole + 2;
static constexpr int JsonRole = Qt::UserRole + 3;
static constexpr quint32 SearchPageSize = 20;

namespace SidePanel
{

// ---- SearchTab ----

SearchTab::SearchTab(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    // Search bar
    auto *barLayout = new QHBoxLayout;
    m_searchBox     = new QLineEdit(this);
    m_searchBox->setPlaceholderText(tr("Search Qobuz or paste an album link..."));
    m_searchBox->setClearButtonEnabled(true);
    m_searchBtn = new QPushButton(tr("Search"), this);
    barLayout->addWidget(m_searchBox);
    barLayout->addWidget(m_searchBtn);
    layout->addLayout(barLayout);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setAlignment(Qt::AlignCenter);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setStyleSheet(QStringLiteral("color: #aaa; padding: 4px;"));
    m_statusLabel->hide();
    layout->addWidget(m_statusLabel);

    // Result tabs
    m_resultTabs = new QTabWidget(this);

    m_topResults = new QTreeWidget(this);
    m_topResults->setHeaderLabels({tr(""), tr("Top Result"), tr("Info")});
    m_topResults->setRootIsDecorated(false);
    m_topResults->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_topResults->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_topResults->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_topResults->header()->setStretchLastSection(false);
    m_topResults->setContextMenuPolicy(Qt::CustomContextMenu);

    m_trackResults  = new QTreeWidget(this);
    m_trackResults->setHeaderLabels({tr("Title"), tr("Artist"), tr("Album")});
    m_trackResults->setRootIsDecorated(false);
    m_trackResults->setContextMenuPolicy(Qt::CustomContextMenu);

    m_albumResults  = new QTreeWidget(this);
    m_albumResults->setHeaderLabels({tr(""), tr("Album"), tr("Artist")});
    m_albumResults->setRootIsDecorated(false);
    m_albumResults->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_albumResults->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_albumResults->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_albumResults->header()->setStretchLastSection(false);
    m_albumResults->setContextMenuPolicy(Qt::CustomContextMenu);

    m_artistResults = new QTreeWidget(this);
    m_artistResults->setHeaderLabels({tr("Artist")});
    m_artistResults->setRootIsDecorated(false);
    m_artistResults->setContextMenuPolicy(Qt::CustomContextMenu);

    m_resultTabs->addTab(m_topResults, tr("Top Results"));
    m_resultTabs->addTab(m_trackResults,  tr("Tracks"));
    m_resultTabs->addTab(m_albumResults,  tr("Albums"));
    m_resultTabs->addTab(m_artistResults, tr("Artists"));
    layout->addWidget(m_resultTabs);

    auto *loadMoreRow = new QHBoxLayout;
    loadMoreRow->setContentsMargins(0, 2, 0, 0);
    loadMoreRow->addStretch(1);
    m_loadMoreBtn = new QPushButton(tr("Load more results"), this);
    m_loadMoreBtn->setObjectName(QStringLiteral("searchLoadMoreButton"));
    m_loadMoreBtn->setAccessibleName(tr("Load more search results"));
    m_loadMoreBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_loadMoreBtn->setCursor(Qt::PointingHandCursor);
    m_loadMoreBtn->hide();
    loadMoreRow->addWidget(m_loadMoreBtn);
    loadMoreRow->addStretch(1);
    layout->addLayout(loadMoreRow);

    connect(m_searchBtn, &QPushButton::clicked,  this, &SearchTab::onSearchSubmit);
    connect(m_searchBox, &QLineEdit::returnPressed, this, &SearchTab::onSearchSubmit);
    connect(m_loadMoreBtn, &QPushButton::clicked, this, &SearchTab::onLoadMoreClicked);

    connect(m_backend, &QobuzBackend::searchResult, this, &SearchTab::onSearchResult);
    connect(m_backend, &QobuzBackend::mostPopularResult, this, &SearchTab::onMostPopularResult);
    connect(m_backend, &QobuzBackend::searchFailed, this, &SearchTab::onSearchFailed);

    connect(m_resultTabs, &QTabWidget::currentChanged, this, [this](int) {
        updateSearchLoadMore();
        QTimer::singleShot(0, this, [this] { maybeLoadMoreAtEnd(); });
    });
    for (QTreeWidget *tree : {m_topResults, m_trackResults, m_albumResults, m_artistResults}) {
        connect(tree, &QTreeWidget::itemDoubleClicked, this, &SearchTab::onItemDoubleClicked);
        connect(tree, &QTreeWidget::itemActivated, this, &SearchTab::onItemDoubleClicked);
    }
    for (QTreeWidget *tree : {m_trackResults, m_albumResults, m_artistResults}) {
        connect(tree->verticalScrollBar(), &QScrollBar::valueChanged, this,
                [this](int) { maybeLoadMoreAtEnd(); });
        connect(tree->verticalScrollBar(), &QScrollBar::rangeChanged, this,
                [this](int, int) { maybeLoadMoreAtEnd(); });
    }

    // Context menus
    connect(m_topResults, &QTreeWidget::customContextMenuRequested,
            this, &SearchTab::onTopResultContextMenu);
    connect(m_trackResults, &QTreeWidget::customContextMenuRequested,
            this, &SearchTab::onTrackContextMenu);
    connect(m_albumResults, &QTreeWidget::customContextMenuRequested,
            this, &SearchTab::onAlbumContextMenu);
    connect(m_artistResults, &QTreeWidget::customContextMenuRequested,
            this, &SearchTab::onArtistContextMenu);

    m_albumQueueHelper = new AlbumQueueHelper(m_backend, m_queue, this);
}

void SearchTab::focusSearchBox()
{
    m_searchBox->setFocus();
    m_searchBox->selectAll();
}

void SearchTab::setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists)
{
    m_userPlaylists = playlists;
}

void SearchTab::clearResults()
{
    ++m_searchRequestId;
    m_pendingSearch = false;
    m_pendingPopular = false;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_lastPageEmpty = false;
    m_loadMoreError.clear();
    m_searchError.clear();
    m_searchQuery.clear();
    m_nextSearchOffset = 0;
    m_trackTotal = -1;
    m_albumTotal = -1;
    m_artistTotal = -1;
    m_trackResultIds.clear();
    m_albumResultIds.clear();
    m_artistResultIds.clear();
    m_searchBox->clear();
    m_topResults->clear();
    m_trackResults->clear();
    m_albumResults->clear();
    m_artistResults->clear();
    m_statusLabel->hide();
    updateSearchLoadMore();
}

void SearchTab::onSearchSubmit()
{
    const QString q = m_searchBox->text().trimmed();
    if (q.isEmpty())
        return;
    const QString albumId = AlbumInfo::albumIdFromUrl(q);
    if (!albumId.isEmpty()) {
        emit albumSelected(albumId);
        return;
    }
    ++m_searchRequestId;
    m_searchQuery = q;
    m_nextSearchOffset = 0;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_lastPageEmpty = false;
    m_loadMoreError.clear();
    m_trackTotal = -1;
    m_albumTotal = -1;
    m_artistTotal = -1;
    m_trackResultIds.clear();
    m_albumResultIds.clear();
    m_artistResultIds.clear();
    m_pendingSearch = true;
    m_pendingPopular = true;
    m_searchError.clear();
    m_topResults->clear();
    m_trackResults->clear();
    m_albumResults->clear();
    m_artistResults->clear();
    m_resultTabs->setCurrentIndex(0);
    updateSearchStatus();
    updateSearchLoadMore();
    m_backend->mostPopularSearch(q, 8, m_searchRequestId);
    m_backend->search(q, 0, SearchPageSize, m_searchRequestId);
}

void SearchTab::updateSearchStatus()
{
    if (m_pendingSearch || m_pendingPopular) {
        m_statusLabel->setText(tr("Searching…"));
        m_statusLabel->show();
        return;
    }
    if (m_loadMoreFailed) {
        m_statusLabel->setText(
            tr("Couldn't load more results: %1").arg(m_loadMoreError));
        m_statusLabel->show();
        return;
    }
    if (!m_searchError.isEmpty()) {
        m_statusLabel->setText(tr("Search failed: %1").arg(m_searchError));
        m_statusLabel->show();
        return;
    }
    if (m_topResults->topLevelItemCount() == 0
        && m_trackResults->topLevelItemCount() == 0
        && m_albumResults->topLevelItemCount() == 0
        && m_artistResults->topLevelItemCount() == 0) {
        m_statusLabel->setText(tr("No results"));
        m_statusLabel->show();
        return;
    }
    m_statusLabel->hide();
}

void SearchTab::onSearchFailed(quint64 requestId, const QString &kind, const QString &error)
{
    if (requestId == 0 || requestId != m_searchRequestId)
        return;
    if (kind == QStringLiteral("most_popular")) {
        m_pendingPopular = false;
        updateSearchStatus();
        return;
    }
    if (m_loadingMore) {
        m_loadingMore = false;
        m_loadMoreFailed = true;
        m_loadMoreError = error;
        updateSearchStatus();
        updateSearchLoadMore();
        return;
    }
    m_pendingSearch = false;
    m_searchError = error;
    updateSearchStatus();
    updateSearchLoadMore();
}

void SearchTab::onMostPopularResult(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId == 0 || requestId != m_searchRequestId)
        return;
    m_pendingPopular = false;
    m_topResults->clear();

    QFont badgeFont;
    badgeFont.setBold(true);

    const QJsonArray items = result["most_popular"].toObject()["items"].toArray();
    for (const auto &value : items) {
        const QJsonObject itemObj = value.toObject();
        const QString type = itemObj["type"].toString();
        const QJsonObject content = itemObj["content"].toObject();

        auto *item = new QTreeWidgetItem(m_topResults);
        item->setData(0, JsonRole, content);

        if (type == QStringLiteral("tracks")) {
            const QString title = content["title"].toString();
            const QString artist = content["performer"].toObject()["name"].toString();
            const QString album = content["album"].toObject()["title"].toString();
            item->setText(0, QStringLiteral("T"));
            item->setForeground(0, Colors::BadgeGreen);
            item->setFont(0, badgeFont);
            item->setTextAlignment(0, Qt::AlignCenter);
            item->setText(1, title);
            item->setText(2, artist.isEmpty() ? album : QStringLiteral("%1 - %2").arg(artist, album));
            item->setData(0, TypeRole, QStringLiteral("track"));
            item->setData(0, IdRole, static_cast<qint64>(content["id"].toDouble()));
        } else if (type == QStringLiteral("albums")) {
            const QString title = AlbumInfo::displayTitle(content);
            const QString artist = AlbumInfo::artistName(content);
            const bool hiRes = content["hires_streamable"].toBool()
                || content["rights"].toObject()["hires_streamable"].toBool();
            item->setText(0, hiRes ? QStringLiteral("H") : QStringLiteral("A"));
            item->setForeground(0, hiRes
                ? Colors::QobuzOrange
                : Colors::BadgeGray);
            item->setFont(0, badgeFont);
            item->setTextAlignment(0, Qt::AlignCenter);
            item->setText(1, title);
            item->setText(2, artist);
            item->setData(0, TypeRole, QStringLiteral("album"));
            item->setData(1, IdRole, content["id"].toString());
        } else if (type == QStringLiteral("artists")) {
            item->setText(0, QStringLiteral("A"));
            item->setForeground(0, Colors::BadgeBlue);
            item->setFont(0, badgeFont);
            item->setTextAlignment(0, Qt::AlignCenter);
            item->setText(1, content["name"].toString());
            item->setText(2, tr("Artist"));
            item->setData(0, TypeRole, QStringLiteral("artist"));
            item->setData(0, IdRole, static_cast<qint64>(content["id"].toDouble()));
        }
    }
    updateSearchStatus();
}

void SearchTab::appendTrackResults(const QJsonArray &items)
{
    for (const auto &v : items) {
        const QJsonObject t = v.toObject();
        const qint64 trackId = static_cast<qint64>(t["id"].toDouble());
        if (trackId > 0 && m_trackResultIds.contains(trackId))
            continue;
        if (trackId > 0)
            m_trackResultIds.insert(trackId);
        const QString performer = t["performer"].toObject()["name"].toString();
        const QString album     = t["album"].toObject()["title"].toString();
        auto *item = new QTreeWidgetItem(m_trackResults,
            QStringList{t["title"].toString(), performer, album});
        item->setData(0, IdRole,   trackId);
        item->setData(0, TypeRole, QStringLiteral("track"));
        item->setData(0, JsonRole, t);
    }
}

void SearchTab::appendAlbumResults(const QJsonArray &items)
{
    QFont hiResFont;
    hiResFont.setBold(true);
    hiResFont.setPointSizeF(hiResFont.pointSizeF() * 0.85);

    for (const auto &v : items) {
        const QJsonObject a  = v.toObject();
        const QString albumId = a["id"].toString();
        if (!albumId.isEmpty() && m_albumResultIds.contains(albumId))
            continue;
        if (!albumId.isEmpty())
            m_albumResultIds.insert(albumId);
        const QString artist = AlbumInfo::artistName(a);
        const bool hiRes     = AlbumInfo::isHiRes(a);
        const QString title  = AlbumInfo::displayTitle(a);

        auto *item = new QTreeWidgetItem(m_albumResults,
            QStringList{QString(), title, artist});
        if (hiRes) {
            item->setText(0, QStringLiteral("H"));
            item->setForeground(0, Colors::QobuzOrange);
            item->setFont(0, hiResFont);
            item->setTextAlignment(0, Qt::AlignCenter);
        }
        item->setData(0, TypeRole, QStringLiteral("album"));
        item->setData(1, IdRole,   albumId);
        item->setData(0, JsonRole, a);
    }
}

void SearchTab::appendArtistResults(const QJsonArray &items)
{
    for (const auto &v : items) {
        const QJsonObject ar = v.toObject();
        const qint64 artistId = static_cast<qint64>(ar["id"].toDouble());
        if (artistId > 0 && m_artistResultIds.contains(artistId))
            continue;
        if (artistId > 0)
            m_artistResultIds.insert(artistId);
        auto *item = new QTreeWidgetItem(m_artistResults,
            QStringList{ar["name"].toString()});
        item->setData(0, IdRole,   artistId);
        item->setData(0, TypeRole, QStringLiteral("artist"));
    }
}

void SearchTab::onSearchResult(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId == 0 || requestId != m_searchRequestId)
        return;
    const bool appending = m_loadingMore;
    const int beforeTrackIds = m_trackResultIds.size();
    const int beforeAlbumIds = m_albumResultIds.size();
    const int beforeArtistIds = m_artistResultIds.size();

    if (appending) {
        m_nextSearchOffset += SearchPageSize;
    } else {
        m_nextSearchOffset = SearchPageSize;
        m_trackResults->clear();
        m_albumResults->clear();
        m_artistResults->clear();
        m_trackResultIds.clear();
        m_albumResultIds.clear();
        m_artistResultIds.clear();
        m_trackTotal = -1;
        m_albumTotal = -1;
        m_artistTotal = -1;
    }

    const QJsonValue tracksValue = result.value(QStringLiteral("tracks"));
    if (tracksValue.isObject()) {
        const QJsonObject category = tracksValue.toObject();
        appendTrackResults(category["items"].toArray());
        if (category["total"].isDouble())
            m_trackTotal = category["total"].toInt();
    }
    const QJsonValue albumsValue = result.value(QStringLiteral("albums"));
    if (albumsValue.isObject()) {
        const QJsonObject category = albumsValue.toObject();
        appendAlbumResults(category["items"].toArray());
        if (category["total"].isDouble())
            m_albumTotal = category["total"].toInt();
    }
    const QJsonValue artistsValue = result.value(QStringLiteral("artists"));
    if (artistsValue.isObject()) {
        const QJsonObject category = artistsValue.toObject();
        appendArtistResults(category["items"].toArray());
        if (category["total"].isDouble())
            m_artistTotal = category["total"].toInt();
    }

    m_pendingSearch = false;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_lastPageEmpty = m_trackResultIds.size() == beforeTrackIds
        && m_albumResultIds.size() == beforeAlbumIds
        && m_artistResultIds.size() == beforeArtistIds;
    m_loadMoreError.clear();
    updateSearchStatus();
    updateSearchLoadMore();
    QTimer::singleShot(0, this, [this] { maybeLoadMoreAtEnd(); });
}

QTreeWidget *SearchTab::currentPagedTree() const
{
    if (!m_resultTabs)
        return nullptr;
    QWidget *current = m_resultTabs->currentWidget();
    if (current == m_trackResults)
        return m_trackResults;
    if (current == m_albumResults)
        return m_albumResults;
    if (current == m_artistResults)
        return m_artistResults;
    return nullptr;
}

bool SearchTab::activeCategoryHasMore() const
{
    QTreeWidget *tree = currentPagedTree();
    if (!tree)
        return false;
    int total = -1;
    if (tree == m_trackResults)
        total = m_trackTotal;
    else if (tree == m_albumResults)
        total = m_albumTotal;
    else if (tree == m_artistResults)
        total = m_artistTotal;
    return total >= 0 && tree->topLevelItemCount() < total;
}

void SearchTab::updateSearchLoadMore()
{
    if (!m_loadMoreBtn)
        return;
    const bool pagedTab = currentPagedTree() != nullptr;
    const bool show = pagedTab
        && (m_loadingMore || m_loadMoreFailed || activeCategoryHasMore());
    m_loadMoreBtn->setVisible(show);
    m_loadMoreBtn->setEnabled(!m_loadingMore);
    m_loadMoreBtn->setText(m_loadingMore
        ? tr("Loading…")
        : m_loadMoreFailed
            ? tr("Retry loading more")
            : tr("Load more results"));
}

void SearchTab::maybeLoadMoreAtEnd()
{
    if (!isVisible() || m_loadingMore || m_loadMoreFailed || m_pendingSearch
        || m_lastPageEmpty || m_searchQuery.isEmpty())
        return;
    QTreeWidget *tree = currentPagedTree();
    if (!tree || !activeCategoryHasMore())
        return;
    if (!AutoPagination::atScrollEnd(tree->verticalScrollBar()))
        return;
    requestNextSearchPage();
}

void SearchTab::requestNextSearchPage()
{
    if (m_loadingMore || m_pendingSearch || m_searchQuery.isEmpty()
        || !activeCategoryHasMore())
        return;
    m_loadingMore = true;
    m_loadMoreFailed = false;
    m_lastPageEmpty = false;
    m_loadMoreError.clear();
    updateSearchStatus();
    updateSearchLoadMore();
    m_backend->search(m_searchQuery, m_nextSearchOffset, SearchPageSize,
                      m_searchRequestId);
}

void SearchTab::onLoadMoreClicked()
{
    requestNextSearchPage();
}

void SearchTab::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    QTimer::singleShot(0, this, [this] { maybeLoadMoreAtEnd(); });
}

void SearchTab::onItemDoubleClicked(QTreeWidgetItem *item, int)
{
    if (!item) return;
    const QString type = item->data(0, TypeRole).toString();
    const QString key = type + QLatin1Char(':')
        + QString::number(item->data(0, IdRole).toLongLong())
        + QLatin1Char(':') + item->data(1, IdRole).toString();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (key == m_lastActivatedKey && now - m_lastActivatedMs < 400)
        return;
    m_lastActivatedKey = key;
    m_lastActivatedMs = now;

    if (type == QStringLiteral("track")) {
        const qint64 trackId = item->data(0, IdRole).toLongLong();
        const QJsonObject track = item->data(0, JsonRole).toJsonObject();
        if (trackId > 0) {
            if (!track.isEmpty())
                m_queue->setContext(QJsonArray{track}, 0);
            emit trackPlayRequested(trackId);
        }
    } else if (type == QStringLiteral("album")) {
        emit albumSelected(item->data(1, IdRole).toString());
    } else if (type == QStringLiteral("artist")) {
        emit artistSelected(item->data(0, IdRole).toLongLong());
    }
}

void SearchTab::onTopResultContextMenu(const QPoint &pos)
{
    auto *item = m_topResults->itemAt(pos);
    if (!item) return;
    const QString type = item->data(0, TypeRole).toString();
    if (type == QStringLiteral("track"))
        showTrackContextMenu(m_topResults, pos);
    else if (type == QStringLiteral("album"))
        showAlbumContextMenu(m_topResults, pos);
    else if (type == QStringLiteral("artist"))
        showArtistContextMenu(m_topResults, pos);
}

void SearchTab::onTrackContextMenu(const QPoint &pos)
{
    showTrackContextMenu(m_trackResults, pos);
}

void SearchTab::onAlbumContextMenu(const QPoint &pos)
{
    showAlbumContextMenu(m_albumResults, pos);
}

void SearchTab::showTrackContextMenu(QTreeWidget *tree, const QPoint &pos)
{
    auto *item = tree->itemAt(pos);
    if (!item) return;

    const qint64 trackId = item->data(0, IdRole).toLongLong();
    const QJsonObject trackJson = item->data(0, JsonRole).toJsonObject();
    if (trackId <= 0) return;

    QMenu menu(this);

    auto *playNow  = menu.addAction(QIcon(":/res/icons/media-playback-start.svg"), tr("Play now"));
    auto *playNext = menu.addAction(QIcon(":/res/icons/media-skip-forward.svg"),   tr("Play next"));
    auto *addQueue = menu.addAction(QIcon(":/res/icons/media-playlist-append.svg"), tr("Add to queue"));
    auto *download = menu.addAction(QIcon(":/res/icons/download.svg"), tr("Download track"));
    menu.addSeparator();

    const bool isFav = m_favTrackIds.contains(trackId);
    auto *favAction = menu.addAction(
        QIcon(isFav ? QStringLiteral(":/res/icons/non-starred-symbolic.svg")
                    : QStringLiteral(":/res/icons/starred-symbolic.svg")),
        isFav ? tr("Remove from favorites") : tr("Add to favorites"));
    connect(favAction, &QAction::triggered, this, [this, trackId, isFav] {
        emit favTrackRequested(trackId, !isFav);
    });

    // Open album / artist
    const QString albumId = trackJson["album"].toObject()["id"].toString();
    const qint64 artistId = static_cast<qint64>(
        trackJson["performer"].toObject()["id"].toDouble());
    const QString artistName = trackJson["performer"].toObject()["name"].toString();
    const QString albumTitle = AlbumInfo::displayTitle(
        trackJson["album"].toObject());

    if (!albumId.isEmpty() || artistId > 0)
        menu.addSeparator();
    if (!albumId.isEmpty()) {
        auto *openAlbum = menu.addAction(
            QIcon(":/res/icons/view-media-album-cover.svg"),
            tr("Open album: %1").arg(QString(albumTitle).replace(QLatin1Char('&'), QStringLiteral("&&"))));
        connect(openAlbum, &QAction::triggered, this, [this, albumId] {
            emit albumSelected(albumId);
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
    if (artistId > 0) {
        auto *openArtist = menu.addAction(
            QIcon(":/res/icons/view-media-artist.svg"),
            tr("Open artist: %1").arg(QString(artistName).replace(QLatin1Char('&'), QStringLiteral("&&"))));
        connect(openArtist, &QAction::triggered, this, [this, artistId] {
            emit artistSelected(artistId);
        });
    }

    // Add to playlist submenu
    if (!m_userPlaylists.isEmpty()) {
        menu.addSeparator();
        auto *plMenu = menu.addMenu(QIcon(":/res/icons/media-playlist-append.svg"), tr("Add to playlist"));
        for (const auto &pl : m_userPlaylists) {
            auto *act = plMenu->addAction(QString(pl.second).replace(QLatin1Char('&'), QStringLiteral("&&")));
            connect(act, &QAction::triggered, this, [this, trackId, plId = pl.first] {
                emit addToPlaylistRequested(trackId, plId);
            });
        }
    }

    // Track info
    menu.addSeparator();
    auto *info = menu.addAction(tr("Track info..."));

    connect(playNow, &QAction::triggered, this, [this, trackId, trackJson] {
        if (!trackJson.isEmpty())
            m_queue->setContext(QJsonArray{trackJson}, 0);
        emit trackPlayRequested(trackId);
    });
    connect(playNext, &QAction::triggered, this, [this, trackJson] {
        m_queue->playNext(trackJson);
    });
    connect(addQueue, &QAction::triggered, this, [this, trackJson] {
        m_queue->addToQueue(trackJson);
    });
    connect(download, &QAction::triggered, this, [this, trackId] {
        emit downloadTrackRequested(trackId);
    });
    connect(info, &QAction::triggered, this, [this, trackJson] {
        showTrackInfo(trackJson);
    });

    menu.exec(tree->viewport()->mapToGlobal(pos));
}

void SearchTab::showAlbumContextMenu(QTreeWidget *tree, const QPoint &pos)
{
    auto *item = tree->itemAt(pos);
    if (!item) return;

    const QString albumId = item->data(1, IdRole).toString();
    const QJsonObject albumJson = item->data(0, JsonRole).toJsonObject();
    if (albumId.isEmpty()) return;
    const bool isFav = m_favAlbumIds.contains(albumId);

    QMenu menu(this);
    auto *openAlbum = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/view-media-album-cover.svg")),
        tr("Open album: %1").arg(QString(AlbumInfo::displayTitle(albumJson))
            .replace(QLatin1Char('&'), QStringLiteral("&&"))));
    connect(openAlbum, &QAction::triggered, this, [this, albumId] {
        emit albumSelected(albumId);
    });

    const qint64 artistId = AlbumInfo::artistId(albumJson);
    if (artistId > 0) {
        const QString artistName = AlbumInfo::artistName(albumJson);
        auto *openArtist = menu.addAction(
            QIcon(QStringLiteral(":/res/icons/view-media-artist.svg")),
            tr("Open artist: %1").arg(QString(artistName).replace(
                QLatin1Char('&'), QStringLiteral("&&"))));
        connect(openArtist, &QAction::triggered, this, [this, artistId] {
            emit artistSelected(artistId);
        });
    }

    auto *copyLink = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/edit-copy.svg")), tr("Copy album link"));
    connect(copyLink, &QAction::triggered, this, [albumId] {
        Clipboard::copyAlbumUrl(albumId);
    });

    menu.addSeparator();
    auto *playNextAct = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/media-skip-forward.svg")), tr("Play album next"));
    auto *addQueueAct = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/media-playlist-append.svg")), tr("Add album to queue"));
    connect(playNextAct, &QAction::triggered, this, [this, albumId] {
        m_albumQueueHelper->request(albumId, AlbumQueueHelper::PlayNext);
    });
    connect(addQueueAct, &QAction::triggered, this, [this, albumId] {
        m_albumQueueHelper->request(albumId, AlbumQueueHelper::AddToQueue);
    });

    menu.addSeparator();
    auto *favAct = menu.addAction(
        QIcon(isFav ? QStringLiteral(":/res/icons/non-starred-symbolic.svg")
                    : QStringLiteral(":/res/icons/starred-symbolic.svg")),
        isFav ? tr("Remove from favorites") : tr("Add to favorites"));
    connect(favAct, &QAction::triggered, this, [this, albumId, isFav] {
        if (isFav)
            emit unfavAlbumRequested(albumId);
        else
            emit favAlbumRequested(albumId);
    });

    menu.addSeparator();
    auto *downloadAct = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/download.svg")), tr("Download album"));
    connect(downloadAct, &QAction::triggered, this, [this, albumId] {
        emit downloadAlbumRequested(albumId);
    });

    menu.exec(tree->viewport()->mapToGlobal(pos));
}

void SearchTab::onArtistContextMenu(const QPoint &pos)
{
    showArtistContextMenu(m_artistResults, pos);
}

void SearchTab::showArtistContextMenu(QTreeWidget *tree, const QPoint &pos)
{
    auto *item = tree->itemAt(pos);
    if (!item) return;

    const qint64 artistId = item->data(0, IdRole).toLongLong();
    if (artistId <= 0) return;

    const QString artistName = item->text(1).isEmpty() ? item->text(0) : item->text(1);

    QMenu menu(this);

    auto *openArtist = menu.addAction(
        QIcon(":/res/icons/view-media-artist.svg"),
        tr("Open artist: %1").arg(QString(artistName).replace(QLatin1Char('&'), QStringLiteral("&&"))));
    connect(openArtist, &QAction::triggered, this, [this, artistId] {
        emit artistSelected(artistId);
    });

    menu.addSeparator();
    auto *addFav = menu.addAction(QIcon(":/res/icons/starred-symbolic.svg"), tr("Add to favorites"));
    connect(addFav, &QAction::triggered, this, [this, artistId] {
        m_backend->addFavArtist(artistId);
    });

    menu.exec(tree->viewport()->mapToGlobal(pos));
}

void SearchTab::showTrackInfo(const QJsonObject &track)
{
    TrackInfoDialog::show(track, this);
}

// ---- View ----

View::View(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QDockWidget(tr("Search"), parent)
{
    setObjectName(QStringLiteral("searchPanel"));
    setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable | QDockWidget::DockWidgetClosable);
    setMinimumWidth(220);

    m_search = new SearchTab(backend, queue, this);
    setWidget(m_search);

    connect(m_search, &SearchTab::albumSelected,           this, &View::albumSelected);
    connect(m_search, &SearchTab::artistSelected,          this, &View::artistSelected);
    connect(m_search, &SearchTab::trackPlayRequested,      this, &View::trackPlayRequested);
    connect(m_search, &SearchTab::addToPlaylistRequested,  this, &View::addToPlaylistRequested);
    connect(m_search, &SearchTab::favTrackRequested,       this, &View::favTrackRequested);
    connect(m_search, &SearchTab::favAlbumRequested,       this, &View::favAlbumRequested);
    connect(m_search, &SearchTab::unfavAlbumRequested,     this, &View::unfavAlbumRequested);
    connect(m_search, &SearchTab::downloadTrackRequested,  this, &View::downloadTrackRequested);
    connect(m_search, &SearchTab::downloadAlbumRequested,  this, &View::downloadAlbumRequested);
}

} // namespace SidePanel
