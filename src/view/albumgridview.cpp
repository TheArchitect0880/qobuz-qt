#include "albumgridview.hpp"
#include "../util/album.hpp"
#include "../util/artworkcache.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QIcon>
#include <QJsonValue>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QShowEvent>
#include <QStyledItemDelegate>
#include <QTimer>

namespace
{
constexpr int AlbumIdRole      = Qt::UserRole + 10;
constexpr int SubtitleRole     = Qt::UserRole + 11;
constexpr int CoverUrlRole     = Qt::UserRole + 12;
constexpr int CoverPixmapRole  = Qt::UserRole + 13;
constexpr int AlbumJsonRole    = Qt::UserRole + 14;
constexpr int QualityRole      = Qt::UserRole + 15;
constexpr int ExplicitRole     = Qt::UserRole + 16;

constexpr int kPreferredCardWidth = 184;
constexpr int kMaxCardWidth       = 240;
constexpr int kCardHeightExtra    = 70;
constexpr int kCardSidePadding    = 11;

QPixmap squarePixmap(const QPixmap &source, int size)
{
    QImage out(size, size, QImage::Format_ARGB32_Premultiplied);
    out.fill(QColor("#1a1a1a"));
    if (source.isNull())
        return QPixmap::fromImage(out);
    // Work in physical pixels so a DPR-tagged thumbnail reused after source
    // cache eviction fills the whole card instead of its top-left quadrant.
    const QImage image = source.toImage();
    const QImage scaled = image.scaled(size, size, Qt::KeepAspectRatioByExpanding,
                                       Qt::SmoothTransformation);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage((size - scaled.width()) / 2, (size - scaled.height()) / 2, scaled);
    p.end();
    return QPixmap::fromImage(out);
}

QPixmap scaledCoverPixmap(const QPixmap &source, int logicalSize, qreal dpr)
{
    if (source.isNull() || logicalSize <= 0)
        return {};
    const int physicalSize = qMax(1, qRound(logicalSize * qMax<qreal>(1.0, dpr)));
    QPixmap out = squarePixmap(source, physicalSize);
    out.setDevicePixelRatio(qMax<qreal>(1.0, dpr));
    return out;
}

class AlbumCardDelegate : public QStyledItemDelegate
{
public:
    explicit AlbumCardDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        if (const auto *view = qobject_cast<const QListWidget *>(parent())) {
            const QSize grid = view->gridSize();
            if (grid.isValid())
                return grid;
        }
        return QSize(kPreferredCardWidth, kPreferredCardWidth + kCardHeightExtra);
    }

