#include "genrebrowser.hpp"
#include "../util/colors.hpp"
#include "../util/albumqueuehelper.hpp"
#include "../util/clipboard.hpp"
#include "../util/style.hpp"

#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

GenreBrowserView::GenreBrowserView(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    m_albumQueueHelper = new AlbumQueueHelper(m_backend, m_queue, this);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *topBar = new QWidget(this);
    topBar->setObjectName(QStringLiteral("pageHeader"));
    topBar->setStyleSheet(AppStyle::pageHeaderStyle());
    auto *topColumn = new QVBoxLayout(topBar);
    topColumn->setContentsMargins(14, 10, 14, 8);
    topColumn->setSpacing(6);

    m_pageTitle = new QLabel(tr("Browse"), topBar);
    AppStyle::configurePageTitle(m_pageTitle);
    topColumn->addWidget(m_pageTitle);

    auto *topLayout = new QHBoxLayout;
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(6);
    topColumn->addLayout(topLayout);
    static constexpr int controlHeight = 28;
    const QString labelStyle = QStringLiteral("color: #bbbbbb;");

    m_browseLabel = new QLabel(tr("Show:"), topBar);
    m_browseLabel->setStyleSheet(labelStyle);
    topLayout->addWidget(m_browseLabel);
    m_kindCombo = new QComboBox(topBar);
    m_kindCombo->addItem(tr("Albums"), QStringLiteral("albums"));
    m_kindCombo->addItem(tr("Playlists"), QStringLiteral("playlists"));
    m_kindCombo->setMinimumWidth(104);
    m_kindCombo->setFixedHeight(controlHeight);
    m_kindCombo->setAccessibleName(tr("Browse type"));
    topLayout->addWidget(m_kindCombo);

    m_gapAfterKind = new QWidget(topBar);
    m_gapAfterKind->setFixedWidth(2);
    topLayout->addWidget(m_gapAfterKind);

    m_genreLabel = new QLabel(tr("Genre:"), topBar);
    m_genreLabel->setStyleSheet(labelStyle);
    topLayout->addWidget(m_genreLabel);
    m_genreCombo = new QComboBox(topBar);
    m_genreCombo->setMinimumWidth(150);
    m_genreCombo->setFixedHeight(controlHeight);
    m_genreCombo->setAccessibleName(tr("Genre"));
    topLayout->addWidget(m_genreCombo);

    m_gapAfterGenre = new QWidget(topBar);
    m_gapAfterGenre->setFixedWidth(2);
    topLayout->addWidget(m_gapAfterGenre);

    m_typeLabel = new QLabel(tr("Type:"), topBar);
    m_typeLabel->setStyleSheet(labelStyle);
    topLayout->addWidget(m_typeLabel);
    m_typeCombo = new QComboBox(topBar);
    m_typeCombo->setMinimumWidth(150);
    m_typeCombo->setFixedHeight(controlHeight);
    m_typeCombo->setAccessibleName(tr("Browse category"));
    topLayout->addWidget(m_typeCombo);

    m_playlistSearchLabel = new QLabel(tr("Search:"), topBar);
    m_playlistSearchLabel->setStyleSheet(labelStyle);
    m_playlistSearchLabel->setVisible(false);
    topLayout->addWidget(m_playlistSearchLabel);

    m_playlistSearchBox = new QLineEdit(topBar);
    m_playlistSearchBox->setPlaceholderText(tr("Search playlists..."));
    m_playlistSearchBox->setClearButtonEnabled(true);
    m_playlistSearchBox->setAccessibleName(tr("Search playlists"));
    m_playlistSearchBox->setVisible(false);
    m_playlistSearchBox->setMinimumWidth(180);
    m_playlistSearchBox->setMaximumWidth(320);
    m_playlistSearchBox->setFixedHeight(controlHeight);
    topLayout->addWidget(m_playlistSearchBox);

    m_playlistSearchBtn = new QPushButton(tr("Search"), topBar);
    m_playlistSearchBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_playlistSearchBtn->setCursor(Qt::PointingHandCursor);
    m_playlistSearchBtn->setVisible(false);
    topLayout->addWidget(m_playlistSearchBtn);

    m_deepShuffleBtn = new QPushButton(tr("⇄  Deep Shuffle"), topBar);
    m_deepShuffleBtn->setStyleSheet(AppStyle::outlineButtonStyle());
    m_deepShuffleBtn->setCursor(Qt::PointingHandCursor);
    m_deepShuffleBtn->setVisible(false);
    topLayout->addWidget(m_deepShuffleBtn);

    topLayout->addStretch();
    layout->addWidget(topBar);

    m_resultsStack = new QStackedWidget(this);

    m_albumList = new AlbumListView(this);
    m_albumList->setContextMenuPolicy(Qt::CustomContextMenu);

    m_playlistList = new QTreeWidget(this);
    m_playlistList->setColumnCount(4);
    m_playlistList->setHeaderLabels({tr(""), tr("Playlist"), tr("Owner"), tr("Tracks")});
    m_playlistList->setRootIsDecorated(false);
    m_playlistList->setAlternatingRowColors(true);
    m_playlistList->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_playlistList->setSortingEnabled(true);
    m_playlistList->setContextMenuPolicy(Qt::CustomContextMenu);
    m_playlistList->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_playlistList->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_playlistList->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_playlistList->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_playlistList->header()->setStretchLastSection(false);

    auto *playlistPage = new QWidget(this);
    auto *playlistPageLayout = new QVBoxLayout(playlistPage);
    playlistPageLayout->setContentsMargins(0, 0, 0, 0);
    playlistPageLayout->setSpacing(0);
    playlistPageLayout->addWidget(m_playlistList, 1);

    m_loadMorePlaylistsBtn = new QPushButton(tr("Load more playlists…"), this);
    m_loadMorePlaylistsBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_loadMorePlaylistsBtn->setCursor(Qt::PointingHandCursor);
    m_loadMorePlaylistsBtn->hide();
    playlistPageLayout->addWidget(m_loadMorePlaylistsBtn);

    m_resultsStack->addWidget(m_albumList);
    m_resultsStack->addWidget(playlistPage);
    layout->addWidget(m_resultsStack, 1);

    connect(m_backend, &QobuzBackend::genresLoaded,
            this, &GenreBrowserView::onGenresLoaded);
    connect(m_backend, &QobuzBackend::featuredAlbumsLoaded,
            this, &GenreBrowserView::onFeaturedAlbumsLoaded);
    connect(m_backend, &QobuzBackend::featuredPlaylistsLoaded,
            this, &GenreBrowserView::onFeaturedPlaylistsLoaded);
    connect(m_backend, &QobuzBackend::discoverPlaylistsLoaded,
            this, &GenreBrowserView::onDiscoverPlaylistsLoaded);
    connect(m_backend, &QobuzBackend::playlistSearchLoaded,
            this, &GenreBrowserView::onPlaylistSearchLoaded);

    connect(m_genreCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        const QString data = m_genreCombo->itemData(index).toString();
        if (data == QStringLiteral("__multi__")) {
            if (!chooseMultiGenres()) {
                const QSignalBlocker blocker(m_genreCombo);
                m_genreCombo->setCurrentIndex(m_lastGenreComboIndex);
                return;
            }
            m_lastGenreComboIndex = index;
            updateMultiGenreLabel();
        } else {
            m_lastGenreComboIndex = index;
            if (data == QStringLiteral("__all__")) {
                m_multiGenreIds.clear();
                updateMultiGenreLabel();
            }
        }
        onSelectionChanged();
    });
    connect(m_kindCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
        refreshGenreTypeChoices();
        onSelectionChanged();
    });
    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &GenreBrowserView::onSelectionChanged);
    connect(m_playlistSearchBox, &QLineEdit::returnPressed,
            this, &GenreBrowserView::onSelectionChanged);
    connect(m_playlistSearchBtn, &QPushButton::clicked,
            this, &GenreBrowserView::onSelectionChanged);
    connect(m_deepShuffleBtn, &QPushButton::clicked,
            this, &GenreBrowserView::onDeepShuffleClicked);
    connect(m_albumList, &AlbumListView::albumSelected,
            this, &GenreBrowserView::albumSelected);
    connect(m_albumList, &QTreeWidget::customContextMenuRequested,
            this, &GenreBrowserView::onAlbumContextMenu);
    connect(m_playlistList, &QTreeWidget::itemDoubleClicked,
            this, &GenreBrowserView::onPlaylistActivated);
        connect(m_playlistList, &QTreeWidget::itemActivated,
            this, &GenreBrowserView::onPlaylistActivated);
    connect(m_playlistList, &QTreeWidget::customContextMenuRequested,
            this, &GenreBrowserView::onPlaylistContextMenu);
    connect(m_albumList->verticalScrollBar(), &QScrollBar::valueChanged,
            this, &GenreBrowserView::onAlbumScroll);
    connect(m_playlistList->verticalScrollBar(), &QScrollBar::valueChanged,
            this, &GenreBrowserView::onPlaylistScroll);
    connect(m_loadMorePlaylistsBtn, &QPushButton::clicked, this, [this] {
        m_loadMorePlaylistsBtn->hide();
        requestPlaylistsPage(m_lastPlaylistGenreIds, m_lastPlaylistType,
                             m_lastPlaylistTags, m_lastPlaylistQuery,
                             m_playlistOffset, true);
    });

    m_kindCombo->setCurrentIndex(0);
    refreshModeUi();
}

