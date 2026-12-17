#include "artistview.hpp"
#include "../model/tracklistmodel.hpp"
#include "../util/album.hpp"
#include "../util/albumqueuehelper.hpp"
#include "../util/artworkcache.hpp"
#include "../util/clipboard.hpp"
#include "../util/style.hpp"

#include <QAction>
#include <functional>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QIcon>
#include <QJsonValue>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QStyleOptionViewItem>

namespace
{
constexpr int AlbumIdRole      = Qt::UserRole + 10;
constexpr int SubtitleRole     = Qt::UserRole + 11;
constexpr int CoverUrlRole     = Qt::UserRole + 12;
constexpr int CoverPixmapRole  = Qt::UserRole + 13;
constexpr int AlbumJsonRole    = Qt::UserRole + 14;
constexpr int QualityRole      = Qt::UserRole + 15;
constexpr int ExplicitRole     = Qt::UserRole + 16;

enum class AlbumQuality {
    Unknown = 0,
    Cd = 1,
    HiRes = 2,
};

constexpr int kPreferredCardWidth = 184;
constexpr int kMaxCardWidth       = 240;
constexpr int kCardHeightExtra    = 70;
constexpr int kCardSidePadding    = 11;
constexpr int kPortraitSize       = 128;


QString albumYear(const QJsonObject &album)
{
    QString date = album["release_date_original"].toString();
    if (date.isEmpty())
        date = album["dates"].toObject()["original"].toString();
    return date.left(4);
}

AlbumQuality albumQuality(const QJsonObject &album)
{
    const bool hiresFlag = album["hires_streamable"].toBool()
        || album["hires"].toBool()
        || album["rights"].toObject()["hires_streamable"].toBool();
    const QJsonObject audio = album["audio_info"].toObject();
    int bits = audio["maximum_bit_depth"].toInt();
    if (bits <= 0)
        bits = album["maximum_bit_depth"].toInt();
    double rate = audio["maximum_sampling_rate"].toDouble();
    if (rate <= 0.0)
        rate = album["maximum_sampling_rate"].toDouble();

    if (hiresFlag || bits > 16 || rate > 48.0)
        return AlbumQuality::HiRes;
    if (bits == 16 && rate > 0.0 && rate <= 48.0)
        return AlbumQuality::Cd;
    return AlbumQuality::Unknown;
}

QString albumCoverUrl(const QJsonObject &album)
{
    const QJsonObject image = album["image"].toObject();
    QString url = image["small"].toString();
    if (url.isEmpty())
        url = image["thumbnail"].toString();
    if (url.isEmpty())
        url = image["large"].toString();
    return url;
}

QPixmap squarePixmap(const QPixmap &source, int size)
{
    QPixmap out(size, size);
    out.fill(QColor("#1a1a1a"));
    if (source.isNull())
        return out;
    const QPixmap scaled = source.scaled(size, size, Qt::KeepAspectRatioByExpanding,
                                         Qt::SmoothTransformation);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawPixmap((size - scaled.width()) / 2, (size - scaled.height()) / 2, scaled);
    return out;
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

QPixmap roundedPixmap(const QPixmap &source, int size, qreal radius)
{
    QPixmap out(size, size);
    out.fill(Qt::transparent);
    if (source.isNull())
        return out;
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, size, size), radius, radius);
    p.setClipPath(clip);
    const QPixmap scaled = source.scaled(size, size, Qt::KeepAspectRatioByExpanding,
                                         Qt::SmoothTransformation);
    p.drawPixmap((size - scaled.width()) / 2, (size - scaled.height()) / 2, scaled);
    return out;
}

QPixmap artistPlaceholderPixmap(int size)
{
    QPixmap out(size, size);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRectF rect(1, 1, size - 2, size - 2);
    p.setPen(QPen(QColor("#2e2e2e"), 1));
    p.setBrush(QColor("#1a1a1a"));
    p.drawRoundedRect(rect, 14, 14);
    static const QPixmap icon =
        QIcon(QStringLiteral(":/res/icons/view-media-artist.svg")).pixmap(52, 52);
    p.setOpacity(0.4);
    p.drawPixmap((size - icon.width()) / 2, (size - icon.height()) / 2, icon);
    return out;
}
}

class ArtistAlbumGrid : public QListWidget
{
public:
    explicit ArtistAlbumGrid(QWidget *parent = nullptr)
        : QListWidget(parent)
        , m_layoutTimer(new QTimer(this))
    {
        m_layoutTimer->setSingleShot(true);
        m_layoutTimer->setInterval(0);
        connect(m_layoutTimer, &QTimer::timeout, this, [this] {
            applyGeometryUpdate();
        });
    }

    std::function<void()> onGeometryChanged;

    int coverSize() const { return m_coverSize; }

    void updateGridForCurrentWidth()
    {
        const int width = viewport()->width();
        if (width <= 0)
            return;
        const int columns = qMax(1, qRound(static_cast<double>(width) / kPreferredCardWidth));
        const int cellWidth = qMax(1, qMin(width / columns, kMaxCardWidth));
        const int cover = qMax(1, cellWidth - kCardSidePadding * 2);
        const int cellHeight = cover + kCardHeightExtra;
        const QSize size(cellWidth, cellHeight);
        m_coverSize = cover;
        if (gridSize() == size)
            return;
        setGridSize(size);
        for (int i = 0; i < count(); ++i) {
            if (QListWidgetItem *it = item(i))
                it->setSizeHint(size);
        }
        if (onGeometryChanged)
            onGeometryChanged();
    }

    void scheduleGeometryUpdate()
    {
        if (m_layoutTimer)
            m_layoutTimer->start();
    }

    void applyGeometryUpdate()
    {
        updateGridForCurrentWidth();
        refreshLayoutHeight();
    }