    void paint(QPainter *p, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        p->save();
        p->setClipRect(option.rect);
        p->setRenderHint(QPainter::Antialiasing);
        p->setRenderHint(QPainter::SmoothPixmapTransform);

        const bool selected = option.state & QStyle::State_Selected;
        const bool hover = option.state & QStyle::State_MouseOver;
        const QRect card = option.rect.adjusted(3, 3, -3, -3);

        if (selected || hover) {
            p->setPen(QPen(selected ? QColor("#FFB232") : QColor("#343434"), 1));
            p->setBrush(selected ? QColor("#2b2415") : QColor("#202020"));
            p->drawRoundedRect(card.adjusted(0, 0, -1, -1), 6, 6);
        }

        const int coverSide = qMax(1, card.width() - 16);
        const QRect cover(card.x() + (card.width() - coverSide) / 2,
                          card.y() + 6, coverSide, coverSide);

        p->save();
        QPainterPath clip;
        clip.addRoundedRect(cover, 4, 4);
        p->setClipPath(clip);
        p->fillRect(cover, QColor("#1a1a1a"));
        const QPixmap pixmap = index.data(CoverPixmapRole).value<QPixmap>();
        if (!pixmap.isNull()) {
            p->drawPixmap(cover, pixmap);
        } else {
            static const QPixmap placeholder =
                QIcon(QStringLiteral(":/res/icons/view-media-album-cover.svg")).pixmap(44, 44);
            p->setOpacity(0.45);
            p->drawPixmap(cover.center() - QPoint(22, 22), placeholder);
        }
        p->restore();

        const int quality = index.data(QualityRole).toInt();
        if (quality != static_cast<int>(AlbumInfo::Quality::Unknown)) {
            const bool hires = quality == static_cast<int>(AlbumInfo::Quality::HiRes);
            const QString badgeText = hires ? QStringLiteral("Hi-Res") : QStringLiteral("CD");
            QFont badgeFont = option.font;
            badgeFont.setPointSizeF(qMax(7.0, option.font.pointSizeF() * 0.72));
            badgeFont.setBold(true);
            const QFontMetrics badgeMetrics(badgeFont);
            const int badgeWidth = badgeMetrics.horizontalAdvance(badgeText) + 10;
            const int badgeHeight = badgeMetrics.height() + 4;
            const QRect badge(cover.right() - 6 - badgeWidth + 1, cover.top() + 6,
                              badgeWidth, badgeHeight);
            p->setFont(badgeFont);
            if (hires) {
                p->setPen(Qt::NoPen);
                p->setBrush(QColor("#FFB232"));
                p->drawRoundedRect(badge, 3, 3);
                p->setPen(QColor("#101010"));
            } else {
                p->setPen(QPen(QColor("#6a6a6a"), 1));
                p->setBrush(QColor(20, 20, 20, 210));
                p->drawRoundedRect(badge.adjusted(0, 0, -1, -1), 3, 3);
                p->setPen(QColor("#d0d0d0"));
            }
            p->drawText(badge, Qt::AlignCenter, badgeText);
        }

        if (index.data(ExplicitRole).toBool()) {
            const QString badgeText =
                QCoreApplication::translate("AlbumGridView", "Explicit");
            QFont badgeFont = option.font;
            badgeFont.setPointSizeF(qMax(7.0, option.font.pointSizeF() * 0.72));
            badgeFont.setBold(true);
            const QFontMetrics badgeMetrics(badgeFont);
            const int badgeWidth = badgeMetrics.horizontalAdvance(badgeText) + 10;
            const int badgeHeight = badgeMetrics.height() + 4;
            const QRect badge(cover.left() + 6, cover.top() + 6,
                              badgeWidth, badgeHeight);
            p->setFont(badgeFont);
            p->setPen(QPen(QColor("#bdbdbd"), 1));
            p->setBrush(QColor(20, 20, 20, 220));
            p->drawRoundedRect(badge.adjusted(0, 0, -1, -1), 3, 3);
            p->setPen(QColor("#f0f0f0"));
            p->drawText(badge, Qt::AlignCenter, badgeText);
        }

        const QString title = index.data(Qt::DisplayRole).toString();
        const QString subtitle = index.data(SubtitleRole).toString();

        QFont titleFont = option.font;
        titleFont.setWeight(QFont::DemiBold);
        p->setFont(titleFont);
        p->setPen(selected ? QColor("#FFD27A") : QColor("#f0f0f0"));
        const QRect titleRect(card.x() + 8, cover.bottom() + 9,
                              card.width() - 16, QFontMetrics(titleFont).height());
        const QString elidedTitle = QFontMetrics(titleFont).elidedText(
            title, Qt::ElideRight, titleRect.width());
        p->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, elidedTitle);

        if (!subtitle.isEmpty()) {
            QFont subFont = option.font;
            subFont.setPointSizeF(option.font.pointSizeF() * 0.86);
            p->setFont(subFont);
            p->setPen(QColor("#9a9a9a"));
            const QRect subRect(card.x() + 8, titleRect.bottom() + 1,
                                card.width() - 16, QFontMetrics(subFont).height());
            const QString elidedSub = QFontMetrics(subFont).elidedText(
                subtitle, Qt::ElideRight, subRect.width());
            p->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter, elidedSub);
        }

        p->restore();
    }
};

QString albumIdOf(const QJsonObject &album)
{
    QString id = album["id"].toString();
    if (id.isEmpty() && album["id"].isDouble())
        id = QString::number(static_cast<qint64>(album["id"].toDouble()));
    return id;
}
}

