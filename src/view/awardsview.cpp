#include "awardsview.hpp"
#include "albumgridview.hpp"
#include "../util/album.hpp"
#include "../util/albumqueuehelper.hpp"
#include "../util/clipboard.hpp"
#include "../util/style.hpp"

#include <QAction>
#include <QComboBox>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>

namespace
{
constexpr int AwardIdRole      = Qt::UserRole + 40;
constexpr int AwardJsonRole    = Qt::UserRole + 41;
constexpr int SubtitleRole     = Qt::UserRole + 42;
constexpr int SearchRole       = Qt::UserRole + 43;

const QString kControlButtonStyle = AppStyle::controlButtonStyle();

QString genreIdOf(const QJsonObject &genre)
{
    const QJsonValue value = genre["id"];
    if (value.isString())
        return value.toString();
    if (value.isDouble())
        return QString::number(static_cast<qint64>(value.toDouble()));
    return {};
}

QString albumIdOf(const QJsonObject &album)
{
    QString id = album["id"].toString();
    if (id.isEmpty() && album["id"].isDouble())
        id = QString::number(static_cast<qint64>(album["id"].toDouble()));
    return id;
}

}

AwardsView::AwardsView(QobuzBackend *backend, PlayQueue *queue, QWidget *parent)
    : QWidget(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    m_albumQueueHelper = new AlbumQueueHelper(backend, queue, this);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Header
    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("pageHeader"));
    header->setStyleSheet(AppStyle::pageHeaderStyle());
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(10);
    auto *titleLabel = new QLabel(tr("Awards"), header);
    AppStyle::configurePageTitle(titleLabel);
    auto *subtitle = new QLabel(tr("Critics' picks and distinctions from Qobuz and publications"), header);
    AppStyle::configurePageSubtitle(subtitle);
    subtitle->setWordWrap(true);
    headerLayout->addWidget(titleLabel);
    headerLayout->addWidget(subtitle, 1);
    layout->addWidget(header);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(1);

    // Left: award picker
    auto *leftPanel = new QWidget(splitter);
    leftPanel->setMinimumWidth(190);
    leftPanel->setMaximumWidth(320);
    leftPanel->setStyleSheet(QStringLiteral("QWidget#awardPicker { background: #171717; }"));
    leftPanel->setObjectName(QStringLiteral("awardPicker"));
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(6, 8, 6, 8);
    leftLayout->setSpacing(6);

    m_awardFilter = new QLineEdit(leftPanel);
    m_awardFilter->setPlaceholderText(tr("Filter awards…"));
    m_awardFilter->setClearButtonEnabled(true);
    m_awardFilter->setAccessibleName(tr("Filter awards"));
    leftLayout->addWidget(m_awardFilter);

    m_awardStack = new QStackedWidget(leftPanel);
    m_awardList = new QListWidget(m_awardStack);
    m_awardList->setFrameShape(QFrame::NoFrame);
    m_awardList->setStyleSheet(QStringLiteral(
        "QListWidget { background: transparent; border: 1px solid transparent; outline: none; }"
        "QListWidget:focus { border-color: #FFB232; }"));
    m_awardList->setAccessibleName(tr("Awards"));
    m_awardList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_awardList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_awardList->setUniformItemSizes(true);
    m_awardList->setSpacing(0);

    auto *awardStatusPage = new QWidget(m_awardStack);
    auto *awardStatusLayout = new QVBoxLayout(awardStatusPage);
    awardStatusLayout->setContentsMargins(8, 16, 8, 16);
    awardStatusLayout->setSpacing(8);
    m_awardStatus = new QLabel(tr("Loading awards…"), awardStatusPage);
    m_awardStatus->setWordWrap(true);
    m_awardStatus->setAlignment(Qt::AlignCenter);
    m_awardStatus->setStyleSheet(QStringLiteral("color: #999999;"));
    m_awardRetryBtn = new QPushButton(tr("Retry"), awardStatusPage);
    m_awardRetryBtn->setStyleSheet(kControlButtonStyle);
    m_awardRetryBtn->hide();
    awardStatusLayout->addStretch(1);
    awardStatusLayout->addWidget(m_awardStatus);
    awardStatusLayout->addWidget(m_awardRetryBtn, 0, Qt::AlignHCenter);
    awardStatusLayout->addStretch(1);

    m_awardStack->addWidget(m_awardList);
    m_awardStack->addWidget(awardStatusPage);
    m_awardStack->setCurrentWidget(awardStatusPage);
    leftLayout->addWidget(m_awardStack, 1);

    m_awardLoadMoreBtn = new QPushButton(tr("Load more awards"), leftPanel);
    m_awardLoadMoreBtn->setStyleSheet(kControlButtonStyle);
    m_awardLoadMoreBtn->setCursor(Qt::PointingHandCursor);
    m_awardLoadMoreBtn->hide();
    leftLayout->addWidget(m_awardLoadMoreBtn);

    // Right: selected award + album grid
    auto *rightPanel = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);

    auto *toolbar = new QWidget(rightPanel);
    auto *toolbarLayout = new QVBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(14, 10, 14, 8);
    toolbarLayout->setSpacing(6);

    auto *detailsRow = new QHBoxLayout;
    detailsRow->setContentsMargins(0, 0, 0, 0);
    detailsRow->setSpacing(10);
    m_awardTitle = new QLabel(tr("Awards"), toolbar);
    QFont awardTitleFont = m_awardTitle->font();
    awardTitleFont.setPointSize(awardTitleFont.pointSize() + 3);
    awardTitleFont.setBold(true);
    m_awardTitle->setFont(awardTitleFont);
    m_awardTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_awardTitle->setWordWrap(false);
    m_awardPublication = new QLabel(toolbar);
    m_awardPublication->setStyleSheet(QStringLiteral("color: #aaaaaa;"));
    m_awardPublication->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    m_countLabel = new QLabel(toolbar);
    m_countLabel->setStyleSheet(QStringLiteral("color: #aaaaaa;"));
    detailsRow->addWidget(m_awardTitle, 1);
    detailsRow->addWidget(m_awardPublication, 0);
    toolbarLayout->addLayout(detailsRow);

    auto *controlsRow = new QHBoxLayout;
    controlsRow->setContentsMargins(0, 0, 0, 0);
    controlsRow->setSpacing(8);
    auto *genreLabel = new QLabel(tr("Genre:"), toolbar);
    genreLabel->setStyleSheet(QStringLiteral("color: #bbbbbb;"));
    m_genreCombo = new QComboBox(toolbar);
    m_genreCombo->addItem(tr("All genres"), QString());
    m_genreCombo->setMinimumWidth(170);
    controlsRow->addWidget(genreLabel);
    controlsRow->addWidget(m_genreCombo);
    controlsRow->addStretch(1);
    controlsRow->addWidget(m_countLabel);
    toolbarLayout->addLayout(controlsRow);
    rightLayout->addWidget(toolbar);

    m_albumStack = new QStackedWidget(rightPanel);

    auto *gridPage = new QWidget(m_albumStack);
    auto *gridPageLayout = new QVBoxLayout(gridPage);
    gridPageLayout->setContentsMargins(0, 0, 0, 0);
    gridPageLayout->setSpacing(0);
    m_grid = new AlbumGridView(gridPage);
    gridPageLayout->addWidget(m_grid, 1);
    m_loadMoreBtn = new QPushButton(tr("Load more"), gridPage);
    m_loadMoreBtn->setStyleSheet(kControlButtonStyle);
    m_loadMoreBtn->setCursor(Qt::PointingHandCursor);
    m_loadMoreBtn->hide();
    auto *loadMoreRow = new QHBoxLayout;
    loadMoreRow->setContentsMargins(0, 4, 0, 8);
    loadMoreRow->addStretch(1);
    loadMoreRow->addWidget(m_loadMoreBtn);
    loadMoreRow->addStretch(1);
    gridPageLayout->addLayout(loadMoreRow);

    auto *albumStatusPage = new QWidget(m_albumStack);
    auto *albumStatusLayout = new QVBoxLayout(albumStatusPage);
    albumStatusLayout->setContentsMargins(16, 24, 16, 24);
    albumStatusLayout->setSpacing(8);
    m_albumStatus = new QLabel(tr("Select an award to browse its albums."), albumStatusPage);
    m_albumStatus->setWordWrap(true);
    m_albumStatus->setAlignment(Qt::AlignCenter);
    m_albumStatus->setStyleSheet(QStringLiteral("color: #999999;"));
    m_albumRetryBtn = new QPushButton(tr("Retry"), albumStatusPage);
    m_albumRetryBtn->setStyleSheet(kControlButtonStyle);
    m_albumRetryBtn->hide();
    albumStatusLayout->addStretch(1);
    albumStatusLayout->addWidget(m_albumStatus);
    albumStatusLayout->addWidget(m_albumRetryBtn, 0, Qt::AlignHCenter);
    albumStatusLayout->addStretch(1);

    m_albumStack->addWidget(gridPage);
    m_albumStack->addWidget(albumStatusPage);
    m_albumStack->setCurrentWidget(albumStatusPage);
    rightLayout->addWidget(m_albumStack, 1);

    splitter->addWidget(leftPanel);
    splitter->addWidget(rightPanel);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({230, 700});
    layout->addWidget(splitter, 1);

    connect(m_backend, &QobuzBackend::awardsLoaded, this, &AwardsView::onAwardsLoaded);
    connect(m_backend, &QobuzBackend::awardsFailed, this, &AwardsView::onAwardsFailed);
    connect(m_backend, &QobuzBackend::awardAlbumsLoaded, this, &AwardsView::onAwardAlbumsLoaded);
    connect(m_backend, &QobuzBackend::awardAlbumsFailed, this, &AwardsView::onAwardAlbumsFailed);
    connect(m_backend, &QobuzBackend::genresLoaded, this, &AwardsView::onGenresLoaded);

    connect(m_awardFilter, &QLineEdit::textChanged, this, [this](const QString &) {
        applyAwardFilter();
    });
    connect(m_awardList, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem *, QListWidgetItem *) {
        onAwardSelectionChanged();
    });
    connect(m_awardRetryBtn, &QPushButton::clicked, this, [this] {
        m_awardsLoaded = false;
        m_awardsLoading = false;
        requestAwardsPage(0, false);
    });
    connect(m_awardLoadMoreBtn, &QPushButton::clicked, this, [this] {
        if (!m_awardsLoading)
            requestAwardsPage(m_awardsNextOffset, true);
    });
    connect(m_awardList->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int value) {
        if (m_awardsLoading || !m_hasMoreAwards || m_awardsAppendFailed)
            return;
        QScrollBar *bar = m_awardList->verticalScrollBar();
        if (bar && value >= bar->maximum() - 48)
            requestAwardsPage(m_awardsNextOffset, true);
    });
    connect(m_genreCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        m_currentGenreIds = m_genreCombo->itemData(index).toString();
        if (!m_selectedAwardId.isEmpty())
            requestAwardAlbums(false);
    });
    connect(m_grid, &AlbumGridView::albumActivated, this, &AwardsView::albumSelected);
    connect(m_grid, &AlbumGridView::albumContextMenuRequested, this,
            [this](const QString &albumId, const QPoint &globalPos) {
        showAlbumContextMenu(albumId, globalPos);
    });
    connect(m_grid->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int value) {
        if (m_loadingAlbums || !m_hasMore || m_appendFailed)
            return;
        QScrollBar *bar = m_grid->verticalScrollBar();
        if (bar && value >= bar->maximum() - 160)
            requestAwardAlbums(true);
    });
    connect(m_loadMoreBtn, &QPushButton::clicked, this, [this] {
        requestAwardAlbums(true);
    });
    connect(m_albumRetryBtn, &QPushButton::clicked, this, [this] {
        requestAwardAlbums(false);
    });
}

