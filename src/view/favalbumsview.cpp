#include "favalbumsview.hpp"
#include "albumgridview.hpp"
#include "../util/album.hpp"
#include "../util/albumqueuehelper.hpp"
#include "../util/clipboard.hpp"
#include "../util/pagination.hpp"
#include "../util/settings.hpp"
#include "../util/style.hpp"

#include <QAction>
#include <QAbstractScrollArea>
#include <QButtonGroup>
#include <QComboBox>
#include <QDateTime>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonValue>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QShowEvent>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace
{
const QString kControlButtonStyle = AppStyle::controlButtonStyle();
}

FavoriteAlbumsView::FavoriteAlbumsView(QobuzBackend *backend, PlayQueue *queue,
                                       QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    m_albumQueueHelper = new AlbumQueueHelper(backend, queue, this);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("pageHeader"));
    header->setStyleSheet(AppStyle::pageHeaderStyle());
    auto *headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(8);

    auto *titleRow = new QHBoxLayout;
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(10);
    auto *titleLabel = new QLabel(tr("Favorite Albums"), header);
    AppStyle::configurePageTitle(titleLabel);
    m_countLabel = new QLabel(header);
    AppStyle::configurePageCount(m_countLabel);
    titleRow->addWidget(titleLabel);
    titleRow->addWidget(m_countLabel);
    titleRow->addStretch(1);
    headerLayout->addLayout(titleRow);

    auto *controlRow = new QHBoxLayout;
    controlRow->setContentsMargins(0, 0, 0, 0);
    controlRow->setSpacing(8);

    auto *sortLabel = new QLabel(tr("Sort:"), header);
    sortLabel->setStyleSheet(QStringLiteral("color: #bbbbbb;"));
    controlRow->addWidget(sortLabel);

    m_sortCombo = new QComboBox(header);
    m_sortCombo->addItem(tr("Default order"), static_cast<int>(SortDefault));
    m_sortCombo->addItem(tr("Title"), static_cast<int>(SortTitle));
    m_sortCombo->addItem(tr("Artist"), static_cast<int>(SortArtist));
    m_sortCombo->addItem(tr("Year"), static_cast<int>(SortYear));
    m_sortCombo->setMinimumWidth(130);
    controlRow->addWidget(m_sortCombo);

    m_directionBtn = new QPushButton(header);
    m_directionBtn->setFixedWidth(34);
    m_directionBtn->setStyleSheet(kControlButtonStyle);
    controlRow->addWidget(m_directionBtn);

    controlRow->addSpacing(8);

    m_gridBtn = new QPushButton(tr("Grid"), header);
    m_gridBtn->setCheckable(true);
    m_gridBtn->setChecked(true);
    m_gridBtn->setStyleSheet(kControlButtonStyle);
    m_gridBtn->setCursor(Qt::PointingHandCursor);
    controlRow->addWidget(m_gridBtn);

    m_listBtn = new QPushButton(tr("List"), header);
    m_listBtn->setCheckable(true);
    m_listBtn->setStyleSheet(kControlButtonStyle);
    m_listBtn->setCursor(Qt::PointingHandCursor);
    controlRow->addWidget(m_listBtn);

    auto *viewGroup = new QButtonGroup(this);
    viewGroup->setExclusive(true);
    viewGroup->addButton(m_gridBtn);
    viewGroup->addButton(m_listBtn);

    controlRow->addStretch(1);
    headerLayout->addLayout(controlRow);
    layout->addWidget(header);

    m_stack = new QStackedWidget(this);

    m_grid = new AlbumGridView(m_stack);
    m_list = new AlbumListView(m_stack);
    m_list->setSortingEnabled(false);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);

    m_statusPage = new QWidget(m_stack);
    auto *statusLayout = new QVBoxLayout(m_statusPage);
    statusLayout->setContentsMargins(24, 32, 24, 32);
    statusLayout->setSpacing(10);
    m_statusLabel = new QLabel(tr("No favorite albums yet.\nAlbums you favorite will appear here."),
                               m_statusPage);
    m_statusLabel->setAlignment(Qt::AlignCenter);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setStyleSheet(QStringLiteral("color: #999999;"));
    m_retryBtn = new QPushButton(tr("Retry"), m_statusPage);
    m_retryBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_retryBtn->setCursor(Qt::PointingHandCursor);
    m_retryBtn->hide();
    statusLayout->addStretch(1);
    statusLayout->addWidget(m_statusLabel);
    statusLayout->addWidget(m_retryBtn, 0, Qt::AlignHCenter);
    statusLayout->addStretch(1);

    m_stack->addWidget(m_grid);
    m_stack->addWidget(m_list);
    m_stack->addWidget(m_statusPage);
    layout->addWidget(m_stack, 1);

    {
        const AppSettings &settings = AppSettings::instance();
        const int savedSort = m_sortCombo->findData(settings.favoriteAlbumsSort());
        if (savedSort >= 0)
            m_sortCombo->setCurrentIndex(savedSort);
        m_sortKey = static_cast<SortKey>(m_sortCombo->currentData().toInt());
        m_descending = settings.favoriteAlbumsSortDescending();
        m_gridMode = settings.favoriteAlbumsGridMode();
        m_gridBtn->setChecked(m_gridMode);
        m_listBtn->setChecked(!m_gridMode);
    }

    auto *footer = new QWidget(this);
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(14, 4, 14, 8);
    m_loadMoreBtn = new QPushButton(tr("Load more albums"), footer);
    m_loadMoreBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_loadMoreBtn->setCursor(Qt::PointingHandCursor);
    m_loadMoreBtn->hide();
    footerLayout->addStretch(1);
    footerLayout->addWidget(m_loadMoreBtn);
    footerLayout->addStretch(1);
    layout->addWidget(footer);

    connect(m_sortCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
        m_sortKey = static_cast<SortKey>(m_sortCombo->currentData().toInt());
        if (m_sortKey == SortYear)
            m_descending = true;
        else if (m_sortKey != SortDefault)
            m_descending = false;
        AppSettings::instance().setFavoriteAlbumsSort(static_cast<int>(m_sortKey));
        AppSettings::instance().setFavoriteAlbumsSortDescending(m_descending);
        updateSortControls();
        rebuildViews();
    });
    connect(m_directionBtn, &QPushButton::clicked, this, [this] {
        if (m_sortKey == SortDefault)
            return;
        m_descending = !m_descending;
        AppSettings::instance().setFavoriteAlbumsSortDescending(m_descending);
        updateSortControls();
        rebuildViews();
    });
    connect(m_gridBtn, &QPushButton::clicked, this, [this] {
        if (m_gridMode)
            return;
        m_gridMode = true;
        AppSettings::instance().setFavoriteAlbumsGridMode(true);
        rebuildViews();
    });
    connect(m_listBtn, &QPushButton::clicked, this, [this] {
        if (!m_gridMode)
            return;
        m_gridMode = false;
        AppSettings::instance().setFavoriteAlbumsGridMode(false);
        rebuildViews();
    });

    connect(m_loadMoreBtn, &QPushButton::clicked, this, &FavoriteAlbumsView::requestLoadMore);
    connect(m_grid->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { maybeLoadMoreAtEnd(); });
    connect(m_grid->verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int, int) { scheduleAutoLoadCheck(); });
    connect(m_list->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { maybeLoadMoreAtEnd(); });
    connect(m_list->verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int, int) { scheduleAutoLoadCheck(); });
    connect(m_retryBtn, &QPushButton::clicked, this, [this] {
        emit retryRequested(m_nextOffset, 100);
    });
    connect(m_grid, &AlbumGridView::albumActivated, this,
            &FavoriteAlbumsView::activateAlbum);
    connect(m_grid, &AlbumGridView::albumContextMenuRequested, this,
            [this](const QString &albumId, const QPoint &globalPos) {
        showContextMenu(albumId, globalPos);
    });
    connect(m_list, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item, int) {
        if (item)
            activateAlbum(item->data(1, Qt::UserRole).toString());
    });
    connect(m_list, &QTreeWidget::itemActivated, this,
            [this](QTreeWidgetItem *item, int) {
        if (item)
            activateAlbum(item->data(1, Qt::UserRole).toString());
    });
    connect(m_list, &QTreeWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
        QTreeWidgetItem *item = m_list->itemAt(pos);
        if (!item)
            return;
        showContextMenu(item->data(1, Qt::UserRole).toString(),
                        m_list->viewport()->mapToGlobal(pos));
    });

    updateSortControls();
    updateCountLabel();
    rebuildViews();
}