AlbumGridView::AlbumGridView(QWidget *parent)
    : QListWidget(parent)
{
    setObjectName(QStringLiteral("albumCardGrid"));
    setViewMode(QListView::IconMode);
    setFlow(QListView::LeftToRight);
    setWrapping(true);
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Static);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Keep the card area width stable while columns and scroll range change.
    // Otherwise scrollbar visibility can toggle card columns and feed back
    // into another height change while the window is being resized.
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setFrameShape(QFrame::NoFrame);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setStyleSheet(QStringLiteral(
        "QListWidget#albumCardGrid { background: transparent; border: none; outline: none; }"
        "QListWidget#albumCardGrid:focus { border: none; }"));
    setItemDelegate(new AlbumCardDelegate(this));
    setContextMenuPolicy(Qt::CustomContextMenu);

    m_layoutTimer = new QTimer(this);
    m_layoutTimer->setSingleShot(true);
    m_layoutTimer->setInterval(0);
    connect(m_layoutTimer, &QTimer::timeout, this, [this] {
        updateGridForCurrentWidth();
    });
    m_coverResizeTimer = new QTimer(this);
    m_coverResizeTimer->setSingleShot(true);
    m_coverResizeTimer->setInterval(80);
    connect(m_coverResizeTimer, &QTimer::timeout, this, &AlbumGridView::finishResize);

    m_coverScanTimer = new QTimer(this);
    m_coverScanTimer->setSingleShot(true);
    m_coverScanTimer->setInterval(0);
    connect(m_coverScanTimer, &QTimer::timeout, this, [this] {
        updateVisibleCovers(false);
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { scheduleVisibleCoverUpdate(); });
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int, int) { scheduleVisibleCoverUpdate(); });

    connect(this, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        if (item)
            activateAlbum(item->data(AlbumIdRole).toString());
    });
    connect(this, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (item)
            activateAlbum(item->data(AlbumIdRole).toString());
    });
    connect(this, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QListWidgetItem *item = itemAt(pos);
        if (!item)
            return;
        setCurrentItem(item);
        const QString id = item->data(AlbumIdRole).toString();
        if (!id.isEmpty())
            emit albumContextMenuRequested(id, viewport()->mapToGlobal(pos));
    });

    connect(&ArtworkCache::instance(), &ArtworkCache::loaded, this,
            [this](const QString &url, const QPixmap &pixmap) {
        m_pendingCovers.remove(url);
        m_failedCovers.remove(url);
        if (m_coverItems.contains(url))
            applyCoverToGrid(url, pixmap);
    });
    connect(&ArtworkCache::instance(), &ArtworkCache::failed, this,
            [this](const QString &url) {
        if (m_pendingCovers.remove(url))
            m_failedCovers.insert(url, QDateTime::currentMSecsSinceEpoch() + 5000);
    });
}

QSize AlbumGridView::cardSize() const
{
    if (gridSize().isValid())
        return gridSize();
    return QSize(kPreferredCardWidth, kPreferredCardWidth + kCardHeightExtra);
}

void AlbumGridView::setAlbums(const QJsonArray &albums)
{
    m_resizeAnchorActive = false;
    m_anchorId.clear();
    m_anchorOffset = 0;
    clear();
    m_coverItems.clear();
    updateGridForCurrentWidth();
    for (const QJsonValue &value : albums)
        addAlbumItem(value.toObject());
    updateGridForCurrentWidth();
    scheduleVisibleCoverUpdate();
    viewport()->update();
}

void AlbumGridView::appendAlbums(const QJsonArray &albums)
{
    if (albums.isEmpty())
        return;
    for (const QJsonValue &value : albums)
        addAlbumItem(value.toObject());
    updateGridForCurrentWidth();
    scheduleVisibleCoverUpdate();
    viewport()->update();
}

void AlbumGridView::removeAlbum(const QString &albumId)
{
    for (int i = count() - 1; i >= 0; --i) {
        QListWidgetItem *it = item(i);
        if (!it || it->data(AlbumIdRole).toString() != albumId)
            continue;
        const QString url = it->data(CoverUrlRole).toString();
        auto mapIt = m_coverItems.find(url);
        if (mapIt != m_coverItems.end()) {
            mapIt->removeAll(it);
            if (mapIt->isEmpty())
                m_coverItems.erase(mapIt);
        }
        delete takeItem(i);
    }
    updateGridForCurrentWidth();
    scheduleVisibleCoverUpdate();
    viewport()->update();
}

void AlbumGridView::addAlbumItem(const QJsonObject &album)
{
    const QString id = albumIdOf(album);
    if (id.isEmpty())
        return;

    const QString title = AlbumInfo::title(album);
    const QString artist = AlbumInfo::artistName(album);
    const QString year = AlbumInfo::year(album);
    QString subtitle = artist;
    if (!year.isEmpty())
        subtitle = artist.isEmpty() ? year
                                    : tr("%1 · %2").arg(artist, year);
    const AlbumInfo::Quality quality = AlbumInfo::quality(album);
    const bool explicitAlbum = AlbumInfo::isExplicit(album);
    const QString coverUrl = AlbumInfo::coverUrl(album);

    QString qualityText;
    if (quality == AlbumInfo::Quality::HiRes)
        qualityText = tr("Hi-Res");
    else if (quality == AlbumInfo::Quality::Cd)
        qualityText = tr("CD quality");

    auto *item = new QListWidgetItem(title, this);
    item->setData(AlbumIdRole, id);
    item->setData(AlbumJsonRole, album);
    item->setData(SubtitleRole, subtitle);
    item->setData(QualityRole, static_cast<int>(quality));
    item->setData(ExplicitRole, explicitAlbum);
    item->setData(CoverUrlRole, coverUrl);
    item->setSizeHint(cardSize());

    QStringList tooltip;
    tooltip << AlbumInfo::displayTitle(album);
    if (!artist.isEmpty())
        tooltip << artist;
    if (!year.isEmpty())
        tooltip << year;
    if (!qualityText.isEmpty())
        tooltip << qualityText;
    if (explicitAlbum)
        tooltip << tr("Explicit");
    for (const QJsonValue &value : AlbumInfo::awards(album)) {
        const QString award = AlbumInfo::awardDisplay(value.toObject());
        if (!award.isEmpty())
            tooltip << tr("Award: %1").arg(award);
    }
    item->setToolTip(tooltip.join(QStringLiteral("\n")));

    if (!coverUrl.isEmpty())
        m_coverItems[coverUrl].append(item);
}