void AwardsView::setFavAlbumIds(const QSet<QString> &ids)
{
    m_favAlbumIds = ids;
}

void AwardsView::ensureGenresLoaded()
{
    if (m_genresLoaded || m_genresRequested)
        return;
    m_genresRequested = true;
    m_backend->getGenres();
}

void AwardsView::ensureAwardsLoaded()
{
    if (m_awardsLoaded || m_awardsLoading)
        return;
    requestAwardsPage(0, false);
}

void AwardsView::requestAwardsPage(int offset, bool append)
{
    if (append && (m_awardsLoading || !m_hasMoreAwards))
        return;
    if (!append) {
        m_awardsLoaded = false;
        m_awardsAppendFailed = false;
        m_awardsNextOffset = 0;
        m_awardsTotal = -1;
        m_hasMoreAwards = false;
    }
    m_awardsLoading = true;
    m_pendingAwardsOffset = offset;
    m_awardsAppendFailed = false;
    if (!append) {
        m_awardStatus->setText(tr("Loading awards…"));
        m_awardRetryBtn->hide();
        m_awardStack->setCurrentIndex(1);
    }
    updateAwardsLoadMore();
    m_awardsRequestId = m_backend->getAwards(50, static_cast<quint32>(offset));
}

void AwardsView::showAwards(const QString &awardId, const QString &awardName,
                            const QString &publicationName)
{
    ensureGenresLoaded();
    if (!awardId.isEmpty()) {
        m_requestedAwardId = awardId;
        m_requestedAwardName = awardName;
        m_requestedPublication = publicationName;
    }

    if (!m_awardsLoaded) {
        ensureAwardsLoaded();
        return;
    }

    if (!awardId.isEmpty()) {
        selectAward(awardId, awardName, publicationName);
        return;
    }

    if (m_awardList->currentItem()) {
        updateAwardDetails();
        if (m_albums.isEmpty() && !m_loadingAlbums && !m_selectedAwardId.isEmpty())
            requestAwardAlbums(false);
        return;
    }
    if (m_awardList->count() > 0)
        selectAward(m_awardList->item(0)->data(AwardIdRole).toString(),
                    m_awardList->item(0)->text(),
                    m_awardList->item(0)->data(SubtitleRole).toString());
}