void GenreBrowserView::ensureGenresLoaded()
{
    if (!m_genresLoaded)
        m_backend->getGenres();
}

void GenreBrowserView::setBrowseMode(BrowseMode mode)
{
    if (m_mode == mode)
        return;

    cancelPendingDeepShuffle();
    m_mode = mode;
    refreshModeUi();
    onSelectionChanged();
}

void GenreBrowserView::cancelPendingDeepShuffle()
{
    m_waitingDeepShuffle = false;
    m_deepShuffleRequestId = 0;
    m_collectAlbumsForDeepShuffle = false;
    if (m_deepShuffleBtn) {
        m_deepShuffleBtn->setEnabled(true);
        m_deepShuffleBtn->setText(tr("⇄  Deep Shuffle"));
    }
}

void GenreBrowserView::hideEvent(QHideEvent *event)
{
    cancelPendingDeepShuffle();
    QWidget::hideEvent(event);
}

void GenreBrowserView::refreshModeUi()
{
    const bool genreMode = (m_mode == BrowseMode::Genres);
    if (m_pageTitle)
        m_pageTitle->setText(genreMode ? tr("Browse Genres") : tr("Browse Playlists"));

    m_browseLabel->setVisible(genreMode);
    m_kindCombo->setVisible(genreMode);
    m_gapAfterKind->setVisible(genreMode);
    m_genreLabel->setVisible(genreMode);
    m_genreCombo->setVisible(genreMode);
    m_gapAfterGenre->setVisible(genreMode);
    m_typeLabel->setVisible(genreMode);
    m_typeCombo->setVisible(genreMode);

    if (genreMode) {
        m_playlistSearchBox->setVisible(false);
        m_playlistSearchLabel->setVisible(false);
        m_playlistSearchBtn->setVisible(false);
        m_deepShuffleBtn->setVisible(m_kindCombo->currentData().toString() == QStringLiteral("albums"));
        refreshGenreTypeChoices();
        return;
    }

    m_typeCombo->blockSignals(true);
    m_typeCombo->clear();
    m_typeCombo->addItem(tr("Search"), QStringLiteral("search"));
    m_typeCombo->blockSignals(false);
    m_playlistSearchLabel->setVisible(true);
    m_playlistSearchBox->setVisible(true);
    m_playlistSearchBtn->setVisible(true);
    m_deepShuffleBtn->setVisible(false);
    m_resultsStack->setCurrentIndex(1);
}