void AlbumGridView::updateGridForCurrentWidth()
{
    if (m_inLayout) {
        m_layoutTimer->start();
        return;
    }
    m_layoutTimer->stop();
    const int width = viewport()->width();
    if (width <= 0)
        return;
    m_inLayout = true;
    const int columns = qMax(1, qRound(static_cast<double>(width) / kPreferredCardWidth));
    m_gridColumns = columns;
    const int cellWidth = qMax(1, qMin(width / columns, kMaxCardWidth));
    const int cover = qMax(1, cellWidth - kCardSidePadding * 2);
    const int cellHeight = cover + kCardHeightExtra;
    const QSize size(cellWidth, cellHeight);
    const bool sizeChanged = gridSize() != size;
    const bool coverChanged = cover != m_coverSize;

    m_coverSize = cover;
    if (sizeChanged) {
        setGridSize(size);
        for (int i = 0; i < count(); ++i) {
            if (QListWidgetItem *it = item(i))
                it->setSizeHint(size);
        }
    }
    doItemsLayout();
    if (sizeChanged && m_resizeAnchorActive && count() > 0) {
        QListWidgetItem *anchor = nullptr;
        for (int i = 0; i < count(); ++i) {
            QListWidgetItem *it = item(i);
            if (it && it->data(AlbumIdRole).toString() == m_anchorId) {
                anchor = it;
                break;
            }
        }
        if (anchor) {
            scrollToItem(anchor, QAbstractItemView::PositionAtTop);
            if (verticalScrollMode() == QAbstractItemView::ScrollPerPixel) {
                QScrollBar *bar = verticalScrollBar();
                if (bar)
                    bar->setValue(qBound(bar->minimum(),
                                         bar->value() - m_anchorOffset,
                                         bar->maximum()));
            }
        }
    } else if (!sizeChanged && m_resizeAnchorActive) {
        m_resizeAnchorActive = false;
        m_anchorId.clear();
        m_anchorOffset = 0;
    }
    viewport()->update();
    m_inLayout = false;
    if (coverChanged && count() > 0 && m_coverResizeTimer)
        m_coverResizeTimer->start();
    scheduleVisibleCoverUpdate();
}

void AlbumGridView::scheduleVisibleCoverUpdate()
{
    if (m_coverScanTimer)
        m_coverScanTimer->start();
}