void AwardsView::appendAwards(const QJsonArray &awards)
{
    const QSignalBlocker blocker(m_awardList);
    for (const QJsonValue &value : awards) {
        const QJsonObject award = value.toObject();
        const QString id = AlbumInfo::awardId(award);
        if (id.isEmpty() || m_awardIds.contains(id))
            continue;
        m_awardIds.insert(id);
        QString name = AlbumInfo::awardName(award);
        if (name.isEmpty())
            name = tr("Award %1").arg(id);
        const QString publication = AlbumInfo::awardPublication(award);
        auto *item = new QListWidgetItem(name, m_awardList);
        item->setData(AwardIdRole, id);
        item->setData(AwardJsonRole, award);
        item->setData(SubtitleRole, publication);
        item->setData(SearchRole,
                      (name + QLatin1Char(' ') + publication).toLower());
        item->setSizeHint(QSize(0, 28));
        item->setToolTip(publication.isEmpty() ? name
                                               : QStringLiteral("%1 — %2").arg(name, publication));
    }
}

void AwardsView::populateAwards(const QJsonArray &awards)
{
    m_awardList->clear();
    m_awardIds.clear();
    appendAwards(awards);
}

void AwardsView::updateAwardsLoadMore()
{
    if (!m_awardLoadMoreBtn)
        return;
    const bool show = m_hasMoreAwards || m_awardsAppendFailed;
    m_awardLoadMoreBtn->setVisible(show);
    m_awardLoadMoreBtn->setEnabled(!m_awardsLoading);
    m_awardLoadMoreBtn->setText(m_awardsLoading ? tr("Loading…")
                                 : m_awardsAppendFailed ? tr("Retry loading more")
                                                        : tr("Load more awards"));
}