void GenreBrowserView::refreshGenreTypeChoices()
{
    m_typeCombo->blockSignals(true);
    m_typeCombo->clear();

    const QString kind = m_kindCombo->currentData().toString();
    if (kind == QStringLiteral("playlists")) {
        m_typeCombo->addItem(tr("Featured: Last Created"), QStringLiteral("last-created"));
        m_typeCombo->addItem(tr("Discover: New"), QStringLiteral("discover-new"));
        m_typeCombo->addItem(tr("Discover: Hi-Res"), QStringLiteral("discover-hires"));
        m_typeCombo->addItem(tr("Discover: Focus"), QStringLiteral("discover-focus"));
        m_typeCombo->addItem(tr("Discover: Qobuz Digs"), QStringLiteral("discover-qobuzdigs"));
        m_resultsStack->setCurrentIndex(1);
        m_deepShuffleBtn->setVisible(false);
    } else {
        m_typeCombo->addItem(tr("New Releases"), QStringLiteral("new-releases"));
        m_typeCombo->addItem(tr("Best Sellers"), QStringLiteral("best-sellers"));
        m_typeCombo->addItem(tr("Most Streamed"), QStringLiteral("most-streamed"));
        m_typeCombo->addItem(tr("Editor Picks"), QStringLiteral("editor-picks"));
        m_typeCombo->addItem(tr("Press Awards"), QStringLiteral("press-awards"));
        m_resultsStack->setCurrentIndex(0);
        m_deepShuffleBtn->setVisible(m_mode == BrowseMode::Genres);
    }

    m_typeCombo->blockSignals(false);
}