void AlbumGridView::updateVisibleCovers(bool forceRescale)
{
    if (!isVisible() || count() <= 0
        || viewport()->width() <= 0 || viewport()->height() <= 0)
        return;

    const int columns = qMax(1, m_gridColumns);
    const QSize cell = gridSize().isValid() ? gridSize() : cardSize();
    const int rowsPerScreen = qMax(
        1, (viewport()->height() + qMax(1, cell.height()) - 1) / qMax(1, cell.height()));
    const QModelIndex top = indexAt(QPoint(4, 4));
    const int firstIndex = top.isValid() ? top.row() : 0;
    const int firstRow = firstIndex / columns;
    const int startRow = qMax(0, firstRow - rowsPerScreen);
    const int lastRow = qMax(0, (count() - 1) / columns);
    // Visible rows plus roughly one screen ahead (and one behind for reverse scrolling).
    const int endRow = qMin(lastRow, firstRow + rowsPerScreen * 2);
    const int start = startRow * columns;
    const int end = qMin(count() - 1, (endRow + 1) * columns - 1);

    const qreal dpr = qMax<qreal>(1.0, devicePixelRatioF());
    const int targetSide = qMax(1, qRound(m_coverSize * dpr));
    const auto isCurrentSize = [targetSide, dpr](const QPixmap &pixmap) {
        return !pixmap.isNull()
            && pixmap.width() == targetSide
            && pixmap.height() == targetSide
            && qFuzzyCompare(pixmap.devicePixelRatio(), dpr);
    };
    const bool deferRescale = !forceRescale
        && m_coverResizeTimer && m_coverResizeTimer->isActive();
    bool changed = false;

    for (int i = start; i <= end; ++i) {
        QListWidgetItem *item = this->item(i);
        if (!item)
            continue;
        const QString url = item->data(CoverUrlRole).toString();
        if (url.isEmpty())
            continue;
        if (m_failedCovers.contains(url)) {
            if (m_failedCovers.value(url) > QDateTime::currentMSecsSinceEpoch())
                continue;
            m_failedCovers.remove(url);
        }

        const QPixmap existing = item->data(CoverPixmapRole).value<QPixmap>();
        const QPixmap source = ArtworkCache::instance().pixmap(url);
        if (!source.isNull()) {
            if (deferRescale || isCurrentSize(existing))
                continue;
            item->setData(CoverPixmapRole,
                          scaledCoverPixmap(source, m_coverSize, dpr));
            changed = true;
        } else if (!existing.isNull()) {
            // The source may have been evicted from the memory cache. Reuse the
            // cover already on the card rather than refetching it on scroll.
            if (deferRescale || isCurrentSize(existing))
                continue;
            item->setData(CoverPixmapRole,
                          scaledCoverPixmap(existing, m_coverSize, dpr));
            changed = true;
        } else if (!m_pendingCovers.contains(url)) {
            queueCoverFetch(url);
        }
    }

    if (changed)
        viewport()->update();
}

void AlbumGridView::queueCoverFetch(const QString &url)
{
    if (url.isEmpty() || m_pendingCovers.contains(url)
        || !ArtworkCache::instance().pixmap(url).isNull())
        return;
    if (m_failedCovers.contains(url)) {
        if (m_failedCovers.value(url) > QDateTime::currentMSecsSinceEpoch())
            return;
        m_failedCovers.remove(url);
    }
    m_pendingCovers.insert(url);
    ArtworkCache::instance().request(url);
}

void AlbumGridView::applyCoverToGrid(const QString &url, const QPixmap &pixmap)
{
    if (pixmap.isNull())
        return;
    const auto it = m_coverItems.constFind(url);
    if (it == m_coverItems.constEnd() || it->isEmpty())
        return;

    const QPixmap scaled = scaledCoverPixmap(
        pixmap, m_coverSize, devicePixelRatioF());
    for (QListWidgetItem *item : *it) {
        if (item)
            item->setData(CoverPixmapRole, scaled);
    }
    viewport()->update();
}

void AlbumGridView::refreshCoverPixmaps()
{
    updateVisibleCovers(true);
}

void AlbumGridView::finishResize()
{
    m_resizeAnchorActive = false;
    m_anchorId.clear();
    m_anchorOffset = 0;
    refreshCoverPixmaps();
}

void AlbumGridView::captureResizeAnchor()
{
    if (m_resizeAnchorActive || count() <= 0)
        return;
    QListWidgetItem *anchor = itemAt(QPoint(8, 8));
    if (!anchor)
        anchor = itemAt(QPoint(8, 0));
    if (!anchor)
        return;
    const QString id = anchor->data(AlbumIdRole).toString();
    if (id.isEmpty())
        return;
    m_anchorId = id;
    m_anchorOffset = visualItemRect(anchor).top();
    m_resizeAnchorActive = true;
}

void AlbumGridView::activateAlbum(const QString &albumId)
{
    if (albumId.isEmpty())
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (albumId == m_lastActivatedAlbumId && now - m_lastActivatedMs < 400)
        return;
    m_lastActivatedAlbumId = albumId;
    m_lastActivatedMs = now;
    emit albumActivated(albumId);
}

bool AlbumGridView::viewportEvent(QEvent *event)
{
    if (event->type() == QEvent::Resize && !m_inLayout)
        captureResizeAnchor();
    const bool result = QListWidget::viewportEvent(event);
    if (event->type() == QEvent::Resize && !m_inLayout)
        m_layoutTimer->start();
    return result;
}

void AlbumGridView::resizeEvent(QResizeEvent *event)
{
    if (!m_inLayout)
        captureResizeAnchor();
    QListWidget::resizeEvent(event);
    if (!m_inLayout)
        m_layoutTimer->start();
}

void AlbumGridView::showEvent(QShowEvent *event)
{
    QListWidget::showEvent(event);
    scheduleVisibleCoverUpdate();
}