    void refreshLayoutHeight()
    {
        if (m_updatingHeight)
            return;
        m_updatingHeight = true;
        if (count() == 0) {
            if (height() != 0)
                setFixedHeight(0);
            m_updatingHeight = false;
            return;
        }
        doItemsLayout();
        int bottom = 0;
        for (int i = 0; i < count(); ++i) {
            if (QListWidgetItem *it = item(i))
                bottom = qMax(bottom, visualItemRect(it).bottom());
        }
        if (bottom <= 0) {
            const int cols = qMax(1, viewport()->width() / qMax(1, gridSize().width()));
            const int rows = (count() + cols - 1) / cols;
            bottom = rows * gridSize().height();
        }
        const int wanted = bottom + frameWidth() * 2 + 8;
        if (height() != wanted)
            setFixedHeight(wanted);
        m_updatingHeight = false;
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QListWidget::resizeEvent(event);
        if (!m_updatingHeight)
            scheduleGeometryUpdate();
    }

private:
    QTimer *m_layoutTimer = nullptr;
    bool m_updatingHeight = false;
    int m_coverSize = kPreferredCardWidth - kCardSidePadding * 2;
};

class AlbumCardDelegate : public QStyledItemDelegate
{
public:
    explicit AlbumCardDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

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
        if (quality != static_cast<int>(AlbumQuality::Unknown)) {
            const bool hires = quality == static_cast<int>(AlbumQuality::HiRes);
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
                QCoreApplication::translate("ArtistView", "Explicit");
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

// ---------------------------------------------------------------------------
// ArtistView
// ---------------------------------------------------------------------------

ArtistView::ArtistView(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    // --- Compact artist header ---
    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("artistHeader"));
    header->setStyleSheet(QStringLiteral(
        "QWidget#artistHeader { background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "  stop:0 #222222, stop:1 #181818); border-bottom: 1px solid #2c2c2c; }"
        "QLabel#artistName { color: #f5f5f5; }"
        "QLabel#artistBio { color: #b8b8b8; }"));
    header->setMinimumHeight(154);
    auto *hlay = new QHBoxLayout(header);
    hlay->setContentsMargins(14, 10, 14, 10);
    hlay->setSpacing(16);

    m_artLabel = new QLabel(header);
    m_artLabel->setFixedSize(kPortraitSize, kPortraitSize);
    m_artLabel->setAlignment(Qt::AlignCenter);
    m_artLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    m_artLabel->setPixmap(artistPlaceholderPixmap(kPortraitSize));
    hlay->addWidget(m_artLabel, 0, Qt::AlignVCenter);

    auto *info = new QWidget(header);
    auto *vlay = new QVBoxLayout(info);
    vlay->setContentsMargins(0, 0, 0, 0);
    vlay->setSpacing(5);

    m_nameLabel = new QLabel(info);
    m_nameLabel->setObjectName(QStringLiteral("artistName"));
    m_nameLabel->setWordWrap(true);
    m_nameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    QFont nameFont = m_nameLabel->font();
    nameFont.setPointSize(nameFont.pointSize() + 8);
    nameFont.setBold(true);
    m_nameLabel->setFont(nameFont);
    vlay->addWidget(m_nameLabel);

    auto *bioRow = new QHBoxLayout;
    bioRow->setContentsMargins(0, 0, 0, 0);
    bioRow->setSpacing(8);
    m_bioLabel = new QLabel(info);
    m_bioLabel->setObjectName(QStringLiteral("artistBio"));
    m_bioLabel->setWordWrap(true);
    m_bioLabel->setMaximumHeight(46);
    m_bioLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_bioLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_bioReadMore = new QPushButton(tr("Read more"), info);
    m_bioReadMore->setCursor(Qt::PointingHandCursor);
    m_bioReadMore->setStyleSheet(AppStyle::linkButtonStyle());
    m_bioReadMore->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    bioRow->addWidget(m_bioLabel, 1);
    bioRow->addWidget(m_bioReadMore, 0, Qt::AlignBottom);
    vlay->addLayout(bioRow);

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(8);
    btnRow->setContentsMargins(0, 5, 0, 0);

    m_playBtn = new QPushButton(tr("▶  Play top tracks"), info);
    m_playBtn->setStyleSheet(AppStyle::primaryButtonStyle());

    m_shuffleBtn = new QPushButton(tr("⇄  Shuffle"), info);
    m_shuffleBtn->setStyleSheet(AppStyle::outlineButtonStyle());
    m_shuffleMenu = new QMenu(m_shuffleBtn);
    m_shuffleTopAction = m_shuffleMenu->addAction(tr("Shuffle top tracks"));
    m_shuffleAllAction = m_shuffleMenu->addAction(tr("Shuffle all releases"));
    m_shuffleBtn->setMenu(m_shuffleMenu);

    m_favBtn = new QPushButton(tr("♡  Favourite"), info);
    m_favBtn->setStyleSheet(AppStyle::favoriteButtonStyle());

    btnRow->addWidget(m_playBtn);
    btnRow->addWidget(m_shuffleBtn);
    btnRow->addWidget(m_favBtn);
    btnRow->addStretch();
    vlay->addLayout(btnRow);
    vlay->addStretch(1);

    hlay->addWidget(info, 1);
    outerLayout->addWidget(header);

    m_albumQueueHelper = new AlbumQueueHelper(m_backend, m_queue, this);

    // --- Shared artwork cache for artist portrait and album covers ---
    connect(&ArtworkCache::instance(), &ArtworkCache::loaded, this,
            [this](const QString &url, const QPixmap &pixmap) {
        if (url == m_pendingPortraitUrl) {
            m_pendingPortraitUrl.clear();
            m_artLabel->setPixmap(roundedPixmap(pixmap, kPortraitSize, 14));
        }
        if (m_pendingCovers.remove(url)) {
            m_failedCovers.remove(url);
            applyCoverToGrid(url, pixmap);
        }
    });
    connect(&ArtworkCache::instance(), &ArtworkCache::failed, this,
            [this](const QString &url) {
        if (url == m_pendingPortraitUrl) {
            m_pendingPortraitUrl.clear();
            m_currentArtUrl.clear();
            requestNextPortrait();
            return;
        }
        if (m_pendingCovers.remove(url))
            m_failedCovers.insert(url);
    });

    // --- Scrollable content: top tracks + discography ---
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Keep the content width independent of whether the scrollbar is shown.
    // Otherwise a grid height change can toggle the scrollbar, change the
    // available width, switch card columns, and loop back to a new height.
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);