void AwardsView::maybeFillAwardViewport()
{
    if (!m_hasMoreAwards || m_awardsLoading || m_awardsAppendFailed
        || m_awardList->count() == 0)
        return;
    QTimer::singleShot(0, this, [this] {
        if (!isVisible() || m_awardsLoading || !m_hasMoreAwards
            || m_awardsAppendFailed || m_awardStack->currentIndex() != 0)
            return;
        QScrollBar *bar = m_awardList->verticalScrollBar();
        if (bar && bar->maximum() == 0)
            requestAwardsPage(m_awardsNextOffset, true);
    });
}

QJsonObject AwardsView::awardById(const QString &awardId) const
{
    for (int i = 0; i < m_awardList->count(); ++i) {
        QListWidgetItem *item = m_awardList->item(i);
        if (item && item->data(AwardIdRole).toString() == awardId)
            return item->data(AwardJsonRole).toJsonObject();
    }
    return {};
}

QJsonObject AwardsView::selectedAward() const
{
    return awardById(m_selectedAwardId);
}

void AwardsView::applyAwardFilter()
{
    const QString needle = m_awardFilter->text().trimmed().toLower();
    for (int i = 0; i < m_awardList->count(); ++i) {
        QListWidgetItem *item = m_awardList->item(i);
        if (!item)
            continue;
        const bool match = needle.isEmpty()
            || item->data(SearchRole).toString().contains(needle);
        item->setHidden(!match);
    }
}

