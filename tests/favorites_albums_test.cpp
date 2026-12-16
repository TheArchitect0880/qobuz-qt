#include "backend/qobuzbackend.hpp"
#include "util/clipboard.hpp"
#include "util/settings.hpp"
#include "view/favalbumsview.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QScrollBar>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeWidget>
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

QJsonArray albums(int first, int count)
{
    QJsonArray items;
    for (int i = 0; i < count; ++i) {
        const int id = first + i;
        items.append(QJsonObject{
            {"id", QString::number(id)},
            {"title", QStringLiteral("Album %1").arg(id)},
            {"artist", QJsonObject{{"id", 1}, {"name", QStringLiteral("Artist")}}},
            {"year", 2020},
            {"tracks_count", 10},
        });
    }
    return items;
}
}

// AlbumQueueHelper::request() is compiled into the view but never called by
// this test, which only exercises list reconstruction and scroll state.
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

quint64 QobuzBackend::getAlbum(const QString &, bool)
{
    return 0;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QTemporaryDir configDir;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, configDir.path());

    AppSettings::instance().setFavoriteAlbumsGridMode(false);
    AppSettings::instance().setFavoriteAlbumsSort(0);
    AppSettings::instance().setFavoriteAlbumsSortDescending(false);

    FavoriteAlbumsView view(nullptr, nullptr);
    view.resize(640, 300);
    int loadMoreRequests = 0;
    int lastOffset = -1;
    QObject::connect(&view, &FavoriteAlbumsView::loadMoreRequested, &view,
                     [&](int offset, int) {
        ++loadMoreRequests;
        lastOffset = offset;
    });
    view.show();
    settle();

    view.setPageResult(QJsonObject{
        {"offset", 0},
        {"total", 120},
        {"items", albums(0, 60)},
    });
    settle();

    auto *tree = view.findChild<QTreeWidget *>();
    QScrollBar *bar = tree ? tree->verticalScrollBar() : nullptr;
    check(tree != nullptr, "favorite albums list view is present");
    check(bar && bar->maximum() > 0, "long favorite albums list has a scrollbar");
    check(loadMoreRequests == 0,
          "long favorite albums page waits until the list is scrolled near the end");

    if (bar) {
        bar->setValue(qMin(5, bar->maximum()));
        settle();
        check(bar->value() == 5,
              "test scroll position was applied before loading the next page");
        view.setPageResult(QJsonObject{
            {"offset", 60},
            {"total", 120},
            {"items", albums(60, 10)},
        });
        settle();
        check(tree->topLevelItemCount() == 70,
              "loading more favorite albums appends the next page to the list");
        check(bar->value() == 5,
              "rebuilding the favorite albums list keeps the scroll position");
        bar->setValue(bar->maximum());
        settle();
        check(loadMoreRequests == 1 && lastOffset == 70,
              "scrolling the favorite albums list near the bottom requests the next page");
    }

    check(AlbumInfo::webUrl(QStringLiteral("abc123"))
              == QStringLiteral("https://open.qobuz.com/album/abc123"),
          "album ids produce the public Qobuz album URL");
    check(AlbumInfo::webUrl(QString()).isEmpty(),
          "an empty album id produces no URL");
    Clipboard::copyAlbumUrl(QStringLiteral("abc123"));
    check(QGuiApplication::clipboard()
              && QGuiApplication::clipboard()->text()
                  == QStringLiteral("https://open.qobuz.com/album/abc123"),
          "copying an album link writes the URL to the clipboard");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("favorites_albums_test: all checks passed\n");
    return 0;
}
