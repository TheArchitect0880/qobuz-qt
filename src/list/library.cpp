#include "library.hpp"
#include "../util/icon.hpp"

#include <QAction>
#include <QDateTime>
#include <QFont>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

namespace List
{

static constexpr int TypeRole    = Qt::UserRole + 1;
static constexpr int IdRole      = Qt::UserRole + 2;
static constexpr int NameRole    = Qt::UserRole + 3;
static constexpr int IsOwnerRole = Qt::UserRole + 4;

enum NodeType {
    NodeGroup = 0,
    NodeFavTracks,
    NodeFavAlbums,
    NodeFavArtists,
    NodePlaylist,
    NodeBrowseGenres,
    NodeBrowseAwards,
    NodeBrowsePlaylists,
};

namespace
{
QString menuLabel(QString text)
{
    return text.replace(QLatin1Char('&'), QStringLiteral("&&"));
}
}

Library::Library(QobuzBackend *backend, QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
{
    m_myLibExpanded = AppSettings::instance().librarySectionExpanded(
        QStringLiteral("my_library"), true);
    m_playlistsExpanded = AppSettings::instance().librarySectionExpanded(
        QStringLiteral("playlists"), true);
    m_browseExpanded = AppSettings::instance().librarySectionExpanded(
        QStringLiteral("browse"), true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(tr("Filter library…"));
    m_filterEdit->setClearButtonEnabled(true);
    m_filterEdit->setAccessibleName(tr("Filter library"));
    auto *filterWrap = new QWidget(this);
    auto *filterLayout = new QVBoxLayout(filterWrap);
    filterLayout->setContentsMargins(6, 6, 6, 4);
    filterLayout->addWidget(m_filterEdit);
    layout->addWidget(filterWrap);

    m_tree = new QTreeWidget(this);
    m_tree->setColumnCount(2);
    m_tree->setHeaderHidden(true);
    m_tree->setRootIsDecorated(true);
    m_tree->setIndentation(14);
    m_tree->setUniformRowHeights(true);
    m_tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tree->setIconSize(QSize(16, 16));
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(m_tree, 1);

    buildStaticNodes();

    connect(m_backend, &QobuzBackend::userPlaylistsLoaded,
            this, &Library::onUserPlaylistsLoaded);
    auto handleCreatedPlaylist = [this](const QJsonObject &playlist) {
        const qint64 id = static_cast<qint64>(playlist["id"].toDouble());
        const QString name = playlist["name"].toString().trimmed();
        if (id > 0 && !name.isEmpty()) {
            m_pendingOwnedPlaylists.insert(id, name);
            upsertPlaylistItem(id, name, true);
        }
        refresh();
    };
    connect(m_backend, &QobuzBackend::playlistCreated,
            this, handleCreatedPlaylist);
    connect(m_backend, &QobuzBackend::playlistDuplicated,
            this, handleCreatedPlaylist);
    connect(m_backend, &QobuzBackend::playlistDeleted,
            this, [this](const QJsonObject &result) {
        const qint64 deletedId = static_cast<qint64>(result["playlist_id"].toDouble());
        m_pendingOwnedPlaylists.remove(deletedId);
        if (deletedId == m_openPlaylistId) {
            m_openPlaylistId = 0;
            emit openPlaylistDeleted();
        }
        refresh();
    });
    connect(m_tree, &QTreeWidget::itemClicked,
            this, &Library::onItemActivated);
    connect(m_tree, &QTreeWidget::itemActivated,
            this, &Library::onItemActivated);
    connect(m_tree, &QTreeWidget::customContextMenuRequested,
            this, &Library::onContextMenuRequested);
    connect(m_filterEdit, &QLineEdit::textChanged,
            this, &Library::onFilterChanged);
    connect(m_tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *item) {
        if (!m_filterEdit->text().trimmed().isEmpty())
            return;
        if (item == m_myLibNode) {
            m_myLibExpanded = true;
            AppSettings::instance().setLibrarySectionExpanded(QStringLiteral("my_library"), true);
        } else if (item == m_playlistsNode) {
            m_playlistsExpanded = true;
            AppSettings::instance().setLibrarySectionExpanded(QStringLiteral("playlists"), true);
        } else if (item == m_browseNode) {
            m_browseExpanded = true;
            AppSettings::instance().setLibrarySectionExpanded(QStringLiteral("browse"), true);
        }
    });
    connect(m_tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem *item) {
        if (!m_filterEdit->text().trimmed().isEmpty())
            return;
        if (item == m_myLibNode) {
            m_myLibExpanded = false;
            AppSettings::instance().setLibrarySectionExpanded(QStringLiteral("my_library"), false);
        } else if (item == m_playlistsNode) {
            m_playlistsExpanded = false;
            AppSettings::instance().setLibrarySectionExpanded(QStringLiteral("playlists"), false);
        } else if (item == m_browseNode) {
            m_browseExpanded = false;
            AppSettings::instance().setLibrarySectionExpanded(QStringLiteral("browse"), false);
        }
    });
}

void Library::buildStaticNodes()
{
    auto makeGroup = [this](const QString &name, const QString &iconName) {
        auto *item = new QTreeWidgetItem(m_tree, QStringList{name});
        item->setData(0, TypeRole, NodeGroup);
        item->setData(0, NameRole, name);
        item->setIcon(0, Icon::get(iconName));
        QFont font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setForeground(1, QColor("#9a9a9a"));
        item->setFlags(item->flags() & ~Qt::ItemIsSelectable);
        return item;
    };

    auto makeLeaf = [](QTreeWidgetItem *parent, const QString &name,
                       const QString &iconName, int type) {
        auto *item = new QTreeWidgetItem(parent, QStringList{name});
        item->setData(0, TypeRole, type);
        item->setData(0, NameRole, name);
        item->setIcon(0, Icon::get(iconName));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setForeground(1, QColor("#9a9a9a"));
        return item;
    };

    // My Library
    m_myLibNode = makeGroup(tr("My Library"), QStringLiteral("starred-symbolic"));
    m_myLibNode->setExpanded(m_myLibExpanded);

    m_favTracksNode = makeLeaf(m_myLibNode, tr("Favorite Tracks"),
                               QStringLiteral("view-media-track"), NodeFavTracks);
    m_favAlbumsNode = makeLeaf(m_myLibNode, tr("Favorite Albums"),
                               QStringLiteral("view-media-album-cover"), NodeFavAlbums);
    m_favArtistsNode = makeLeaf(m_myLibNode, tr("Favorite Artists"),
                                QStringLiteral("view-media-artist"), NodeFavArtists);

    // Playlists
    m_playlistsNode = makeGroup(tr("Playlists"), QStringLiteral("view-media-playlist"));
    m_playlistsNode->setExpanded(m_playlistsExpanded);

    // Browse
    m_browseNode = makeGroup(tr("Browse"), QStringLiteral("edit-find"));
    m_browseNode->setExpanded(m_browseExpanded);

    m_genresNode = makeLeaf(m_browseNode, tr("Genres"),
                            QStringLiteral("media-optical-audio"), NodeBrowseGenres);
    m_awardsNode = makeLeaf(m_browseNode, tr("Awards"),
                            QStringLiteral("starred-symbolic"), NodeBrowseAwards);
    m_browsePlaylistsNode = makeLeaf(m_browseNode, tr("Playlists"),
                                     QStringLiteral("view-media-playlist"), NodeBrowsePlaylists);
}

void Library::refresh()
{
    m_playlistsRequestId = m_backend->getUserPlaylists();
}

void Library::clearUserData()
{
    while (m_playlistsNode->childCount() > 0)
        delete m_playlistsNode->takeChild(0);
    m_playlistItems.clear();
    m_pendingOwnedPlaylists.clear();
    m_playlistsRequestId = 0;
    m_openPlaylistId = 0;
    m_activeItem = ActiveItem::None;
    m_activePlaylistId = 0;
    m_lastActivatedKey.clear();
    m_favTrackCount = -1;
    m_favAlbumCount = -1;
    m_favArtistCount = -1;
    updateCount(m_favTracksNode, -1);
    updateCount(m_favAlbumsNode, -1);
    updateCount(m_favArtistsNode, -1);
    updatePlaylistCount();
    {
        const QSignalBlocker blocker(m_filterEdit);
        m_filterEdit->clear();
    }
    applyFilter();
    m_tree->clearSelection();
    emit userPlaylistIdsChanged({});
    emit userPlaylistsChanged({});
}

void Library::setFavTrackCount(int count)
{
    m_favTrackCount = count;
    updateCount(m_favTracksNode, count);
}

void Library::setFavAlbumCount(int count)
{
    m_favAlbumCount = count;
    updateCount(m_favAlbumsNode, count);
}

void Library::setFavArtistCount(int count)
{
    m_favArtistCount = count;
    updateCount(m_favArtistsNode, count);
}

void Library::updateCount(QTreeWidgetItem *item, int count)
{
    if (!item)
        return;
    item->setText(1, count >= 0 ? QString::number(count) : QString());
}

void Library::updatePlaylistCount()
{
    updateCount(m_playlistsNode, m_playlistItems.size());
}

void Library::setActiveItem(ActiveItem item, qint64 playlistId)
{
    m_activeItem = item;
    m_activePlaylistId = playlistId;
    updateActiveSelection();
}

void Library::updateActiveSelection()
{
    if (!m_tree)
        return;
    QTreeWidgetItem *target = nullptr;
    switch (m_activeItem) {
    case ActiveItem::FavTracks:       target = m_favTracksNode; break;
    case ActiveItem::FavAlbums:       target = m_favAlbumsNode; break;
    case ActiveItem::FavArtists:      target = m_favArtistsNode; break;
    case ActiveItem::BrowseGenres:    target = m_genresNode; break;
    case ActiveItem::BrowseAwards:    target = m_awardsNode; break;
    case ActiveItem::BrowsePlaylists: target = m_browsePlaylistsNode; break;
    case ActiveItem::Playlist:
        target = m_playlistItems.value(m_activePlaylistId, nullptr);
        break;
    case ActiveItem::None:
    default:
        break;
    }

    if (!target || target->isHidden()) {
        m_tree->clearSelection();
        return;
    }
    m_tree->setCurrentItem(target, 0,
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_tree->scrollToItem(target);
}

void Library::notifyPlaylistListsChanged()
{
    QSet<qint64> allPlaylistIds;
    QVector<QPair<qint64, QString>> editablePlaylists;
    for (int i = 0; i < m_playlistsNode->childCount(); ++i) {
        QTreeWidgetItem *item = m_playlistsNode->child(i);
        if (!item)
            continue;
        const qint64 id = item->data(0, IdRole).toLongLong();
        if (id <= 0)
            continue;
        allPlaylistIds.insert(id);
        if (item->data(0, IsOwnerRole).toBool())
            editablePlaylists.append({id, item->text(0)});
    }
    emit userPlaylistIdsChanged(allPlaylistIds);
    emit userPlaylistsChanged(editablePlaylists);
}

void Library::upsertPlaylistItem(qint64 id, const QString &name, bool isOwner)
{
    if (id <= 0 || !m_playlistsNode)
        return;
    if (QTreeWidgetItem *existing = m_playlistItems.take(id)) {
        const int index = m_playlistsNode->indexOfChild(existing);
        if (index >= 0)
            delete m_playlistsNode->takeChild(index);
    }

    const auto lessThan = [](const QString &leftName, qint64 leftId,
                             const QString &rightName, qint64 rightId) {
        const int cmp = QString::compare(leftName, rightName, Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : leftId < rightId;
    };
    int insertAt = m_playlistsNode->childCount();
    for (int i = 0; i < m_playlistsNode->childCount(); ++i) {
        QTreeWidgetItem *child = m_playlistsNode->child(i);
        if (!child)
            continue;
        const qint64 childId = child->data(0, IdRole).toLongLong();
        if (lessThan(name, id, child->text(0), childId)) {
            insertAt = i;
            break;
        }
    }

    auto *item = new QTreeWidgetItem(QStringList{name});
    item->setData(0, TypeRole, NodePlaylist);
    item->setData(0, IdRole, id);
    item->setData(0, NameRole, name);
    item->setData(0, IsOwnerRole, isOwner);
    item->setIcon(0, Icon::playlist());
    item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    item->setForeground(1, QColor("#9a9a9a"));
    m_playlistsNode->insertChild(insertAt, item);
    m_playlistItems.insert(id, item);

    updatePlaylistCount();
    applyFilter();
    updateActiveSelection();
    notifyPlaylistListsChanged();
}

void Library::onUserPlaylistsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (requestId != 0 && requestId != m_playlistsRequestId)
        return;
    if (requestId != 0)
        m_playlistsRequestId = 0;

    while (m_playlistsNode->childCount() > 0)
        delete m_playlistsNode->takeChild(0);
    m_playlistItems.clear();

    struct Row {
        qint64 id = 0;
        QString name;
        bool isOwner = false;
    };

    QSet<qint64> seenIds;
    QVector<Row> rows;
    const qint64 myUserId = AppSettings::instance().userId();
    const QJsonArray items = result["items"].toArray();
    for (const auto &v : items) {
        const QJsonObject pl = v.toObject();
        const qint64 id = static_cast<qint64>(pl["id"].toDouble());
        const qint64 ownId = static_cast<qint64>(pl["owner"].toObject()["id"].toDouble());
        Row row;
        row.id = id;
        row.name = pl["name"].toString();
        row.isOwner = (myUserId > 0 && ownId == myUserId)
            || m_pendingOwnedPlaylists.contains(id);
        if (id > 0)
            seenIds.insert(id);
        rows.append(row);
    }

    // Keep locally confirmed creations visible until a fresh server listing
    // includes them, so an older or lagging response cannot remove them.
    for (auto it = m_pendingOwnedPlaylists.cbegin();
         it != m_pendingOwnedPlaylists.cend(); ++it) {
        if (!seenIds.contains(it.key()))
            rows.append(Row{it.key(), it.value(), true});
    }
    for (auto it = m_pendingOwnedPlaylists.begin();
         it != m_pendingOwnedPlaylists.end();) {
        if (seenIds.contains(it.key()))
            it = m_pendingOwnedPlaylists.erase(it);
        else
            ++it;
    }

    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : a.id < b.id;
    });

