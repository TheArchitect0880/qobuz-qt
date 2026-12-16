#include "util/pagination.hpp"
#include "view/favartistsview.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QPushButton>
#include <QScrollBar>
#include <QTreeWidget>
#include <QVector>
#include <cstdio>

namespace
{
int failures = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

void settle()
{
    for (int i = 0; i < 4; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
}

QJsonObject page(int offset, int total, int count)
{
    QJsonArray items;
    for (int i = 0; i < count; ++i) {
        items.append(QJsonObject{
            {"id", 1000 + offset + i},
            {"name", QStringLiteral("Artist %1").arg(offset + i)},
            {"albums_count", 3},
        });
    }
    return QJsonObject{
        {"offset", offset},
        {"total", total},
        {"items", items},
    };
}

struct Request
{
    int offset = -1;
    int limit = -1;
};
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    // A short page has no scrollbar; it must still pull the next page.
    {
        FavoriteArtistsView view;
        view.resize(640, 260);
        QVector<Request> requests;
        Request last;
        QObject::connect(&view, &FavoriteArtistsView::loadMoreRequested, &view,
                         [&](int offset, int limit) {
            requests.append({offset, limit});
            last = {offset, limit};
        });
        view.show();
        settle();
        view.setPageResult(page(0, 12, 2));
        settle();
        check(requests.size() == 1,
              "a short first page automatically requests more artists");
        check(last.offset == 2 && last.limit == 100,
              "automatic artist page request uses the next offset and page size");
    }

    // A page that overflows waits until the viewport reaches the bottom.
    {
        FavoriteArtistsView view;
        view.resize(640, 220);
        QVector<Request> requests;
        Request last;
        QObject::connect(&view, &FavoriteArtistsView::loadMoreRequested, &view,
                         [&](int offset, int limit) {
            requests.append({offset, limit});
            last = {offset, limit};
        });
        view.show();
        settle();
        view.setPageResult(page(0, 120, 60));
        settle();
        auto *tree = view.findChild<QTreeWidget *>();
        QScrollBar *bar = tree ? tree->verticalScrollBar() : nullptr;
        check(bar && bar->maximum() > 0,
              "the overflow artist page has a scrollbar");
        check(requests.isEmpty(),
              "a long artist page does not load more from the top");
        if (bar) {
            bar->setValue(bar->maximum());
            settle();
        }
        check(requests.size() == 1,
              "scrolling an artist page to the bottom loads the next page");
        check(last.offset == 60,
              "scroll-triggered artist request uses the end of the loaded page");
    }

    // A failure pauses automatic loading; the footer button retries it.
    {
        FavoriteArtistsView view;
        view.resize(640, 260);
        QVector<Request> requests;
        QObject::connect(&view, &FavoriteArtistsView::loadMoreRequested, &view,
                         [&](int offset, int limit) {
            requests.append({offset, limit});
        });
        view.show();
        settle();
        view.setPageResult(page(0, 12, 2));
        settle();
        check(requests.size() == 1, "short page requests more before failing");
        view.setLoadMoreError(QStringLiteral("network error"));
        settle();
        check(requests.size() == 1,
              "failed page load does not retry automatically");
        QPushButton *retry = nullptr;
        for (QPushButton *button : view.findChildren<QPushButton *>()) {
            if (button->isVisible() && button->text().contains(QStringLiteral("Retry"))) {
                retry = button;
                break;
            }
        }
        check(retry != nullptr, "failed load-more shows a Retry button");
        if (retry)
            retry->click();
        settle();
        check(requests.size() == 2 && requests.last().offset == 2,
              "clicking Retry resumes loading the failed page");
    }

    // Results received while hidden load once the page becomes visible.
    {
        FavoriteArtistsView view;
        view.resize(640, 260);
        int requests = 0;
        QObject::connect(&view, &FavoriteArtistsView::loadMoreRequested, &view,
                         [&](int, int) { ++requests; });
        view.setPageResult(page(0, 12, 2));
        settle();
        check(requests == 0,
              "a hidden favorites page does not start background pagination");
        view.show();
        settle();
        check(requests == 1,
              "showing a short favorites page starts automatic pagination");
    }

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("favorites_autoload_test: all checks passed\n");
    return 0;
}