void AwardsView::selectAward(const QString &awardId, const QString &fallbackName,
                             const QString &fallbackPublication)
{
    if (awardId.isEmpty())
        return;
    QListWidgetItem *target = nullptr;
    for (int i = 0; i < m_awardList->count(); ++i) {
        QListWidgetItem *item = m_awardList->item(i);
        if (item && item->data(AwardIdRole).toString() == awardId) {
            target = item;
            break;
        }
    }
    if (!target) {
        // Album award metadata may reference an award not returned by this
        // store's explore list. Keep it usable with the metadata we have.
        QJsonObject award;
        award["id"] = awardId;
        award["name"] = fallbackName.isEmpty()
            ? tr("Award %1").arg(awardId) : fallbackName;
        award["publication_name"] = fallbackPublication;
        const QString name = AlbumInfo::awardName(award);
        target = new QListWidgetItem(name);
        target->setData(AwardIdRole, awardId);
        target->setData(AwardJsonRole, award);
        target->setData(SubtitleRole, fallbackPublication);
        target->setData(SearchRole,
                        (name + QLatin1Char(' ') + fallbackPublication).toLower());
        target->setSizeHint(QSize(0, 28));
        target->setToolTip(fallbackPublication.isEmpty()
            ? name : QStringLiteral("%1 — %2").arg(name, fallbackPublication));
        m_awardIds.insert(awardId);
        m_awardList->insertItem(0, target);
        applyAwardFilter();
    }
    if (target->isHidden()) {
        const QSignalBlocker blocker(m_awardFilter);
        m_awardFilter->clear();
        applyAwardFilter();
    }
    m_awardStack->setCurrentIndex(0);
    const bool sameCurrent = (m_awardList->currentItem() == target);
    m_awardList->setCurrentItem(target);
    m_awardList->scrollToItem(target);
    if (sameCurrent) {
        updateAwardDetails();
        if (m_albums.isEmpty() && !m_loadingAlbums)
            requestAwardAlbums(false);
    }
}

void AwardsView::onAwardsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    const int offset = result["offset"].toInt();
    if (requestId == 0 || requestId != m_awardsRequestId
        || offset != m_pendingAwardsOffset)
        return;

    m_awardsLoading = false;
    m_awardsAppendFailed = false;
    const QJsonArray items = result["items"].toArray();
    const int total = result["total"].toInt(-1);

    if (offset > 0) {
        appendAwards(items);
        applyAwardFilter();
        m_awardsNextOffset = offset + items.size();
        m_awardsTotal = total;
        m_hasMoreAwards = result["has_more"].toBool() && !items.isEmpty();
        updateAwardsLoadMore();
        maybeFillAwardViewport();
        return;
    }

    m_awardsLoaded = true;
    populateAwards(items);
    applyAwardFilter();
    m_awardsNextOffset = offset + items.size();
    m_awardsTotal = total;
    m_hasMoreAwards = result["has_more"].toBool() && !items.isEmpty();
    updateAwardsLoadMore();

    if (m_awardList->count() == 0) {
        m_awardStatus->setText(tr("No awards are available for your store."));
        m_awardRetryBtn->hide();
        m_awardStack->setCurrentIndex(1);
        return;
    }
    m_awardStack->setCurrentIndex(0);

    const QString requestedId = m_requestedAwardId;
    const QString requestedName = m_requestedAwardName;
    const QString requestedPublication = m_requestedPublication;
    m_requestedAwardId.clear();
    m_requestedAwardName.clear();
    m_requestedPublication.clear();

    if (!requestedId.isEmpty()) {
        selectAward(requestedId, requestedName, requestedPublication);
    } else if (!m_selectedAwardId.isEmpty() && !awardById(m_selectedAwardId).isEmpty()) {
        selectAward(m_selectedAwardId, {}, {});
    } else {
        for (int i = 0; i < m_awardList->count(); ++i) {
            QListWidgetItem *item = m_awardList->item(i);
            if (item && !item->isHidden()) {
                selectAward(item->data(AwardIdRole).toString(),
                            item->text(),
                            item->data(SubtitleRole).toString());
                break;
            }
        }
    }
    maybeFillAwardViewport();
}

void AwardsView::onAwardsFailed(const QString &error, int offset)
{
    m_awardsLoading = false;
    if (offset > 0 && m_awardList->count() > 0) {
        m_awardsAppendFailed = true;
        updateAwardsLoadMore();
        return;
    }
    m_awardsLoaded = false;
    m_hasMoreAwards = false;
    updateAwardsLoadMore();
    m_awardStatus->setText(tr("Couldn't load awards: %1").arg(error));
    m_awardRetryBtn->show();
    m_awardStack->setCurrentIndex(1);
}