    auto *content = new QWidget(m_scroll);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(14, 8, 14, 16);
    contentLayout->setSpacing(10);

    // Popular tracks section
    m_topTracksSection = new QWidget(content);
    auto *ttLayout = new QVBoxLayout(m_topTracksSection);
    ttLayout->setContentsMargins(0, 0, 0, 0);
    ttLayout->setSpacing(2);

    m_topTracksToggle = new QPushButton(m_topTracksSection);
    m_topTracksToggle->setCheckable(true);
    m_topTracksToggle->setChecked(true);
    m_topTracksToggle->setFlat(true);
    m_topTracksToggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_topTracksToggle->setStyleSheet(AppStyle::sectionToggleStyle());
    ttLayout->addWidget(m_topTracksToggle);

    m_topTracks = new List::Tracks(backend, queue, m_topTracksSection);
    m_topTracks->setColumnHidden(TrackListModel::ColArtist, true);
    m_topTracks->setColumnHidden(TrackListModel::ColAlbum, true);
    m_topTracks->header()->setSectionResizeMode(TrackListModel::ColNumber, QHeaderView::Fixed);
    m_topTracks->header()->setSectionResizeMode(TrackListModel::ColTitle, QHeaderView::Stretch);
    m_topTracks->header()->setSectionResizeMode(TrackListModel::ColDuration, QHeaderView::Fixed);
    m_topTracks->header()->resizeSection(TrackListModel::ColNumber, 40);
    m_topTracks->header()->resizeSection(TrackListModel::ColDuration, 70);
    m_topTracks->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ttLayout->addWidget(m_topTracks);

    m_topTracksMoreBtn = new QPushButton(m_topTracksSection);
    m_topTracksMoreBtn->setStyleSheet(AppStyle::linkButtonStyle());
    m_topTracksMoreBtn->setCursor(Qt::PointingHandCursor);
    ttLayout->addWidget(m_topTracksMoreBtn, 0, Qt::AlignLeft);

    contentLayout->addWidget(m_topTracksSection);

    connect(m_topTracksToggle, &QPushButton::toggled, this, [this](bool checked) {
        updateTopTracksSection();
        if (checked)
            updateTopTracksLayout();
    });
    connect(m_topTracksMoreBtn, &QPushButton::clicked, this, [this] {
        m_topTracksExpanded = !m_topTracksExpanded;
        updateTopTracksLayout();
        updateTopTracksSection();
    });
    connect(m_topTracks, &List::Tracks::playTrackRequested, this, &ArtistView::playTrackRequested);
    connect(m_topTracks, &List::Tracks::albumRequested, this, &ArtistView::albumSelected);
    connect(m_topTracks, &List::Tracks::artistRequested, this, &ArtistView::artistRequested);
    connect(m_topTracks, &List::Tracks::favTrackRequested, this, &ArtistView::favTrackRequested);
    connect(m_topTracks, &List::Tracks::downloadTracksRequested, this, &ArtistView::downloadTracksRequested);
    connect(m_topTracks, &List::Tracks::addToPlaylistRequested, this, &ArtistView::addToPlaylistRequested);

    // Discography heading + filters
    auto *discographyLabel = new QLabel(tr("Discography"), content);
    QFont sectionFont = discographyLabel->font();
    sectionFont.setPointSize(sectionFont.pointSize() + 3);
    sectionFont.setBold(true);
    discographyLabel->setFont(sectionFont);
    discographyLabel->setStyleSheet(QStringLiteral("padding-top: 4px;"));
    contentLayout->addWidget(discographyLabel);