void FavoriteAlbumsView::showLoading()
{
    m_albums = QJsonArray();
    m_albumIds.clear();
    m_total = 0;
    m_nextOffset = 0;
    m_hasMore = false;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_statusLabel->setText(tr("Loading favorite albums…"));
    m_retryBtn->hide();
    m_stack->setCurrentWidget(m_statusPage);
    updateCountLabel();
    updateLoadMore();
}

void FavoriteAlbumsView::showError(const QString &error)
{
    m_albums = QJsonArray();
    m_albumIds.clear();
    m_total = 0;
    m_nextOffset = 0;
    m_hasMore = false;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_statusLabel->setText(tr("Couldn't load favorite albums: %1").arg(error));
    m_retryBtn->show();
    m_stack->setCurrentWidget(m_statusPage);
    updateCountLabel();
    updateLoadMore();
}

QString FavoriteAlbumsView::albumIdOf(const QJsonObject &album) const
{
    QString id = album["id"].toString();
    if (id.isEmpty() && album["id"].isDouble())
        id = QString::number(static_cast<qint64>(album["id"].toDouble()));
    return id;
}

void FavoriteAlbumsView::setAlbums(const QJsonArray &albums, int total)
{
    m_albums = albums;
    m_albumIds.clear();
    for (const QJsonValue &value : albums) {
        const QString id = albumIdOf(value.toObject());
        if (!id.isEmpty())
            m_albumIds.insert(id);
    }
    m_total = total >= 0 ? total : albums.size();
    m_nextOffset = albums.size();
    m_hasMore = !albums.isEmpty() && m_nextOffset < m_total;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    if (m_albums.isEmpty()) {
        m_statusLabel->setText(
            tr("No favorite albums yet.\nAlbums you favorite will appear here."));
        m_retryBtn->hide();
    }
    updateCountLabel();
    updateLoadMore();
    rebuildViews();
}