void AwardsView::onAwardSelectionChanged()
{
    QListWidgetItem *item = m_awardList->currentItem();
    if (!item) {
        m_selectedAwardId.clear();
        updateAwardDetails();
        return;
    }
    const QString id = item->data(AwardIdRole).toString();
    if (id == m_selectedAwardId && !m_albums.isEmpty()) {
        updateAwardDetails();
        return;
    }
    if (id == m_selectedAwardId && m_loadingAlbums) {
        updateAwardDetails();
        return;
    }
    m_selectedAwardId = id;
    m_albums = QJsonArray();
    m_albumIds.clear();
    m_nextOffset = 0;
    m_total = -1;
    m_hasMore = false;
    m_appendFailed = false;
    m_lastAlbumError.clear();
    updateAwardDetails();
    requestAwardAlbums(false);
}

void AwardsView::updateAwardDetails()
{
    const QJsonObject award = selectedAward();
    if (award.isEmpty()) {
        m_awardTitle->setText(tr("Awards"));
        m_awardPublication->clear();
        m_awardPublication->hide();
        return;
    }
    QString name = AlbumInfo::awardName(award);
    if (name.isEmpty())
        name = tr("Award %1").arg(m_selectedAwardId);
    m_awardTitle->setText(name);
    m_awardTitle->setToolTip(name);
    const QString publication = AlbumInfo::awardPublication(award);
    m_awardPublication->setText(publication);
    m_awardPublication->setToolTip(publication);
    m_awardPublication->setVisible(!publication.isEmpty());
}

void AwardsView::onGenresLoaded(const QJsonObject &result)
{
    m_genresLoaded = true;
    const QSignalBlocker blocker(m_genreCombo);
    m_genreCombo->clear();
    m_genreCombo->addItem(tr("All genres"), QString());
    const QJsonArray items = result["items"].toArray();
    for (const QJsonValue &value : items) {
        const QJsonObject genre = value.toObject();
        const QString id = genreIdOf(genre);
        const QString name = genre["name"].toString();
        if (id.isEmpty() || name.isEmpty())
            continue;
        m_genreCombo->addItem(name, id);
    }
    const int index = m_genreCombo->findData(m_currentGenreIds);
    m_genreCombo->setCurrentIndex(index >= 0 ? index : 0);
    m_currentGenreIds = m_genreCombo->currentData().toString();
}

void AwardsView::requestAwardAlbums(bool append)
{
    if (m_selectedAwardId.isEmpty())
        return;
    if (append && (m_loadingAlbums || !m_hasMore))
        return;
    const int offset = append ? m_nextOffset : 0;
    if (!append) {
        m_albums = QJsonArray();
        m_albumIds.clear();
        m_nextOffset = 0;
        m_total = -1;
        m_hasMore = false;
        m_appendFailed = false;
        m_lastAlbumError.clear();
        rebuildGrid();
    }
    m_loadingAlbums = true;
    m_pendingAwardId = m_selectedAwardId;
    m_pendingGenreIds = m_currentGenreIds;
    m_pendingOffset = offset;
    updateAlbumStatus();
    m_pendingAlbumRequestId = m_backend->getAwardAlbums(
        m_selectedAwardId, m_currentGenreIds, 100, static_cast<quint32>(offset));
}

void AwardsView::rebuildGrid()
{
    m_grid->setAlbums(m_albums);
}