QString GenreBrowserView::currentGenreIds() const
{
    const QString data = m_genreCombo->currentData().toString();
    if (data == QStringLiteral("__all__"))
        return QString();

    if (data == QStringLiteral("__multi__")) {
        if (m_multiGenreIds.isEmpty())
            return QString();

        QList<qint64> ids = m_multiGenreIds.values();
        std::sort(ids.begin(), ids.end());
        QStringList out;
        out.reserve(ids.size());
        for (qint64 id : ids)
            out.push_back(QString::number(id));
        return out.join(QLatin1Char(','));
    }

    return data;
}

bool GenreBrowserView::chooseMultiGenres()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Select genres"));
    dlg.resize(320, 420);

    auto *layout = new QVBoxLayout(&dlg);
    auto *list = new QListWidget(&dlg);
    list->setAlternatingRowColors(true);
    layout->addWidget(list, 1);

    for (int i = 0; i < m_genreCombo->count(); ++i) {
        const QString data = m_genreCombo->itemData(i).toString();
        if (data == QStringLiteral("__all__") || data == QStringLiteral("__multi__"))
            continue;

        auto *item = new QListWidgetItem(m_genreCombo->itemText(i), list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        const qint64 id = data.toLongLong();
        item->setData(Qt::UserRole, id);
        item->setCheckState(m_multiGenreIds.contains(id) ? Qt::Checked : Qt::Unchecked);
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted)
        return false;

    m_multiGenreIds.clear();
    for (int i = 0; i < list->count(); ++i) {
        QListWidgetItem *item = list->item(i);
        if (item->checkState() == Qt::Checked)
            m_multiGenreIds.insert(item->data(Qt::UserRole).toLongLong());
    }
    return true;
}

void GenreBrowserView::updateMultiGenreLabel()
{
    const int multiIndex = m_genreCombo->count() - 1;
    if (multiIndex < 0)
        return;

    const QString text = m_multiGenreIds.isEmpty()
        ? tr("Multiple...")
        : tr("Multiple (%1)").arg(m_multiGenreIds.size());
    m_genreCombo->setItemText(multiIndex, text);
}

void GenreBrowserView::onGenresLoaded(const QJsonObject &result)
{
    m_genresLoaded = true;
    m_genreCombo->blockSignals(true);
    m_genreCombo->clear();
    m_genreCombo->addItem(tr("All genres"), QStringLiteral("__all__"));

    const QJsonArray items = result["items"].toArray();
    for (const auto &value : items) {
        const QJsonObject genre = value.toObject();
        m_genreCombo->addItem(
            genre["name"].toString(),
            static_cast<qint64>(genre["id"].toDouble()));
    }

    m_genreCombo->addItem(tr("Multiple..."), QStringLiteral("__multi__"));
    updateMultiGenreLabel();
    m_lastGenreComboIndex = 0;
    m_genreCombo->setCurrentIndex(0);

    m_genreCombo->blockSignals(false);
    onSelectionChanged();
}

void GenreBrowserView::onFeaturedAlbumsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId == 0 || requestId != m_albumPageRequestId)
        return;
    if (m_mode != BrowseMode::Genres
        || m_kindCombo->currentData().toString() != QStringLiteral("albums"))
        return;
    const QString genreIds = result["genre_ids"].toString();
    const QString type = result["type"].toString();
    const int offset = result["offset"].toInt();
    if (genreIds != currentGenreIds()
        || type != m_typeCombo->currentData().toString()
        || genreIds != m_lastAlbumGenreIds || type != m_lastAlbumType)
        return;
    m_resultsStack->setCurrentIndex(0);

    const QJsonArray items = result["items"].toArray();
    if (offset <= 0)
        m_albumList->setAlbums(items);
    else
        m_albumList->addAlbums(items);

    m_albumTotal = result["total"].toInt();
    m_albumOffset = offset + items.size();
    if (items.isEmpty())
        m_albumTotal = m_albumOffset;
    m_loadingAlbums = false;

    if (m_collectAlbumsForDeepShuffle) {
        if (m_albumOffset < m_albumTotal) {
            requestAlbumsPage(m_lastAlbumGenreIds, m_lastAlbumType, m_albumOffset, true);
            return;
        }
        m_collectAlbumsForDeepShuffle = false;
        startDeepShuffleFromLoadedAlbums();
        return;
    }

    // If the viewport is not scrollable yet, eagerly fetch more pages.
    // Deferred: the scrollbar maximum isn't updated until after layout runs.
    QTimer::singleShot(0, this, [this] {
        QScrollBar *bar = m_albumList->verticalScrollBar();
        if (bar && bar->maximum() == 0 && m_albumOffset < m_albumTotal)
            requestAlbumsPage(m_lastAlbumGenreIds, m_lastAlbumType, m_albumOffset, true);
    });
}