void FavoriteAlbumsView::setPageResult(const QJsonObject &result)
{
    const int offset = result["offset"].toInt(0);
    const QJsonArray items = result["items"].toArray();
    const int total = result["total"].toInt(offset + items.size());

    if (offset <= 0) {
        setAlbums(items, total);
        return;
    }

    QJsonArray appended;
    for (const QJsonValue &value : items) {
        const QJsonObject album = value.toObject();
        const QString id = albumIdOf(album);
        if (id.isEmpty() || m_albumIds.contains(id))
            continue;
        m_albumIds.insert(id);
        m_albums.append(album);
        appended.append(album);
    }
    m_total = qMax(total, m_albums.size());
    m_nextOffset = offset + items.size();
    m_hasMore = !items.isEmpty() && m_nextOffset < m_total;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    updateCountLabel();
    updateLoadMore();
    // Default-order grid pages can be appended in place without rebuilding
    // every card already loaded; sorted views still need a full reorder.
    if (m_sortKey == SortDefault && m_gridMode && m_grid && m_stack
        && !appended.isEmpty()) {
        m_grid->appendAlbums(appended);
        m_stack->setCurrentWidget(m_grid);
        scheduleAutoLoadCheck();
    } else {
        rebuildViews(true);
    }
}

void FavoriteAlbumsView::setLoadMoreError(const QString &error)
{
    Q_UNUSED(error);
    m_loadingMore = false;
    m_loadMoreFailed = true;
    updateLoadMore();
}

void FavoriteAlbumsView::removeAlbum(const QString &albumId)
{
    QJsonArray remaining;
    bool removed = false;
    for (const QJsonValue &value : m_albums) {
        const QJsonObject album = value.toObject();
        QString id = album["id"].toString();
        if (id.isEmpty() && album["id"].isDouble())
            id = QString::number(static_cast<qint64>(album["id"].toDouble()));
        if (id == albumId) {
            removed = true;
            continue;
        }
        remaining.append(value);
    }
    if (!removed)
        return;
    m_albums = remaining;
    m_albumIds.remove(albumId);
    if (m_total > 0)
        --m_total;
    if (m_nextOffset > 0)
        --m_nextOffset;
    if (m_albums.isEmpty()) {
        m_statusLabel->setText(
            tr("No favorite albums yet.\nAlbums you favorite will appear here."));
        m_retryBtn->hide();
    }
    updateCountLabel();
    updateLoadMore();
    rebuildViews(true);
}