    auto *filterRow = new QHBoxLayout;
    filterRow->setSpacing(8);
    filterRow->setContentsMargins(0, 0, 0, 0);
    m_filterGroup = new QButtonGroup(this);
    m_filterGroup->setExclusive(true);
    for (const QString &type : releaseTypes()) {
        auto *btn = new QPushButton(releaseTypeLabel(type), content);
        btn->setCheckable(true);
        btn->setStyleSheet(AppStyle::filterButtonStyle());
        btn->setCursor(Qt::PointingHandCursor);
        m_filterGroup->addButton(btn);
        m_filterButtons.insert(type, btn);
        filterRow->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, type] {
            m_userSelectedFilter = true;
            setCurrentFilter(type, true);
        });
    }
    filterRow->addStretch(1);
    contentLayout->addLayout(filterRow);
    if (QPushButton *albumBtn = m_filterButtons.value(QStringLiteral("album")))
        albumBtn->setChecked(true);

    auto *statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(0, 0, 0, 0);
    statusRow->setSpacing(8);
    m_releaseStatus = new QLabel(content);
    m_releaseStatus->setWordWrap(true);
    m_releaseStatus->setStyleSheet(QStringLiteral("color: #aaa;"));
    m_releaseRetryBtn = new QPushButton(tr("Retry"), content);
    m_releaseRetryBtn->setStyleSheet(AppStyle::outlineButtonStyle());
    m_loadMoreBtn = new QPushButton(tr("Load more"), content);
    m_loadMoreBtn->setStyleSheet(AppStyle::linkButtonStyle());
    m_loadMoreBtn->setCursor(Qt::PointingHandCursor);
    statusRow->addWidget(m_releaseStatus, 1);
    statusRow->addWidget(m_releaseRetryBtn);
    statusRow->addWidget(m_loadMoreBtn);
    contentLayout->addLayout(statusRow);

    m_albumGrid = new ArtistAlbumGrid(content);
    m_albumGrid->setObjectName(QStringLiteral("artistAlbumGrid"));
    m_albumGrid->setViewMode(QListView::IconMode);
    m_albumGrid->setFlow(QListView::LeftToRight);
    m_albumGrid->setWrapping(true);
    m_albumGrid->setResizeMode(QListView::Adjust);
    m_albumGrid->setMovement(QListView::Static);
    m_albumGrid->setUniformItemSizes(true);
    m_albumGrid->setSelectionMode(QAbstractItemView::SingleSelection);
    m_albumGrid->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_albumGrid->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_albumGrid->setFrameShape(QFrame::NoFrame);
    m_albumGrid->setMouseTracking(true);
    m_albumGrid->setFocusPolicy(Qt::StrongFocus);
    m_albumGrid->setStyleSheet(QStringLiteral(
        "QListWidget#artistAlbumGrid { background: transparent; border: none; outline: none; }"
        "QListWidget#artistAlbumGrid:focus { border: none; }"));
    m_albumGrid->setItemDelegate(new AlbumCardDelegate(m_albumGrid));
    m_albumGrid->setContextMenuPolicy(Qt::CustomContextMenu);
    m_coverResizeTimer = new QTimer(this);
    m_coverResizeTimer->setSingleShot(true);
    m_coverResizeTimer->setInterval(80);
    connect(m_coverResizeTimer, &QTimer::timeout, this, &ArtistView::refreshCoverPixmaps);
    m_albumGrid->onGeometryChanged = [this] {
        if (m_coverResizeTimer)
            m_coverResizeTimer->start();
        scheduleVisibleCovers();
    };
    contentLayout->addWidget(m_albumGrid);
    contentLayout->addStretch(1);

    connect(m_albumGrid, &QListWidget::itemActivated, this,
            &ArtistView::activateAlbumItem);
    connect(m_albumGrid, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *item) { activateAlbumItem(item); });
    connect(m_albumGrid, &QListWidget::customContextMenuRequested,
            this, &ArtistView::onAlbumContextMenu);
    connect(m_albumGrid, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem *current, QListWidgetItem *) {
        if (!current || !m_scroll || !m_scroll->verticalScrollBar())
            return;
        const QRect rect = m_albumGrid->visualItemRect(current);
        const QPoint top = m_albumGrid->viewport()->mapTo(
            m_scroll->widget(), rect.topLeft());
        QScrollBar *bar = m_scroll->verticalScrollBar();
        const int viewHeight = m_scroll->viewport()->height();
        if (top.y() < bar->value() + 6)
            bar->setValue(qMax(bar->minimum(), top.y() - 6));
        else if (top.y() + rect.height() > bar->value() + viewHeight - 6)
            bar->setValue(qMin(bar->maximum(),
                               top.y() + rect.height() - viewHeight + 6));
    });

    connect(m_releaseRetryBtn, &QPushButton::clicked, this, [this] {
        const ArtistReleaseState state = m_releases.value(m_currentFilter);
        requestReleasePage(m_currentFilter, state.nextOffset);
    });
    connect(m_loadMoreBtn, &QPushButton::clicked, this, [this] {
        const ArtistReleaseState state = m_releases.value(m_currentFilter);
        requestReleasePage(m_currentFilter, state.nextOffset);
    });

    m_scroll->setWidget(content);
    outerLayout->addWidget(m_scroll, 1);
    m_coverViewportTimer = new QTimer(this);
    m_coverViewportTimer->setSingleShot(true);
    m_coverViewportTimer->setInterval(30);
    connect(m_coverViewportTimer, &QTimer::timeout, this, &ArtistView::refreshVisibleCovers);
    if (auto *bar = m_scroll->verticalScrollBar()) {
        connect(bar, &QScrollBar::valueChanged, this,
                [this] { scheduleVisibleCovers(); });
    }

    // Header actions
    connect(m_playBtn, &QPushButton::clicked, this, [this] {
        if (!m_topTracksData.isEmpty())
            m_topTracks->playAll(false);
    });
    connect(m_shuffleTopAction, &QAction::triggered, this, [this] {
        if (!m_topTracksData.isEmpty())
            m_topTracks->playAll(true);
    });
    connect(m_shuffleAllAction, &QAction::triggered, this, [this] {
        if (m_deepShuffleRequestId != 0)
            return;
        const QStringList ids = allAlbumIds();
        if (ids.isEmpty())
            return;
        m_deepShuffleRequestId = m_backend->getAlbumsTracks(ids);
        updateShuffleAvailability();
    });
    connect(m_bioReadMore, &QPushButton::clicked, this, &ArtistView::showBioDialog);

    connect(m_favBtn, &QPushButton::clicked, this, [this] {
        if (m_artistId <= 0)
            return;
        m_isFaved = !m_isFaved;
        if (m_isFaved) {
            m_backend->addFavArtist(m_artistId);
            m_favArtistIds.insert(m_artistId);
        } else {
            m_backend->removeFavArtist(m_artistId);
            m_favArtistIds.remove(m_artistId);
        }
        setFaved(m_isFaved);
        emit artistFavoriteChanged(m_artistId, m_isFaved);
    });

    m_releases.clear();
    for (const QString &type : releaseTypes()) {
        ArtistReleaseState state;
        state.loading = true;
        m_releases.insert(type, state);
    }
    updateDiscographyUi();
    updateShuffleAvailability();
}

QStringList ArtistView::releaseTypes()
{
    return {
        QStringLiteral("album"),
        QStringLiteral("epSingle"),
        QStringLiteral("live"),
        QStringLiteral("compilation"),
    };
}

QString ArtistView::releaseTypeLabel(const QString &type)
{
    if (type == QStringLiteral("album"))
        return tr("Albums");
    if (type == QStringLiteral("epSingle"))
        return tr("Singles & EPs");
    if (type == QStringLiteral("live"))
        return tr("Live");
    if (type == QStringLiteral("compilation"))
        return tr("Compilations");
    return type;
}

