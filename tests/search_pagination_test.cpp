#include "view/sidepanel/view.hpp"
#include "playqueue.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVector>
#include <cstdio>
#include <functional>

namespace
{
int failures = 0;

struct SearchRequest {
    QString query;
    quint32 offset = 0;
    quint32 limit = 0;
    quint64 requestId = 0;
};

struct PopularRequest {
    QString query;
    quint32 limit = 0;
    quint64 requestId = 0;
};

QVector<SearchRequest> *gSearchCalls = nullptr;
QVector<PopularRequest> *gPopularCalls = nullptr;
quint64 gNextAlbumRequest = 1;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

void settle()
{
    for (int i = 0; i < 8; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

QJsonObject category(int offset, int total,
                     const std::function<QJsonObject(int)> &item)
{
    QJsonArray items;
    const int count = qBound(0, qMin(20, total - offset), 20);
    for (int i = 0; i < count; ++i)
        items.append(item(offset + i));
    return QJsonObject{
        {"items", items},
        {"total", total},
        {"offset", offset},
        {"limit", 20},
    };
}

QJsonObject searchResult(quint64 requestId, const QString &query, int offset,
                         int totalTracks, int totalAlbums, int totalArtists)
{
    return QJsonObject{
        {"_request_id", static_cast<qint64>(requestId)},
        {"query", query},
        {"tracks", category(offset, totalTracks, [](int i) {
            return QJsonObject{
                {"id", 1000 + i},
                {"title", QStringLiteral("Track %1").arg(i + 1)},
                {"performer", QJsonObject{{"id", 1}, {"name", QStringLiteral("Artist")}}},
                {"album", QJsonObject{
                    {"id", QStringLiteral("album-%1").arg(i + 1)},
                    {"title", QStringLiteral("Album %1").arg(i + 1)},
                }},
            };
        })},
        {"albums", category(offset, totalAlbums, [](int i) {
            return QJsonObject{
                {"id", QStringLiteral("album-%1").arg(i + 1)},
                {"title", QStringLiteral("Album %1").arg(i + 1)},
                {"artist", QJsonObject{{"name", QStringLiteral("Artist")}}},
                {"hires_streamable", false},
            };
        })},
        {"artists", category(offset, totalArtists, [](int i) {
            return QJsonObject{
                {"id", 2000 + i},
                {"name", QStringLiteral("Artist %1").arg(i + 1)},
            };
        })},
    };
}

QJsonObject popularResult(quint64 requestId)
{
    return QJsonObject{
        {"most_popular", QJsonObject{{"items", QJsonArray()}}},
        {"_request_id", static_cast<qint64>(requestId)},
    };
}

QTreeWidget *pageTree(QTabWidget *tabs, int index)
{
    return qobject_cast<QTreeWidget *>(tabs ? tabs->widget(index) : nullptr);
}
}

QobuzBackend::QobuzBackend(QObject *parent)
    : QObject(parent)
{
}

QobuzBackend::~QobuzBackend() = default;

void QobuzBackend::onEvent(int, const QString &)
{
}

void QobuzBackend::onPositionTick()
{
}

void QobuzBackend::search(const QString &query, quint32 offset, quint32 limit,
                          quint64 requestId)
{
    if (gSearchCalls)
        gSearchCalls->append({query, offset, limit, requestId});
}

void QobuzBackend::mostPopularSearch(const QString &query, quint32 limit,
                                     quint64 requestId)
{
    if (gPopularCalls)
        gPopularCalls->append({query, limit, requestId});
}

quint64 QobuzBackend::getAlbum(const QString &, bool)
{
    return gNextAlbumRequest++;
}

void QobuzBackend::addFavArtist(qint64)
{
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    QobuzBackend backend;
    PlayQueue queue;
    SidePanel::SearchTab tab(&backend, &queue);
    tab.resize(360, 180);
    tab.show();
    settle();

    QVector<SearchRequest> searchCalls;
    QVector<PopularRequest> popularCalls;
    gSearchCalls = &searchCalls;
    gPopularCalls = &popularCalls;

    auto *box = tab.findChild<QLineEdit *>();
    auto *tabs = tab.findChild<QTabWidget *>();
    auto *loadMore = tab.findChild<QPushButton *>(
        QStringLiteral("searchLoadMoreButton"));
    QTreeWidget *tracks = pageTree(tabs, 1);
    QTreeWidget *albums = pageTree(tabs, 2);
    QTreeWidget *artists = pageTree(tabs, 3);
    check(box && tabs && loadMore && tracks && albums && artists,
          "search tab exposes its expected widgets");
    if (!box || !tabs || !loadMore || !tracks || !albums || !artists)
        return 1;

    // First page + scroll-triggered pagination across all categories.
    box->setText(QStringLiteral("test"));
    QMetaObject::invokeMethod(&tab, "onSearchSubmit", Qt::DirectConnection);
    check(popularCalls.size() == 1 && popularCalls.last().query == QStringLiteral("test"),
          "submitting search requests top results");
    check(searchCalls.size() == 1 && searchCalls.last().offset == 0
              && searchCalls.last().limit == 20
              && searchCalls.last().query == QStringLiteral("test"),
          "submitting search requests the first 20-result page");
    const quint64 firstRequestId = searchCalls.last().requestId;
    emit backend.mostPopularResult(popularResult(firstRequestId));
    emit backend.searchResult(searchResult(firstRequestId, QStringLiteral("test"),
                                           0, 45, 5, 3));
    settle();
    check(tracks->topLevelItemCount() == 20
              && albums->topLevelItemCount() == 5
              && artists->topLevelItemCount() == 3,
          "first search page populates every result tab");

    tabs->setCurrentIndex(1);
    settle();
    check(loadMore->isVisible()
              && loadMore->text().contains(QStringLiteral("Load more")),
          "overflowing track results show a load-more button");
    check(searchCalls.size() == 1,
          "a long track page does not auto-load from the top");

    tracks->verticalScrollBar()->setValue(tracks->verticalScrollBar()->maximum());
    settle();
    check(searchCalls.size() == 2,
          "scrolling track results to the bottom loads the next page");
    if (searchCalls.size() == 2) {
        const SearchRequest &next = searchCalls.last();
        check(next.query == QStringLiteral("test") && next.offset == 20
                  && next.limit == 20,
              "next search page keeps query and advances offset");
    }
    check(loadMore->isVisible() && !loadMore->isEnabled()
              && loadMore->text().contains(QStringLiteral("Loading")),
          "load-more button shows a disabled loading state");

    emit backend.searchResult(searchResult(firstRequestId, QStringLiteral("test"),
                                           20, 45, 5, 3));
    settle();
    check(tracks->topLevelItemCount() == 40,
          "second search page appends tracks without duplicates");

    tracks->verticalScrollBar()->setValue(tracks->verticalScrollBar()->maximum());
    settle();
    check(searchCalls.size() == 3 && searchCalls.last().offset == 40,
          "scrolling again requests the final track page");
    emit backend.searchResult(searchResult(firstRequestId, QStringLiteral("test"),
                                           40, 45, 5, 3));
    settle();
    check(tracks->topLevelItemCount() == 45,
          "final track page completes the result list");
    check(!loadMore->isVisible(),
          "load-more button hides when the active category is exhausted");

    tabs->setCurrentIndex(2);
    settle();
    check(albums->topLevelItemCount() == 5 && !loadMore->isVisible(),
          "exhausted album tab does not offer load more");

    // Failed page keeps existing results and only retries when the button is clicked.
    box->setText(QStringLiteral("retry"));
    QMetaObject::invokeMethod(&tab, "onSearchSubmit", Qt::DirectConnection);
    const quint64 retryRequestId = searchCalls.last().requestId;
    emit backend.mostPopularResult(popularResult(retryRequestId));
    emit backend.searchResult(searchResult(retryRequestId, QStringLiteral("retry"),
                                           0, 45, 5, 3));
    settle();
    tabs->setCurrentIndex(1);
    settle();
    tracks->verticalScrollBar()->setValue(tracks->verticalScrollBar()->maximum());
    settle();
    const int callsBeforeFailure = searchCalls.size();
    check(searchCalls.last().offset == 20,
          "new query starts pagination from offset 20");
    emit backend.searchFailed(retryRequestId, QStringLiteral("search"),
                              QStringLiteral("network down"));
    settle();
    check(tracks->topLevelItemCount() == 20,
          "failed load-more preserves already-loaded results");
    check(loadMore->isVisible() && loadMore->isEnabled()
              && loadMore->text().contains(QStringLiteral("Retry")),
          "failed load-more shows an enabled retry button");
    check(searchCalls.size() == callsBeforeFailure,
          "failed load-more does not retry automatically");
    loadMore->click();
    settle();
    check(searchCalls.size() == callsBeforeFailure + 1
              && searchCalls.last().offset == 20
              && searchCalls.last().requestId == retryRequestId,
          "clicking retry resumes the failed page");
    emit backend.searchResult(searchResult(retryRequestId, QStringLiteral("retry"),
                                           20, 45, 5, 3));
    settle();
    check(tracks->topLevelItemCount() == 40,
          "retried page appends successfully");

    // A stale response from an old query must not overwrite a new search.
    const int callsBeforeNewSearch = searchCalls.size();
    box->setText(QStringLiteral("fresh"));
    QMetaObject::invokeMethod(&tab, "onSearchSubmit", Qt::DirectConnection);
    const quint64 freshRequestId = searchCalls.last().requestId;
    emit backend.mostPopularResult(popularResult(freshRequestId));
    emit backend.searchResult(searchResult(freshRequestId, QStringLiteral("fresh"),
                                           0, 2, 0, 0));
    emit backend.searchResult(searchResult(retryRequestId, QStringLiteral("retry"),
                                           40, 45, 5, 3));
    settle();
    check(tracks->topLevelItemCount() == 2,
          "stale response from the previous query is ignored");
    check(searchCalls.size() == callsBeforeNewSearch + 1,
          "new search clears pending pagination state");

    // Pasting a Qobuz album link opens it instead of starting a text search.
    QVector<QString> openedAlbums;
    QObject::connect(&tab, &SidePanel::SearchTab::albumSelected,
                     [&](const QString &albumId) { openedAlbums.append(albumId); });
    const int callsBeforeLink = searchCalls.size();
    box->setText(QStringLiteral("https://open.qobuz.com/album/link123?utm_source=copy"));
    QMetaObject::invokeMethod(&tab, "onSearchSubmit", Qt::DirectConnection);
    settle();
    check(openedAlbums.size() == 1 && openedAlbums.first() == QStringLiteral("link123"),
          "pasted Qobuz album link opens the album");
    check(searchCalls.size() == callsBeforeLink,
          "pasted album link does not start a text search");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("search_pagination_test: all checks passed\n");
    return 0;
}