void GenreBrowserView::onFeaturedPlaylistsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId == 0 || requestId != m_playlistPageRequestId)
        return;
    if (m_mode != BrowseMode::Genres
        || m_kindCombo->currentData().toString() != QStringLiteral("playlists"))
        return;
    const QString genreIds = result["genre_ids"].toString();
    const QString type = result["type"].toString();
    const int offset = result["offset"].toInt();
    if (genreIds != currentGenreIds()
        || type != m_typeCombo->currentData().toString()
        || genreIds != m_lastPlaylistGenreIds || type != m_lastPlaylistType)
        return;
    m_resultsStack->setCurrentIndex(1);

    const QJsonArray items = result["items"].toArray();
    setPlaylistItems(items, offset > 0);
    m_playlistTotal = result["total"].toInt();
    m_playlistOffset = offset + items.size();
    if (items.isEmpty())
        m_playlistTotal = m_playlistOffset;
    m_loadingPlaylists = false;

    QTimer::singleShot(0, this, [this] {
        QScrollBar *bar = m_playlistList->verticalScrollBar();
        if (bar && bar->maximum() == 0 && m_playlistOffset < m_playlistTotal)
            requestPlaylistsPage(m_lastPlaylistGenreIds, m_lastPlaylistType, m_lastPlaylistTags, m_lastPlaylistQuery, m_playlistOffset, true);
    });
}

void GenreBrowserView::onDiscoverPlaylistsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId == 0 || requestId != m_playlistPageRequestId)
        return;
    if (m_mode != BrowseMode::Genres
        || m_kindCombo->currentData().toString() != QStringLiteral("playlists"))
        return;
    const QString genreIds = result["genre_ids"].toString();
    const QString tags = result["tags"].toString();
    const int offset = result["offset"].toInt();
    if (genreIds != currentGenreIds()
        || !m_lastPlaylistType.startsWith(QStringLiteral("discover-"))
        || genreIds != m_lastPlaylistGenreIds || tags != m_lastPlaylistTags)
        return;
    m_resultsStack->setCurrentIndex(1);

    const QJsonArray items = result["items"].toArray();
    setPlaylistItems(items, offset > 0);
    m_playlistTotal = result["total"].toInt();
    m_playlistOffset = offset + items.size();
    if (items.isEmpty())
        m_playlistTotal = m_playlistOffset;
    m_loadingPlaylists = false;

    QTimer::singleShot(0, this, [this] {
        QScrollBar *bar = m_playlistList->verticalScrollBar();
        if (bar && bar->maximum() == 0 && m_playlistOffset < m_playlistTotal)
            requestPlaylistsPage(m_lastPlaylistGenreIds, m_lastPlaylistType, m_lastPlaylistTags, m_lastPlaylistQuery, m_playlistOffset, true);
    });
}

void GenreBrowserView::onPlaylistSearchLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId == 0 || requestId != m_playlistPageRequestId)
        return;
    if (m_mode != BrowseMode::PlaylistSearch)
        return;
    const QString query = result["query"].toString();
    const int offset = result["offset"].toInt();
    if (query != m_lastPlaylistQuery
        || query != m_playlistSearchBox->text().trimmed())
        return;
    m_resultsStack->setCurrentIndex(1);

    const QJsonArray items = result["items"].toArray();
    setPlaylistItems(items, offset > 0);
    m_playlistTotal = result["total"].toInt();
    m_playlistOffset = offset + items.size();
    if (items.isEmpty())
        m_playlistTotal = m_playlistOffset;
    m_loadingPlaylists = false;

    // Eagerly fill the viewport, then switch to a manual "Load more" button.
    if (m_playlistOffset >= m_playlistTotal) {
        m_loadMorePlaylistsBtn->hide();
        m_searchViewportFilled = true;
    } else if (!m_searchViewportFilled) {
        QTimer::singleShot(0, this, [this] {
            QScrollBar *bar = m_playlistList->verticalScrollBar();
            if (bar && bar->maximum() == 0 && m_playlistOffset < m_playlistTotal) {
                requestPlaylistsPage(m_lastPlaylistGenreIds, m_lastPlaylistType,
                                     m_lastPlaylistTags, m_lastPlaylistQuery,
                                     m_playlistOffset, true);
            } else {
                m_searchViewportFilled = true;
                m_loadMorePlaylistsBtn->setVisible(m_playlistOffset < m_playlistTotal);
            }
        });
    } else {
        m_loadMorePlaylistsBtn->setVisible(true);
    }
}