void ArtistView::setArtist(const QJsonObject &artist)
{
    m_artistId = static_cast<qint64>(artist["id"].toDouble());
    setFaved(m_favArtistIds.contains(m_artistId));

    const QJsonValue nameVal = artist["name"];
    const QString name = nameVal.isObject()
        ? nameVal.toObject()["display"].toString()
        : nameVal.toString();
    m_nameLabel->setText(name.isEmpty() ? tr("Unknown Artist") : name);

    // Biography: convert HTML to plain text, show a compact summary + dialog.
    const QJsonObject bioObj = artist["biography"].toObject();
    QString bioHtml = bioObj["content"].toString();
    if (bioHtml.isEmpty())
        bioHtml = bioObj["summary"].toString();
    QString plainBio;
    if (!bioHtml.isEmpty()) {
        QTextDocument doc;
        doc.setHtml(bioHtml);
        plainBio = doc.toPlainText().simplified();
    }
    m_bioFullText = plainBio;
    const int kBioPreviewLimit = 180;
    const bool longBio = plainBio.size() > kBioPreviewLimit;
    QString preview = plainBio;
    if (longBio)
        preview = plainBio.left(kBioPreviewLimit - 1).trimmed() + QStringLiteral("…");
    m_bioLabel->setText(preview);
    m_bioLabel->setVisible(!preview.isEmpty());
    m_bioReadMore->setVisible(longBio);

    // Artist portrait: build candidates from all common Qobuz shapes and try
    // larger sizes before falling back to a placeholder.
    m_currentArtUrl.clear();
    m_pendingPortraitUrl.clear();
    m_portraitCandidates = portraitCandidates(artist);
    m_artLabel->setPixmap(artistPlaceholderPixmap(kPortraitSize));
    requestNextPortrait();

    // Popular tracks (load all; display first five unless expanded).
    m_topTracksData = artist["top_tracks"].toArray();
    m_topTracksExpanded = false;
    m_topTracks->loadTracks(m_topTracksData);
    m_topTracksToggle->setChecked(true);
    updateTopTracksLayout();
    updateTopTracksSection();

    // Reset discography. MainWindow immediately requests the initial pages.
    m_deepShuffleRequestId = 0;
    m_userSelectedFilter = false;
    m_currentFilter = QStringLiteral("album");
    m_pendingScrollRestore = -1;
    m_releases.clear();
    for (const QString &type : releaseTypes()) {
        ArtistReleaseState state;
        state.loading = true;
        m_releases.insert(type, state);
    }
    if (QPushButton *albumBtn = m_filterButtons.value(QStringLiteral("album")))
        albumBtn->setChecked(true);
    rebuildAlbumGrid();
    updateFilterButtons();
    updateDiscographyUi();
    updateShuffleAvailability();
}

void ArtistView::setReleases(const QString &releaseType, const QJsonArray &items,
                             bool hasMore, int offset, qint64 artistId)
{
    if (artistId > 0 && artistId != m_artistId)
        return;
    if (!m_releases.contains(releaseType))
        return;

    ArtistReleaseState &state = m_releases[releaseType];
    if (offset <= 0)
        state.items = items;
    else if (!items.isEmpty()) {
        for (const QJsonValue &item : items)
            state.items.append(item);
    }
    state.nextOffset = qMax(0, offset) + items.size();
    state.hasMore = hasMore && !items.isEmpty();
    state.loaded = true;
    state.loading = false;
    state.failed = false;
    state.error.clear();

    updateFilterButtons();
    if (releaseType == m_currentFilter)
        rebuildAlbumGrid();
    updateDiscographyUi();
    updateShuffleAvailability();
    maybeSelectInitialFilter();
}

void ArtistView::setReleasesFailed(const QString &releaseType, qint64 artistId,
                                   int offset, const QString &error)
{
    Q_UNUSED(offset);
    if (artistId > 0 && artistId != m_artistId)
        return;
    if (!m_releases.contains(releaseType))
        return;

    ArtistReleaseState &state = m_releases[releaseType];
    state.loading = false;
    state.failed = true;
    state.error = error;
    state.loaded = true;
    updateFilterButtons();
    if (releaseType == m_currentFilter)
        rebuildAlbumGrid();
    updateDiscographyUi();
    maybeSelectInitialFilter();
}

void ArtistView::updateTopTracksLayout()
{
    m_topTracks->clearSelection();
    const int total = m_topTracks->model() ? m_topTracks->model()->rowCount() : 0;
    const int visible = m_topTracksExpanded ? total : qMin(total, 5);
    for (int row = 0; row < total; ++row)
        m_topTracks->setRowHidden(row, QModelIndex(), row >= visible);

    if (total <= 0) {
        m_topTracks->setFixedHeight(0);
        return;
    }
    int rowHeight = m_topTracks->sizeHintForRow(0);
    if (rowHeight <= 0)
        rowHeight = m_topTracks->fontMetrics().height() + 8;
    const int headerHeight = m_topTracks->header()->sizeHint().height();
    const int height = headerHeight + qMax(1, visible) * rowHeight
        + m_topTracks->frameWidth() * 2 + 2;
    m_topTracks->setFixedHeight(height);
}

void ArtistView::updateTopTracksSection()
{
    const int total = m_topTracksData.size();
    m_topTracksSection->setVisible(total > 0);
    const bool listVisible = m_topTracksToggle->isChecked() && total > 0;
    const QString arrow = m_topTracksToggle->isChecked()
        ? QStringLiteral("▼ ") : QStringLiteral("▶ ");
    m_topTracksToggle->setText(total > 0
        ? tr("%1Popular Tracks  (%2)").arg(arrow).arg(total)
        : arrow + tr("Popular Tracks"));
    m_topTracks->setVisible(listVisible);
    m_topTracksMoreBtn->setVisible(listVisible && total > 5);
    m_topTracksMoreBtn->setText(m_topTracksExpanded
        ? tr("Show fewer")
        : tr("Show all %1 tracks").arg(total));
}