void FavoriteAlbumsView::updateCountLabel()
{
    if (!m_countLabel)
        return;
    const int count = qMax(0, m_total);
    m_countLabel->setText(count == 1 ? tr("1 album") : tr("%1 albums").arg(count));
}

void FavoriteAlbumsView::updateSortControls()
{
    if (!m_directionBtn)
        return;
    const bool sortable = m_sortKey != SortDefault;
    m_directionBtn->setEnabled(sortable);
    m_directionBtn->setText(m_descending ? QStringLiteral("↓") : QStringLiteral("↑"));
    m_directionBtn->setToolTip(m_descending ? tr("Descending") : tr("Ascending"));
}

QJsonArray FavoriteAlbumsView::sortedAlbums() const
{
    if (m_sortKey == SortDefault)
        return m_albums;

    QVector<QJsonObject> albums;
    albums.reserve(m_albums.size());
    for (const QJsonValue &value : m_albums)
        albums.append(value.toObject());

    auto compare = [this](const QJsonObject &a, const QJsonObject &b) {
        QString left;
        QString right;
        switch (m_sortKey) {
        case SortTitle:
            left = AlbumInfo::title(a);
            right = AlbumInfo::title(b);
            break;
        case SortArtist:
            left = AlbumInfo::artistName(a);
            right = AlbumInfo::artistName(b);
            break;
        case SortYear:
            left = AlbumInfo::year(a);
            right = AlbumInfo::year(b);
            break;
        case SortDefault:
        default:
            return 0;
        }
        int cmp = QString::compare(left, right, Qt::CaseInsensitive);
        if (cmp == 0 && m_sortKey != SortTitle) {
            cmp = QString::compare(AlbumInfo::title(a), AlbumInfo::title(b),
                                   Qt::CaseInsensitive);
        }
        return m_descending ? -cmp : cmp;
    };

    std::stable_sort(albums.begin(), albums.end(),
                     [&compare](const QJsonObject &a, const QJsonObject &b) {
        return compare(a, b) < 0;
    });

    QJsonArray out;
    for (const QJsonObject &album : albums)
        out.append(album);
    return out;
}

QJsonObject FavoriteAlbumsView::albumById(const QString &albumId) const
{
    for (const QJsonValue &value : m_albums) {
        const QJsonObject album = value.toObject();
        QString id = album["id"].toString();
        if (id.isEmpty() && album["id"].isDouble())
            id = QString::number(static_cast<qint64>(album["id"].toDouble()));
        if (id == albumId)
            return album;
    }
    return {};
}

void FavoriteAlbumsView::updateLoadMore()
{
    if (!m_loadMoreBtn)
        return;
    const bool show = !m_albums.isEmpty() && (m_hasMore || m_loadMoreFailed || m_loadingMore);
    m_loadMoreBtn->setVisible(show);
    m_loadMoreBtn->setEnabled(!m_loadingMore);
    m_loadMoreBtn->setText(m_loadingMore ? tr("Loading…")
                            : m_loadMoreFailed ? tr("Retry loading more")
                                               : tr("Load more albums"));
}

void FavoriteAlbumsView::requestLoadMore()
{
    if (m_loadingMore || !m_hasMore)
        return;
    m_loadingMore = true;
    m_loadMoreFailed = false;
    updateLoadMore();
    emit loadMoreRequested(m_nextOffset, 100);
}

void FavoriteAlbumsView::maybeLoadMoreAtEnd()
{
    if (!isVisible() || m_loadingMore || !m_hasMore || m_loadMoreFailed
        || m_rebuilding || !m_stack)
        return;
    QAbstractScrollArea *view = nullptr;
    if (m_stack->currentWidget() == m_list)
        view = m_list;
    else if (m_stack->currentWidget() == m_grid)
        view = m_grid;
    if (!view || !AutoPagination::atScrollEnd(view->verticalScrollBar()))
        return;
    requestLoadMore();
}

void FavoriteAlbumsView::scheduleAutoLoadCheck()
{
    QTimer::singleShot(0, this, [this] { maybeLoadMoreAtEnd(); });
}