void GenreBrowserView::onSelectionChanged()
{
    cancelPendingDeepShuffle();

    if (m_mode == BrowseMode::PlaylistSearch) {
        m_resultsStack->setCurrentIndex(1);
        m_playlistSearchLabel->setVisible(true);
        m_playlistSearchBox->setVisible(true);
        m_playlistSearchBtn->setVisible(true);
        m_deepShuffleBtn->setVisible(false);
        m_deepShuffleBtn->setEnabled(true);
        m_deepShuffleBtn->setText(tr("⇄  Deep Shuffle"));
        const QString query = m_playlistSearchBox->text().trimmed();
        if (query.size() < 2) {
            m_playlistPageRequestId = 0;
            m_playlistList->clear();
            m_playlistOffset = 0;
            m_playlistTotal = 0;
            m_loadingPlaylists = false;
            m_searchViewportFilled = false;
            m_loadMorePlaylistsBtn->hide();
        } else {
            requestPlaylistsPage(QString(), QStringLiteral("search"), QString(), query, 0, false);
        }
        return;
    }

    if (m_genreCombo->count() == 0)
        return;

    const QString genreIds = currentGenreIds();
    const QString type = m_typeCombo->currentData().toString();
    const QString kind = m_kindCombo->currentData().toString();
    m_playlistSearchLabel->setVisible(false);
    m_playlistSearchBox->setVisible(false);
    m_playlistSearchBtn->setVisible(false);

    if (kind == QStringLiteral("playlists")) {
        m_resultsStack->setCurrentIndex(1);
        m_deepShuffleBtn->setVisible(false);
        m_deepShuffleBtn->setEnabled(true);
        m_deepShuffleBtn->setText(tr("⇄  Deep Shuffle"));
        if (type == QStringLiteral("discover-new"))
            requestPlaylistsPage(genreIds, type, QStringLiteral("new"), QString(), 0, false);
        else if (type == QStringLiteral("discover-hires"))
            requestPlaylistsPage(genreIds, type, QStringLiteral("hi-res"), QString(), 0, false);
        else if (type == QStringLiteral("discover-focus"))
            requestPlaylistsPage(genreIds, type, QStringLiteral("focus"), QString(), 0, false);
        else if (type == QStringLiteral("discover-qobuzdigs"))
            requestPlaylistsPage(genreIds, type, QStringLiteral("qobuzdigs"), QString(), 0, false);
        else
            requestPlaylistsPage(genreIds, type, QString(), QString(), 0, false);
    } else {
        m_resultsStack->setCurrentIndex(0);
        m_deepShuffleBtn->setVisible(m_mode == BrowseMode::Genres);
        m_deepShuffleBtn->setEnabled(true);
        m_deepShuffleBtn->setText(tr("⇄  Deep Shuffle"));
        requestAlbumsPage(genreIds, type, 0, false);
    }
}

QStringList GenreBrowserView::currentAlbumIds() const
{
    QStringList ids;
    for (int i = 0; i < m_albumList->topLevelItemCount(); ++i) {
        const QString id = m_albumList->topLevelItem(i)->data(1, Qt::UserRole).toString();
        if (!id.isEmpty())
            ids.push_back(id);
    }
    return ids;
}

void GenreBrowserView::startDeepShuffleFromLoadedAlbums()
{
    const QStringList albumIds = currentAlbumIds();
    if (albumIds.isEmpty()) {
        m_deepShuffleBtn->setEnabled(true);
        m_deepShuffleBtn->setText(tr("⇄  Deep Shuffle"));
        return;
    }

    m_waitingDeepShuffle = true;
    m_deepShuffleBtn->setEnabled(false);
    m_deepShuffleBtn->setText(tr("Loading…"));
    m_deepShuffleRequestId = m_backend->getAlbumsTracks(albumIds);
}