void ArtistView::updateFilterButtons()
{
    for (const QString &type : releaseTypes()) {
        QPushButton *btn = m_filterButtons.value(type);
        if (!btn)
            continue;
        const ArtistReleaseState state = m_releases.value(type);
        const int count = state.items.size();
        QString text = releaseTypeLabel(type);
        if (count > 0)
            text += QStringLiteral(" (%1)").arg(count);
        btn->setText(text);
        btn->setChecked(type == m_currentFilter);
    }
}

void ArtistView::setCurrentFilter(const QString &type, bool userInitiated)
{
    if (!m_filterButtons.contains(type))
        return;
    if (userInitiated)
        m_userSelectedFilter = true;
    if (m_currentFilter != type) {
        m_currentFilter = type;
        rebuildAlbumGrid();
    }
    updateFilterButtons();
    updateReleaseStatus();
}

void ArtistView::rebuildAlbumGrid()
{
    if (!m_albumGrid)
        return;
    m_albumGrid->clear();
    m_coverItems.clear();
    m_albumGrid->updateGridForCurrentWidth();
    const QSize cellSize = m_albumGrid->gridSize().isValid()
        ? m_albumGrid->gridSize()
        : QSize(kPreferredCardWidth, kPreferredCardWidth + kCardHeightExtra);
    const ArtistReleaseState state = m_releases.value(m_currentFilter);
    for (const QJsonValue &value : state.items) {
        const QJsonObject album = value.toObject();
        const QString id = album["id"].toString();
        if (id.isEmpty())
            continue;
        const QString title = AlbumInfo::title(album);
        const QString year = albumYear(album);
        const AlbumQuality quality = albumQuality(album);
        const bool explicitAlbum = AlbumInfo::isExplicit(album);
        const QString coverUrl = albumCoverUrl(album);

        QString qualityText;
        if (quality == AlbumQuality::HiRes)
            qualityText = tr("Hi-Res");
        else if (quality == AlbumQuality::Cd)
            qualityText = tr("CD quality");

        auto *item = new QListWidgetItem(title, m_albumGrid);
        item->setData(AlbumIdRole, id);
        item->setData(AlbumJsonRole, album);
        item->setData(SubtitleRole, year);
        item->setData(QualityRole, static_cast<int>(quality));
        item->setData(ExplicitRole, explicitAlbum);
        item->setData(CoverUrlRole, coverUrl);
        item->setSizeHint(cellSize);
        QStringList tooltip;
        tooltip << AlbumInfo::displayTitle(album);
        if (!year.isEmpty())
            tooltip << year;
        if (!qualityText.isEmpty())
            tooltip << qualityText;
        if (explicitAlbum)
            tooltip << tr("Explicit");
        for (const QJsonValue &awardValue : AlbumInfo::awards(album)) {
            const QString award = AlbumInfo::awardDisplay(awardValue.toObject());
            if (!award.isEmpty())
                tooltip << tr("Award: %1").arg(award);
        }
        item->setToolTip(tooltip.join(QStringLiteral("\n")));
        if (!coverUrl.isEmpty())
            m_coverItems[coverUrl].append(item);
    }
    refreshCoverPixmaps();
    m_albumGrid->setVisible(!state.items.isEmpty());
    m_albumGrid->scheduleGeometryUpdate();
    scheduleVisibleCovers();
    if (m_pendingScrollRestore >= 0 && state.loaded)
        scheduleScrollRestore();
}

void ArtistView::updateReleaseStatus()
{
    const ArtistReleaseState state = m_releases.value(m_currentFilter);
    if ((state.loading && state.items.isEmpty()) || (!state.loaded && state.items.isEmpty())) {
        m_releaseStatus->setText(tr("Loading releases…"));
        m_releaseStatus->show();
        m_releaseRetryBtn->hide();
        m_loadMoreBtn->hide();
        return;
    }
    if (state.failed) {
        m_releaseStatus->setText(tr("Couldn't load releases: %1").arg(state.error));
        m_releaseStatus->show();
        m_releaseRetryBtn->show();
        m_releaseRetryBtn->setEnabled(!state.loading);
        m_loadMoreBtn->hide();
        return;
    }
    if (state.items.isEmpty()) {
        m_releaseStatus->setText(tr("No releases in this category."));
        m_releaseStatus->show();
        m_releaseRetryBtn->hide();
        m_loadMoreBtn->hide();
        return;
    }

    m_releaseStatus->hide();
    m_releaseRetryBtn->hide();
    m_loadMoreBtn->setVisible(state.hasMore || state.loading);
    m_loadMoreBtn->setEnabled(!state.loading);
    m_loadMoreBtn->setText(state.loading ? tr("Loading…") : tr("Load more"));
}

void ArtistView::updateDiscographyUi()
{
    updateFilterButtons();
    updateReleaseStatus();
}

void ArtistView::requestReleasePage(const QString &type, int offset)
{
    if (m_artistId <= 0 || !m_releases.contains(type))
        return;
    ArtistReleaseState &state = m_releases[type];
    if (state.loading)
        return;
    state.loading = true;
    state.failed = false;
    state.error.clear();
    updateFilterButtons();
    if (type == m_currentFilter)
        updateReleaseStatus();
    m_backend->getArtistReleases(m_artistId, type, 50, static_cast<quint32>(qMax(0, offset)));
}

void ArtistView::maybeSelectInitialFilter()
{
    if (m_userSelectedFilter)
        return;
    for (const QString &type : releaseTypes()) {
        if (m_releases.value(type).loading)
            return;
    }
    const ArtistReleaseState current = m_releases.value(m_currentFilter);
    if (current.failed || !current.items.isEmpty())
        return;
    for (const QString &type : releaseTypes()) {
        if (!m_releases.value(type).items.isEmpty()) {
            setCurrentFilter(type, false);
            return;
        }
    }
}

