#pragma once

#include "artistlistview.hpp"

#include <QJsonObject>
#include <QSet>
#include <QWidget>

class QLabel;
class QPushButton;
class QStackedWidget;

/// Favorite artists page with the same title/count header and paged loading
/// controls as Favorite Albums.
class FavoriteArtistsView : public QWidget
{
    Q_OBJECT

public:
    explicit FavoriteArtistsView(QWidget *parent = nullptr);

    void showLoading();
    void showError(const QString &error);
    void setPageResult(const QJsonObject &result);
    void setLoadMoreError(const QString &error);

signals:
    void artistSelected(qint64 artistId);
    void loadMoreRequested(int offset, int limit);
    void retryRequested(int offset, int limit);

protected:
    void showEvent(QShowEvent *event) override;

private:
    QLabel         *m_countLabel = nullptr;
    QStackedWidget *m_stack = nullptr;
    ArtistListView *m_list = nullptr;
    QWidget        *m_statusPage = nullptr;
    QLabel         *m_statusLabel = nullptr;
    QPushButton    *m_retryBtn = nullptr;
    QPushButton    *m_loadMoreBtn = nullptr;

    QSet<qint64> m_artistIds;
    int m_total = 0;
    int m_nextOffset = 0;
    bool m_hasMore = false;
    bool m_loadingMore = false;
    bool m_loadMoreFailed = false;

    void updateCountLabel();
    void updateLoadMore();
    void requestLoadMore();
    void maybeLoadMoreAtEnd();
    void scheduleAutoLoadCheck();
    void rebuildView();
};