void AwardsView::onAwardAlbumsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    const QString awardId = result["award_id"].toString();
    const QString genreIds = result["genre_ids"].toString();
    const int offset = result["offset"].toInt();
    if (requestId == 0 || requestId != m_pendingAlbumRequestId
        || awardId != m_selectedAwardId || genreIds != m_currentGenreIds
        || offset != m_pendingOffset)
        return;

    m_loadingAlbums = false;
    m_appendFailed = false;
    m_lastAlbumError.clear();
    const QJsonArray items = result["items"].toArray();
    QJsonArray newItems;
    for (const QJsonValue &value : items) {
        const QJsonObject album = value.toObject();
        const QString id = albumIdOf(album);
        if (id.isEmpty() || m_albumIds.contains(id))
            continue;
        m_albumIds.insert(id);
        newItems.append(value);
    }

    if (offset == 0) {
        m_albums = newItems;
        rebuildGrid();
    } else if (!newItems.isEmpty()) {
        for (const QJsonValue &value : newItems)
            m_albums.append(value);
        m_grid->appendAlbums(newItems);
    }

    m_nextOffset = offset + items.size();
    m_hasMore = result["has_more"].toBool() && !items.isEmpty();
    m_total = result.contains("total") ? result["total"].toInt(-1) : -1;
    updateAlbumStatus();

    if (m_hasMore && !m_albums.isEmpty()) {
        QTimer::singleShot(0, this, [this, awardId] {
            if (!isVisible() || m_loadingAlbums || !m_hasMore
                || m_selectedAwardId != awardId)
                return;
            QScrollBar *bar = m_grid->verticalScrollBar();
            if (bar && bar->maximum() == 0)
                requestAwardAlbums(true);
        });
    }
}

void AwardsView::onAwardAlbumsFailed(const QString &awardId, const QString &genreIds,
                                     int offset, const QString &error, quint64 requestId)
{
    if (requestId == 0 || requestId != m_pendingAlbumRequestId
        || awardId != m_selectedAwardId || genreIds != m_currentGenreIds
        || offset != m_pendingOffset)
        return;
    m_loadingAlbums = false;
    m_lastAlbumError = error;
    if (offset > 0 && !m_albums.isEmpty())
        m_appendFailed = true;
    updateAlbumStatus();
}

void AwardsView::updateAlbumStatus()
{
    const int loaded = m_albums.size();
    QString countText;
    if (m_loadingAlbums && loaded == 0) {
        countText = tr("Loading…");
    } else if (loaded == 0 && !m_lastAlbumError.isEmpty()) {
        countText.clear();
    } else if (m_total > 0) {
        countText = m_total == 1 ? tr("1 album") : tr("%1 albums").arg(m_total);
    } else if (m_hasMore) {
        countText = tr("%1+ albums").arg(loaded);
    } else {
        countText = loaded == 1 ? tr("1 album") : tr("%1 albums").arg(loaded);
    }
    m_countLabel->setText(countText);

    if (loaded == 0) {
        m_albumStack->setCurrentIndex(1);
        if (m_loadingAlbums) {
            m_albumStatus->setText(tr("Loading albums…"));
            m_albumRetryBtn->hide();
        } else if (!m_lastAlbumError.isEmpty()) {
            m_albumStatus->setText(
                tr("Couldn't load albums: %1").arg(m_lastAlbumError));
            m_albumRetryBtn->show();
        } else {
            m_albumStatus->setText(
                tr("No albums in this award for the selected genre."));
            m_albumRetryBtn->hide();
        }
        m_loadMoreBtn->hide();
        return;
    }

    m_albumStack->setCurrentIndex(0);
    const bool showLoadMore = m_hasMore || m_appendFailed;
    m_loadMoreBtn->setVisible(showLoadMore);
    m_loadMoreBtn->setEnabled(!m_loadingAlbums);
    m_loadMoreBtn->setText(m_loadingAlbums ? tr("Loading…")
                         : m_appendFailed ? tr("Retry loading more")
                                          : tr("Load more"));
}

void AwardsView::showAlbumContextMenu(const QString &albumId, const QPoint &globalPos)
{
    if (albumId.isEmpty())
        return;
    QJsonObject album;
    for (const QJsonValue &value : m_albums) {
        const QJsonObject candidate = value.toObject();
        if (albumIdOf(candidate) == albumId) {
            album = candidate;
            break;
        }
    }

    const bool isFav = m_favAlbumIds.contains(albumId);
    const QString title = album.isEmpty() ? albumId : AlbumInfo::displayTitle(album);

    QMenu menu(this);
    auto *openAlbum = menu.addAction(
        QIcon(QStringLiteral(":/res/icons/view-media-album-cover.svg")),
        tr("Open album: %1").arg(QString(title).replace(QLatin1Char('&'),
                                                      QStringLiteral("&&"))));
    connect(openAlbum, &QAction::triggered, this, [this, albumId] {
        emit albumSelected(albumId);
    });

    const qint64 artistId = AlbumInfo::artistId(album);
    if (artistId > 0) {
        const QString artistName = AlbumInfo::artistName(album);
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

    menu.exec(globalPos);
}