void ArtistView::updateShuffleAvailability()
{
    const bool pending = m_deepShuffleRequestId != 0;
    const bool hasTop = !m_topTracksData.isEmpty();
    const bool hasAlbums = !allAlbumIds().isEmpty();
    m_playBtn->setEnabled(hasTop);
    m_shuffleTopAction->setEnabled(!pending && hasTop);
    m_shuffleAllAction->setEnabled(!pending && hasAlbums);
    m_shuffleBtn->setEnabled(!pending && (hasTop || hasAlbums));
    m_shuffleBtn->setText(pending ? tr("Loading…") : tr("⇄  Shuffle"));
}

void ArtistView::scheduleScrollRestore()
{
    if (m_pendingScrollRestore < 0)
        return;
    const int value = m_pendingScrollRestore;
    QTimer::singleShot(0, this, [this, value] {
        if (m_pendingScrollRestore < 0)
            return;
        if (m_scroll && m_scroll->verticalScrollBar())
            m_scroll->verticalScrollBar()->setValue(value);
        if (m_releases.value(m_currentFilter).loaded)
            m_pendingScrollRestore = -1;
    });
}

void ArtistView::queueCoverFetch(const QString &url)
{
    if (url.isEmpty() || m_pendingCovers.contains(url)
        || m_failedCovers.contains(url)
        || !ArtworkCache::instance().pixmap(url).isNull())
        return;
    m_pendingCovers.insert(url);
    ArtworkCache::instance().request(url);
}

QStringList ArtistView::portraitCandidates(const QJsonObject &artist) const
{
    QStringList urls;
    auto add = [&urls](const QString &raw) {
        const QString url = raw.trimmed();
        if (!url.isEmpty() && !urls.contains(url))
            urls.append(url);
    };
    auto addImageObject = [&add](const QJsonObject &img) {
        for (const char *key : {"mega", "extralarge", "large", "medium", "small", "thumbnail"})
            add(img.value(QLatin1String(key)).toString());
    };
    auto addPortrait = [&add, &addImageObject](const QJsonValue &value) {
        if (value.isString()) {
            add(value.toString());
            return;
        }
        if (!value.isObject())
            return;
        const QJsonObject portrait = value.toObject();
        addImageObject(portrait);
        if (portrait["image"].isObject())
            addImageObject(portrait["image"].toObject());
        if (portrait["image"].isString())
            add(portrait["image"].toString());

        const QString hash = portrait["hash"].toString().trimmed();
        if (hash.isEmpty())
            return;
        if (hash.startsWith(QStringLiteral("http://"))
            || hash.startsWith(QStringLiteral("https://"))) {
            add(hash);
            return;
        }
        QString format = portrait["format"].toString().trimmed();
        if (format.startsWith(QLatin1Char('.')))
            format.remove(0, 1);
        if (format.isEmpty())
            format = QStringLiteral("jpg");
        for (const char *size : {"large", "medium", "small"}) {
            add(QStringLiteral("https://static.qobuz.com/images/artists/covers/%1/%2.%3")
                    .arg(QLatin1String(size), hash, format));
        }
    };

    const QJsonObject images = artist["images"].toObject();
    addImageObject(artist["image"].toObject());
    if (artist["image"].isString())
        add(artist["image"].toString());
    add(artist["picture"].toString());
    addImageObject(images);
    addPortrait(images["portrait"]);
    addPortrait(artist["portrait"]);
    return urls;
}

void ArtistView::requestNextPortrait()
{
    while (!m_portraitCandidates.isEmpty()) {
        const QString url = m_portraitCandidates.takeFirst();
        if (url.isEmpty())
            continue;
        const QPixmap cached = ArtworkCache::instance().pixmap(url);
        if (!cached.isNull()) {
            m_currentArtUrl = url;
            m_pendingPortraitUrl.clear();
            m_artLabel->setPixmap(roundedPixmap(cached, kPortraitSize, 14));
            return;
        }
        m_currentArtUrl = url;
        m_pendingPortraitUrl = url;
        ArtworkCache::instance().request(url);
        return;
    }
    m_currentArtUrl.clear();
    m_pendingPortraitUrl.clear();
    m_artLabel->setPixmap(artistPlaceholderPixmap(kPortraitSize));
}

void ArtistView::onAlbumContextMenu(const QPoint &pos)
{
    QListWidgetItem *item = m_albumGrid->itemAt(pos);
    if (!item)
        return;
    m_albumGrid->setCurrentItem(item);
    const QString albumId = item->data(AlbumIdRole).toString();
    if (albumId.isEmpty())
        return;
    const QJsonObject album = item->data(AlbumJsonRole).toJsonObject();
    QString title = AlbumInfo::displayTitle(album);
    if (title.isEmpty())
        title = item->text();
    const bool isFav = m_favAlbumIds.contains(albumId);

    QMenu menu(this);
    auto *openAlbum = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/view-media-album-cover.svg")),
        tr("Open album: %1").arg(QString(title).replace(QLatin1Char('&'), QStringLiteral("&&"))));
    connect(openAlbum, &QAction::triggered, this, [this, albumId] {
        emit albumSelected(albumId);
    });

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

    menu.exec(m_albumGrid->viewport()->mapToGlobal(pos));
}

void ArtistView::applyCoverToGrid(const QString &url, const QPixmap &pixmap)
{
    if (!m_albumGrid || pixmap.isNull())
        return;
    const auto it = m_coverItems.constFind(url);
    if (it == m_coverItems.constEnd())
        return;
    const QPixmap scaled = scaledCoverPixmap(
        pixmap, m_albumGrid->coverSize(), m_albumGrid->devicePixelRatioF());
    for (QListWidgetItem *item : *it) {
        if (item)
            item->setData(CoverPixmapRole, scaled);
    }
    m_albumGrid->viewport()->update();
}

void ArtistView::scheduleVisibleCovers()
{
    if (m_coverViewportTimer)
        m_coverViewportTimer->start();
}