    for (const Row &row : rows) {
        auto *item = new QTreeWidgetItem(m_playlistsNode, QStringList{row.name});
        item->setData(0, TypeRole, NodePlaylist);
        item->setData(0, IdRole, row.id);
        item->setData(0, NameRole, row.name);
        item->setData(0, IsOwnerRole, row.isOwner);
        item->setIcon(0, Icon::playlist());
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setForeground(1, QColor("#9a9a9a"));
        if (row.id > 0)
            m_playlistItems.insert(row.id, item);
    }

    updatePlaylistCount();
    applyFilter();
    updateActiveSelection();
    notifyPlaylistListsChanged();
}

void Library::onContextMenuRequested(const QPoint &pos)
{
    QTreeWidgetItem *item = m_tree->itemAt(pos);
    const bool isPlaylistItem = item
        && item->parent() == m_playlistsNode
        && item->data(0, TypeRole).toInt() == NodePlaylist;

    QMenu menu(this);

    auto *newPl = menu.addAction(Icon::get(QStringLiteral("list-add")), tr("New Playlist…"));
    connect(newPl, &QAction::triggered, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(
            this, tr("New Playlist"), tr("Playlist name:"),
            QLineEdit::Normal, QString(), &ok);
        if (ok && !name.trimmed().isEmpty())
            m_backend->createPlaylist(name.trimmed());
    });

    if (isPlaylistItem) {
        const qint64  plId    = item->data(0, IdRole).toLongLong();
        const QString plName  = item->data(0, NameRole).toString();
        const bool    isOwner = item->data(0, IsOwnerRole).toBool();

        menu.addSeparator();
        auto *downloadPl = menu.addAction(
            Icon::get(QStringLiteral("download")),
            tr("Download \"%1\"").arg(menuLabel(plName)));
        connect(downloadPl, &QAction::triggered, this, [this, plId, plName] {
            emit playlistDownloadRequested(plId, plName);
        });

        auto *duplicatePl = menu.addAction(
            Icon::get(QStringLiteral("edit-copy")), tr("Duplicate…"));
        connect(duplicatePl, &QAction::triggered, this, [this, plId, plName] {
            bool ok = false;
            const QString suggested = tr("%1 (copy)").arg(plName);
            const QString name = QInputDialog::getText(
                this, tr("Duplicate Playlist"), tr("New playlist name:"),
                QLineEdit::Normal, suggested, &ok);
            if (ok && !name.trimmed().isEmpty())
                emit playlistDuplicateRequested(plId, name.trimmed());
        });

        if (isOwner) {
            auto *renamePl = menu.addAction(
                Icon::get(QStringLiteral("document-edit")), tr("Rename…"));
            connect(renamePl, &QAction::triggered, this, [this, plId, plName] {
                bool ok = false;
                const QString name = QInputDialog::getText(
                    this, tr("Rename Playlist"), tr("Playlist name:"),
                    QLineEdit::Normal, plName, &ok);
                const QString trimmed = name.trimmed();
                if (ok && !trimmed.isEmpty() && trimmed != plName)
                    emit playlistRenameRequested(plId, trimmed);
            });

            auto *delPl = menu.addAction(
                Icon::get(QStringLiteral("list-remove")),
                tr("Delete \"%1\"…").arg(menuLabel(plName)));
            connect(delPl, &QAction::triggered, this, [this, plId, plName] {
                const auto answer = QMessageBox::question(
                    this,
                    tr("Delete Playlist"),
                    tr("Permanently delete \"%1\"? This cannot be undone.").arg(plName),
                    QMessageBox::Yes | QMessageBox::Cancel,
                    QMessageBox::Cancel);
                if (answer == QMessageBox::Yes)
                    m_backend->deletePlaylist(plId);
            });
        }
    }

    menu.exec(m_tree->viewport()->mapToGlobal(pos));
}