void FavoriteAlbumsView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    scheduleAutoLoadCheck();
}

void FavoriteAlbumsView::rebuildViews(bool preserveScroll)
{
    if (!m_stack)
        return;
    m_rebuilding = true;
    const quint64 generation = ++m_rebuildGeneration;

    int savedScroll = 0;
    QAbstractScrollArea *oldArea =
        qobject_cast<QAbstractScrollArea *>(m_stack->currentWidget());
    if (preserveScroll && oldArea && oldArea->verticalScrollBar())
        savedScroll = oldArea->verticalScrollBar()->value();

    if (m_albums.isEmpty()) {
        if (m_statusLabel->text().isEmpty())
            m_statusLabel->setText(
                tr("No favorite albums yet.\nAlbums you favorite will appear here."));
        m_stack->setCurrentWidget(m_statusPage);
        m_rebuilding = false;
        return;
    }

    QAbstractScrollArea *newArea = nullptr;
    if (m_gridMode) {
        rebuildGrid();
        newArea = m_grid;
        m_stack->setCurrentWidget(m_grid);
    } else {
        rebuildList();
        newArea = m_list;
        m_stack->setCurrentWidget(m_list);
    }

    if (preserveScroll && newArea && savedScroll > 0) {
        QPointer<QScrollBar> bar = newArea->verticalScrollBar();
        QTimer::singleShot(0, this, [this, bar, savedScroll, generation] {
            if (!bar || generation != m_rebuildGeneration)
                return;
            bar->setValue(qMin(savedScroll, bar->maximum()));
        });
    }
    m_rebuilding = false;
    scheduleAutoLoadCheck();
}

void FavoriteAlbumsView::rebuildGrid()
{
    m_grid->setAlbums(sortedAlbums());
}

void FavoriteAlbumsView::rebuildList()
{
    m_list->clear();
    m_list->addAlbums(sortedAlbums());
}

void FavoriteAlbumsView::activateAlbum(const QString &albumId)
{
    if (albumId.isEmpty())
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (albumId == m_lastActivatedAlbumId && now - m_lastActivatedMs < 400)
        return;
    m_lastActivatedAlbumId = albumId;
    m_lastActivatedMs = now;
    emit albumSelected(albumId);
}

void FavoriteAlbumsView::showContextMenu(const QString &albumId, const QPoint &globalPos)
{
    if (albumId.isEmpty())
        return;
    const QJsonObject album = albumById(albumId);

    QMenu menu(this);
    auto *openAlbum = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/view-media-album-cover.svg")),
        tr("Open album: %1").arg(QString(album.isEmpty()
            ? albumId : AlbumInfo::displayTitle(album))
            .replace(QLatin1Char('&'), QStringLiteral("&&"))));
    connect(openAlbum, &QAction::triggered, this, [this, albumId] {
        activateAlbum(albumId);
    });

    const qint64 artistId = AlbumInfo::artistId(album);
    if (artistId > 0) {
        const QString artistName = AlbumInfo::artistName(album);
        auto *openArtist = menu.addAction(
            QIcon(QStringLiteral(":/res/icons/view-media-artist.svg")),
            tr("Open artist: %1").arg(QString(artistName)
                .replace(QLatin1Char('&'), QStringLiteral("&&"))));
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
    auto *playNext = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/media-skip-forward.svg")), tr("Play album next"));
    connect(playNext, &QAction::triggered, this, [this, albumId] {
        m_albumQueueHelper->request(albumId, AlbumQueueHelper::PlayNext);
    });
    auto *addQueue = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/media-playlist-append.svg")), tr("Add album to queue"));
    connect(addQueue, &QAction::triggered, this, [this, albumId] {
        m_albumQueueHelper->request(albumId, AlbumQueueHelper::AddToQueue);
    });

    menu.addSeparator();
    auto *removeFav = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/non-starred-symbolic.svg")),
        tr("Remove from favorites"));
    connect(removeFav, &QAction::triggered, this, [this, albumId] {
        emit albumFavoriteToggled(albumId, false);
    });

    menu.addSeparator();
    auto *download = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/download.svg")), tr("Download album"));
    connect(download, &QAction::triggered, this, [this, albumId] {
        emit downloadAlbumRequested(albumId);
    });

    menu.exec(globalPos);
}