void GenreBrowserView::requestAlbumsPage(const QString &genreIds, const QString &type, int offset, bool append)
{
    if (append && m_loadingAlbums)
        return;

    if (!append) {
        m_loadingAlbums = false;
        m_albumOffset = 0;
        m_albumTotal = 0;
    }

    m_lastAlbumGenreIds = genreIds;
    m_lastAlbumType = type;
    m_loadingAlbums = true;
    m_albumPageRequestId = m_backend->getFeaturedAlbums(
        genreIds, type, 50, static_cast<quint32>(offset));
}

void GenreBrowserView::requestPlaylistsPage(const QString &genreIds, const QString &type, const QString &tags, const QString &query, int offset, bool append)
{
    if (append && m_loadingPlaylists)
        return;

    if (!append) {
        m_loadingPlaylists = false;
        m_playlistOffset = 0;
        m_playlistTotal = 0;
        m_loadMorePlaylistsBtn->hide();
        if (type == QStringLiteral("search"))
            m_searchViewportFilled = false;
    }

    m_lastPlaylistGenreIds = genreIds;
    m_lastPlaylistType = type;
    m_lastPlaylistTags = tags;
    m_lastPlaylistQuery = query;
    m_loadingPlaylists = true;

    if (type == QStringLiteral("search")) {
        m_playlistPageRequestId = m_backend->searchPlaylists(
            query, 25, static_cast<quint32>(offset));
    } else if (type.startsWith(QStringLiteral("discover-"))) {
        m_playlistPageRequestId = m_backend->discoverPlaylists(
            genreIds, tags, 25, static_cast<quint32>(offset));
    } else {
        m_playlistPageRequestId = m_backend->getFeaturedPlaylists(
            genreIds, type, 25, static_cast<quint32>(offset));
    }
}

void GenreBrowserView::onAlbumScroll(int value)
{
    if (m_mode != BrowseMode::Genres)
        return;
    if (m_kindCombo->currentData().toString() != QStringLiteral("albums"))
        return;
    if (m_loadingAlbums)
        return;
    if (m_albumOffset >= m_albumTotal)
        return;

    QScrollBar *bar = m_albumList->verticalScrollBar();
    if (!bar || value < (bar->maximum() - 12))
        return;

    requestAlbumsPage(m_lastAlbumGenreIds, m_lastAlbumType, m_albumOffset, true);
}

void GenreBrowserView::onPlaylistScroll(int value)
{
    // Search results use a manual "Load more" button instead of infinite scroll.
    if (m_lastPlaylistType == QStringLiteral("search"))
        return;
    if (m_loadingPlaylists)
        return;
    if (m_playlistOffset >= m_playlistTotal)
        return;

    QScrollBar *bar = m_playlistList->verticalScrollBar();
    if (!bar || value < (bar->maximum() - 12))
        return;

    requestPlaylistsPage(
        m_lastPlaylistGenreIds,
        m_lastPlaylistType,
        m_lastPlaylistTags,
        m_lastPlaylistQuery,
        m_playlistOffset,
        true);
}

void GenreBrowserView::onDeepShuffleClicked()
{
    m_deepShuffleBtn->setEnabled(false);
    m_deepShuffleBtn->setText(tr("Loading…"));

    if (m_loadingAlbums) {
        m_collectAlbumsForDeepShuffle = true;
        return;
    }

    if (m_albumOffset < m_albumTotal) {
        m_collectAlbumsForDeepShuffle = true;
        requestAlbumsPage(m_lastAlbumGenreIds, m_lastAlbumType, m_albumOffset, true);
        return;
    }

    startDeepShuffleFromLoadedAlbums();
}

bool GenreBrowserView::tryHandleDeepShuffleTracks(const QJsonArray &tracks, quint64 requestId)
{
    if (!m_waitingDeepShuffle || requestId == 0 || requestId != m_deepShuffleRequestId)
        return false;
    if (!isVisible()) {
        cancelPendingDeepShuffle();
        return true;
    }

    m_waitingDeepShuffle = false;
    m_deepShuffleRequestId = 0;
    m_collectAlbumsForDeepShuffle = false;
    m_deepShuffleBtn->setEnabled(true);
    m_deepShuffleBtn->setText(tr("⇄  Deep Shuffle"));

    if (tracks.isEmpty())
        return true;

    m_queue->setContext(tracks, 0);
    m_queue->shuffleNow();
    const quint64 startUid = m_queue->startEntryUid();
    const QJsonObject first = m_queue->trackForEntry(startUid);
    const qint64 id = static_cast<qint64>(first["id"].toDouble());
    if (id > 0)
        emit playTrackRequested(id);
    return true;
}