void ArtistView::refreshVisibleCovers()
{
    if (!m_albumGrid || !m_albumGrid->isVisible() || !isVisible()
        || !m_scroll || !m_scroll->viewport())
        return;
    QRect visible = m_scroll->viewport()->rect().adjusted(0, -160, 0, 160);
    for (int i = 0; i < m_albumGrid->count(); ++i) {
        QListWidgetItem *item = m_albumGrid->item(i);
        if (!item)
            continue;
        const QRect itemRect = m_albumGrid->visualItemRect(item);
        const QPoint mappedTopLeft = m_albumGrid->viewport()->mapTo(
            m_scroll->viewport(), itemRect.topLeft());
        if (!visible.intersects(QRect(mappedTopLeft, itemRect.size())))
            continue;
        const QString coverUrl = item->data(CoverUrlRole).toString();
        if (coverUrl.isEmpty() || !item->data(CoverPixmapRole).value<QPixmap>().isNull()
            || m_pendingCovers.contains(coverUrl) || m_failedCovers.contains(coverUrl))
            continue;
        if (!ArtworkCache::instance().pixmap(coverUrl).isNull()) {
            applyCoverToGrid(coverUrl, ArtworkCache::instance().pixmap(coverUrl));
            continue;
        }
        queueCoverFetch(coverUrl);
    }
}

void ArtistView::refreshCoverPixmaps()
{
    if (!m_albumGrid)
        return;
    const int coverSize = m_albumGrid->coverSize();
    const qreal dpr = m_albumGrid->devicePixelRatioF();
    for (int i = 0; i < m_albumGrid->count(); ++i) {
        QListWidgetItem *item = m_albumGrid->item(i);
        if (!item)
            continue;
        const QString url = item->data(CoverUrlRole).toString();
        if (url.isEmpty())
            continue;
        const QPixmap source = ArtworkCache::instance().pixmap(url);
        if (!source.isNull())
            item->setData(CoverPixmapRole, scaledCoverPixmap(source, coverSize, dpr));
    }
    m_albumGrid->viewport()->update();
}

void ArtistView::activateAlbumItem(QListWidgetItem *item)
{
    if (!item)
        return;
    const QString id = item->data(AlbumIdRole).toString();
    if (id.isEmpty())
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (id == m_lastActivatedAlbumId && now - m_lastActivatedMs < 400)
        return;
    m_lastActivatedAlbumId = id;
    m_lastActivatedMs = now;
    emit albumSelected(id);
}

void ArtistView::showBioDialog()
{
    QDialog dlg(this);
    dlg.setWindowTitle(m_nameLabel->text());
    dlg.resize(540, 420);
    auto *layout = new QVBoxLayout(&dlg);
    auto *browser = new QTextBrowser(&dlg);
    browser->setPlainText(m_bioFullText);
    layout->addWidget(browser);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);
    dlg.exec();
}

void ArtistView::setFavArtistIds(const QSet<qint64> &ids)
{
    m_favArtistIds = ids;
    if (m_artistId > 0)
        setFaved(ids.contains(m_artistId));
}

void ArtistView::setFavAlbumIds(const QSet<QString> &ids)
{
    m_favAlbumIds = ids;
}

void ArtistView::setFavTrackIds(const QSet<qint64> &ids)
{
    m_topTracks->setFavTrackIds(ids);
}

void ArtistView::addFavTrackId(qint64 id)
{
    m_topTracks->addFavTrackId(id);
}

void ArtistView::removeFavTrackId(qint64 id)
{
    m_topTracks->removeFavTrackId(id);
}

void ArtistView::setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists)
{
    m_topTracks->setUserPlaylists(playlists);
}

void ArtistView::setPlayingTrackId(qint64 id)
{
    m_topTracks->setPlayingTrackId(id);
}

int ArtistView::verticalScrollPosition() const
{
    return (m_scroll && m_scroll->verticalScrollBar())
        ? m_scroll->verticalScrollBar()->value() : 0;
}

void ArtistView::restoreViewState(const QString &filter, int scrollPosition)
{
    if (m_filterButtons.contains(filter)) {
        m_currentFilter = filter;
        m_userSelectedFilter = true;
        updateFilterButtons();
        rebuildAlbumGrid();
        updateReleaseStatus();
    }
    m_pendingScrollRestore = qMax(0, scrollPosition);
    if (m_releases.value(m_currentFilter).loaded)
        scheduleScrollRestore();
}

void ArtistView::hideEvent(QHideEvent *event)
{
    cancelPendingDeepShuffle();
    QWidget::hideEvent(event);
}

void ArtistView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    scheduleVisibleCovers();
}

void ArtistView::cancelPendingDeepShuffle()
{
    if (m_deepShuffleRequestId != 0) {
        m_deepShuffleRequestId = 0;
        updateShuffleAvailability();
    }
}

void ArtistView::onDeepShuffleTracks(const QJsonArray &tracks, quint64 requestId)
{
    if (m_deepShuffleRequestId == 0 || requestId != m_deepShuffleRequestId)
        return;
    m_deepShuffleRequestId = 0;
    updateShuffleAvailability();

    if (tracks.isEmpty())
        return;
    m_queue->setContext(tracks, 0);
    m_queue->shuffleNow();
    const quint64 startUid = m_queue->startEntryUid();
    const QJsonObject first = m_queue->trackForEntry(startUid);
    const qint64 id = static_cast<qint64>(first["id"].toDouble());
    if (id > 0)
        emit playTrackRequested(id);
}

QStringList ArtistView::allAlbumIds() const
{
    QStringList ids;
    QSet<QString> seen;
    for (const QString &type : releaseTypes()) {
        const ArtistReleaseState state = m_releases.value(type);
        for (const QJsonValue &value : state.items) {
            const QString id = value.toObject()["id"].toString();
            if (!id.isEmpty() && !seen.contains(id)) {
                seen.insert(id);
                ids.append(id);
            }
        }
    }
    return ids;
}

void ArtistView::setFaved(bool faved)
{
    m_isFaved = faved;
    m_favBtn->setText(faved ? tr("♥  Favourited") : tr("♡  Favourite"));
    m_favBtn->setStyleSheet(faved ? AppStyle::favoriteActiveButtonStyle() : AppStyle::favoriteButtonStyle());
}
