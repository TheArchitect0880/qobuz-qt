#include "favartistsview.hpp"
#include "../util/pagination.hpp"
#include "../util/style.hpp"

#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonValue>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QShowEvent>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace
{
qint64 artistIdOf(const QJsonObject &artist)
{
    return static_cast<qint64>(artist["id"].toDouble());
}
}

FavoriteArtistsView::FavoriteArtistsView(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("pageHeader"));
    header->setStyleSheet(AppStyle::pageHeaderStyle());
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(10);

    auto *titleLabel = new QLabel(tr("Favorite Artists"), header);
    AppStyle::configurePageTitle(titleLabel);
    m_countLabel = new QLabel(header);
    AppStyle::configurePageCount(m_countLabel);
    headerLayout->addWidget(titleLabel);
    headerLayout->addWidget(m_countLabel);
    headerLayout->addStretch(1);
    layout->addWidget(header);

    m_stack = new QStackedWidget(this);
    m_list = new ArtistListView(m_stack);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);

    m_statusPage = new QWidget(m_stack);
    auto *statusLayout = new QVBoxLayout(m_statusPage);
    statusLayout->setContentsMargins(24, 32, 24, 32);
    statusLayout->setSpacing(10);
    m_statusLabel = new QLabel(
        tr("No favorite artists yet.\nArtists you favorite will appear here."),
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

    m_stack->addWidget(m_list);
    m_stack->addWidget(m_statusPage);
    layout->addWidget(m_stack, 1);

    auto *footer = new QWidget(this);
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(14, 4, 14, 8);
    m_loadMoreBtn = new QPushButton(tr("Load more artists"), footer);
    m_loadMoreBtn->setStyleSheet(AppStyle::controlButtonStyle());
    m_loadMoreBtn->setCursor(Qt::PointingHandCursor);
    m_loadMoreBtn->hide();
    footerLayout->addStretch(1);
    footerLayout->addWidget(m_loadMoreBtn);
    footerLayout->addStretch(1);
    layout->addWidget(footer);

    connect(m_list, &ArtistListView::artistSelected, this,
            &FavoriteArtistsView::artistSelected);
    connect(m_loadMoreBtn, &QPushButton::clicked, this,
            &FavoriteArtistsView::requestLoadMore);
    connect(m_list->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this](int) { maybeLoadMoreAtEnd(); });
    connect(m_list->verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int, int) { scheduleAutoLoadCheck(); });
    connect(m_retryBtn, &QPushButton::clicked, this, [this] {
        emit retryRequested(m_nextOffset, 100);
    });

    updateCountLabel();
    updateLoadMore();
}

void FavoriteArtistsView::showLoading()
{
    m_list->clear();
    m_artistIds.clear();
    m_total = 0;
    m_nextOffset = 0;
    m_hasMore = false;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_statusLabel->setText(tr("Loading favorite artists…"));
    m_retryBtn->hide();
    m_stack->setCurrentWidget(m_statusPage);
    updateCountLabel();
    updateLoadMore();
}

void FavoriteArtistsView::showError(const QString &error)
{
    m_list->clear();
    m_artistIds.clear();
    m_total = 0;
    m_nextOffset = 0;
    m_hasMore = false;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    m_statusLabel->setText(tr("Couldn't load favorite artists: %1").arg(error));
    m_retryBtn->show();
    m_stack->setCurrentWidget(m_statusPage);
    updateCountLabel();
    updateLoadMore();
}

void FavoriteArtistsView::setPageResult(const QJsonObject &result)
{
    const int offset = result["offset"].toInt(0);
    const QJsonArray items = result["items"].toArray();
    const int total = result["total"].toInt(offset + items.size());

    if (offset <= 0) {
        m_list->clear();
        m_artistIds.clear();
    }

    QJsonArray fresh;
    for (const QJsonValue &value : items) {
        const QJsonObject artist = value.toObject();
        const qint64 id = artistIdOf(artist);
        if (id <= 0 || m_artistIds.contains(id))
            continue;
        m_artistIds.insert(id);
        fresh.append(artist);
    }
    m_list->appendArtists(fresh);
    m_total = qMax(total, m_artistIds.size());
    m_nextOffset = offset + items.size();
    m_hasMore = !items.isEmpty() && m_nextOffset < m_total;
    m_loadingMore = false;
    m_loadMoreFailed = false;
    updateCountLabel();
    updateLoadMore();
    rebuildView();
}

void FavoriteArtistsView::setLoadMoreError(const QString &error)
{
    Q_UNUSED(error);
    m_loadingMore = false;
    m_loadMoreFailed = true;
    updateLoadMore();
}

void FavoriteArtistsView::updateCountLabel()
{
    if (!m_countLabel)
        return;
    const int count = qMax(0, m_total);
    m_countLabel->setText(count == 1 ? tr("1 artist") : tr("%1 artists").arg(count));
}

void FavoriteArtistsView::updateLoadMore()
{
    if (!m_loadMoreBtn)
        return;
    const bool show = m_artistIds.size() > 0
        && (m_hasMore || m_loadMoreFailed || m_loadingMore);
    m_loadMoreBtn->setVisible(show);
    m_loadMoreBtn->setEnabled(!m_loadingMore);
    m_loadMoreBtn->setText(m_loadingMore ? tr("Loading…")
                            : m_loadMoreFailed ? tr("Retry loading more")
                                               : tr("Load more artists"));
}

void FavoriteArtistsView::requestLoadMore()
{
    if (m_loadingMore || !m_hasMore)
        return;
    m_loadingMore = true;
    m_loadMoreFailed = false;
    updateLoadMore();
    emit loadMoreRequested(m_nextOffset, 100);
}

void FavoriteArtistsView::maybeLoadMoreAtEnd()
{
    if (!isVisible() || m_loadingMore || !m_hasMore || m_loadMoreFailed
        || !m_list || !m_stack || m_stack->currentWidget() != m_list)
        return;
    if (!AutoPagination::atScrollEnd(m_list->verticalScrollBar()))
        return;
    requestLoadMore();
}

void FavoriteArtistsView::scheduleAutoLoadCheck()
{
    QTimer::singleShot(0, this, [this] { maybeLoadMoreAtEnd(); });
}

void FavoriteArtistsView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    scheduleAutoLoadCheck();
}

void FavoriteArtistsView::rebuildView()
{
    if (m_artistIds.isEmpty()) {
        m_statusLabel->setText(
            tr("No favorite artists yet.\nArtists you favorite will appear here."));
        m_retryBtn->hide();
        m_stack->setCurrentWidget(m_statusPage);
        return;
    }
    m_stack->setCurrentWidget(m_list);
    scheduleAutoLoadCheck();
}