void GenreBrowserView::onAlbumContextMenu(const QPoint &pos)
{
    QTreeWidgetItem *item = m_albumList->itemAt(pos);
    if (!item)
        return;

    const QString albumId = item->data(1, Qt::UserRole).toString();
    if (albumId.isEmpty())
        return;
    const qint64 artistId = item->data(2, Qt::UserRole).toLongLong();
    const QString albumTitle = item->text(1);
    const QString artistName = item->text(2);
    const bool isFav = m_favAlbumIds.contains(albumId);

    QMenu menu(this);
    auto *openAlbum = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/view-media-album-cover.svg")),
        tr("Open album: %1").arg(QString(albumTitle).replace(QLatin1Char('&'), QStringLiteral("&&"))));
    connect(openAlbum, &QAction::triggered, this, [this, albumId] {
        emit albumSelected(albumId);
    });

    if (artistId > 0) {
        auto *openArtist = menu.addAction(
            QIcon(QStringLiteral(":/res/icons/view-media-artist.svg")),
            tr("Open artist: %1").arg(QString(artistName).replace(QLatin1Char('&'), QStringLiteral("&&"))));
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
    auto *albumNext = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/media-skip-forward.svg")), tr("Play album next"));
    connect(albumNext, &QAction::triggered, this, [this, albumId] {
        m_albumQueueHelper->request(albumId, AlbumQueueHelper::PlayNext);
    });
    auto *albumQueue = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/media-playlist-append.svg")), tr("Add album to queue"));
    connect(albumQueue, &QAction::triggered, this, [this, albumId] {
        m_albumQueueHelper->request(albumId, AlbumQueueHelper::AddToQueue);
    });

    menu.addSeparator();
    auto *favorite = menu.addAction(
        QIcon(isFav ? QStringLiteral(":/res/icons/non-starred-symbolic.svg")
                    : QStringLiteral(":/res/icons/starred-symbolic.svg")),
        isFav ? tr("Remove from favorites") : tr("Add to favorites"));
    connect(favorite, &QAction::triggered, this, [this, albumId, isFav] {
        emit albumFavoriteToggled(albumId, !isFav);
    });

    menu.addSeparator();
    auto *download = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/download.svg")), tr("Download album"));
    connect(download, &QAction::triggered, this, [this, albumId] {
        emit downloadAlbumRequested(albumId);
    });

    menu.exec(m_albumList->viewport()->mapToGlobal(pos));
}

void GenreBrowserView::onPlaylistActivated(QTreeWidgetItem *item, int)
{
    if (!item)
        return;

    const qint64 playlistId = item->data(0, Qt::UserRole).toLongLong();
    if (playlistId > 0)
        emit playlistSelected(playlistId);
}

void GenreBrowserView::onPlaylistContextMenu(const QPoint &pos)
{
    QTreeWidgetItem *item = m_playlistList->itemAt(pos);
    if (!item)
        return;

    const qint64 playlistId = item->data(0, Qt::UserRole).toLongLong();
    if (playlistId <= 0)
        return;

    QMenu menu(this);
    auto *openPlaylist = menu.addAction(
        QIcon(":/res/icons/view-media-playlist.svg"), tr("Open playlist"));
    connect(openPlaylist, &QAction::triggered, this, [this, playlistId] {
        emit playlistSelected(playlistId);
    });
    menu.exec(m_playlistList->viewport()->mapToGlobal(pos));
}

void GenreBrowserView::setPlaylistItems(const QJsonArray &items, bool append)
{
    if (!append)
        m_playlistList->clear();

    QFont tagFont;
    tagFont.setBold(true);
    tagFont.setPointSizeF(tagFont.pointSizeF() * 0.85);

    for (const auto &value : items) {
        const QJsonObject playlist = value.toObject();
        const qint64 playlistId = static_cast<qint64>(playlist["id"].toDouble());
        const QString name = playlist["name"].toString();
        const QString owner = playlist["owner"].toObject()["name"].toString();
        const int tracksCount = playlist["tracks_count"].toInt();

        auto *item = new QTreeWidgetItem(m_playlistList,
            QStringList{QStringLiteral("P"), name, owner, tracksCount > 0 ? QString::number(tracksCount) : QString()});
        item->setData(0, Qt::UserRole, playlistId);
        item->setForeground(0, Colors::BadgeBlue);
        item->setFont(0, tagFont);
        item->setTextAlignment(0, Qt::AlignCenter);
    }
}