void Library::onItemActivated(QTreeWidgetItem *item, int)
{
    activateItem(item);
}

void Library::activateItem(QTreeWidgetItem *item)
{
    if (!item)
        return;
    const int type = item->data(0, TypeRole).toInt();

    QString key;
    switch (type) {
    case NodeFavTracks:       key = QStringLiteral("fav-tracks"); break;
    case NodeFavAlbums:       key = QStringLiteral("fav-albums"); break;
    case NodeFavArtists:      key = QStringLiteral("fav-artists"); break;
    case NodeBrowseGenres:    key = QStringLiteral("genres"); break;
    case NodeBrowseAwards:    key = QStringLiteral("awards"); break;
    case NodeBrowsePlaylists: key = QStringLiteral("browse-playlists"); break;
    case NodePlaylist:
        key = QStringLiteral("playlist:%1").arg(item->data(0, IdRole).toLongLong());
        break;
    default:
        return;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (key == m_lastActivatedKey && now - m_lastActivatedMs < 350)
        return;
    m_lastActivatedKey = key;
    m_lastActivatedMs = now;

    switch (type) {
    case NodeFavTracks:
        setActiveItem(ActiveItem::FavTracks);
        emit favTracksRequested();
        break;
    case NodeFavAlbums:
        setActiveItem(ActiveItem::FavAlbums);
        emit favAlbumsRequested();
        break;
    case NodeFavArtists:
        setActiveItem(ActiveItem::FavArtists);
        emit favArtistsRequested();
        break;
    case NodeBrowseGenres:
        setActiveItem(ActiveItem::BrowseGenres);
        emit browseGenresRequested();
        break;
    case NodeBrowseAwards:
        setActiveItem(ActiveItem::BrowseAwards);
        emit browseAwardsRequested();
        break;
    case NodeBrowsePlaylists:
        setActiveItem(ActiveItem::BrowsePlaylists);
        emit browsePlaylistsRequested();
        break;
    case NodePlaylist: {
        const qint64 id = item->data(0, IdRole).toLongLong();
        const QString name = item->data(0, NameRole).toString();
        m_openPlaylistId = id;
        setActiveItem(ActiveItem::Playlist, id);
        emit playlistRequested(id, name);
        break;
    }
    default:
        break;
    }
}

void Library::onFilterChanged(const QString &)
{
    applyFilter();
}

void Library::restoreExpansionStates()
{
    m_myLibNode->setExpanded(m_myLibExpanded);
    m_playlistsNode->setExpanded(m_playlistsExpanded);
    m_browseNode->setExpanded(m_browseExpanded);
}

void Library::applyFilter()
{
    if (!m_filterEdit || !m_tree)
        return;
    const QString needle = m_filterEdit->text().trimmed();

    auto filterGroup = [&needle](QTreeWidgetItem *group) {
        bool anyVisible = false;
        for (int i = 0; i < group->childCount(); ++i) {
            QTreeWidgetItem *child = group->child(i);
            const QString label = child->data(0, NameRole).toString();
            const bool match = needle.isEmpty()
                || label.contains(needle, Qt::CaseInsensitive);
            child->setHidden(!match);
            if (match)
                anyVisible = true;
        }
        group->setHidden(!needle.isEmpty() && !anyVisible);
        if (!needle.isEmpty() && anyVisible)
            group->setExpanded(true);
    };

    filterGroup(m_myLibNode);
    filterGroup(m_playlistsNode);
    filterGroup(m_browseNode);

    if (needle.isEmpty())
        restoreExpansionStates();
    updateActiveSelection();
}

} // namespace List
