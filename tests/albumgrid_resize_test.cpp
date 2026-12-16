#include "view/albumgridview.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QListWidgetItem>
#include <QScrollBar>
#include <QStandardPaths>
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

void pump()
{
    for (int i = 0; i < 8; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

QJsonArray albums(int count)
{
    QJsonArray items;
    for (int i = 0; i < count; ++i) {
        items.append(QJsonObject{
            {"id", QString::number(i + 1)},
            {"title", QStringLiteral("Album %1").arg(i + 1)},
            {"artist", QJsonObject{{"id", 1}, {"name", QStringLiteral("Artist")}}},
            {"year", 2020},
            {"tracks_count", 10},
        });
    }
    return items;
}

QSize expectedGridSize(const AlbumGridView &grid)
{
    const int width = grid.viewport()->width();
    const int columns = qMax(1, qRound(static_cast<double>(width) / 184));
    const int cellWidth = qMax(1, qMin(width / columns, 240));
    const int cover = qMax(1, cellWidth - 22);
    return QSize(cellWidth, cover + 70);
}

QListWidgetItem *albumItem(const AlbumGridView &grid, const QString &id)
{
    for (int i = 0; i < grid.count(); ++i) {
        QListWidgetItem *item = grid.item(i);
        if (item && item->data(Qt::UserRole + 10).toString() == id)
            return item;
    }
    return nullptr;
}
}

int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc, argv);

    AlbumGridView grid;
    grid.resize(900, 450);
    grid.show();
    pump();

    check(grid.verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOn,
          "album grid reserves a stable vertical scrollbar width");
    grid.setAlbums(albums(70));
    pump();
    check(grid.gridSize() == expectedGridSize(grid),
          "album card size follows the available viewport width");
    QScrollBar *bar = grid.verticalScrollBar();
    check(bar && bar->maximum() > 0, "long album grid has a scrollbar");

    bar->setValue(bar->maximum() / 2);
    pump();
    QListWidgetItem *anchorItem = nullptr;
    for (int i = 0; i < grid.count(); ++i) {
        QListWidgetItem *candidate = grid.item(i);
        if (!candidate)
            continue;
        if (grid.visualItemRect(candidate).intersects(grid.viewport()->rect())) {
            if (!anchorItem
                || grid.visualItemRect(candidate).top()
                    < grid.visualItemRect(anchorItem).top())
                anchorItem = candidate;
        }
    }
    check(anchorItem != nullptr, "a scrolled album grid has a top card");
    const QString anchorId = anchorItem
        ? anchorItem->data(Qt::UserRole + 10).toString() : QString();
    const int anchorOffset = anchorItem ? grid.visualItemRect(anchorItem).top() : 0;
    check(!anchorId.isEmpty(), "the top card has an album id");

    // Simulate a fast dock drag: many width changes with column boundaries
    // crossed and have the layout run between resize events.
    const int widths[] = {700, 640, 1120, 760, 520, 880, 730, 1010, 680};
    for (int width : widths) {
        grid.resize(width, 450);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    grid.resize(760, 450);
    pump();

    check(grid.gridSize() == expectedGridSize(grid),
          "album card size settles to the final width after rapid resizing");
    QListWidgetItem *anchorAfter = albumItem(grid, anchorId);
    check(anchorAfter
              && grid.visualItemRect(anchorAfter).top() == anchorOffset
              && grid.visualItemRect(anchorAfter).intersects(grid.viewport()->rect()),
          "rapid album grid resizing keeps the top album in place");

    // Keep the layout busy across many immediate width changes to catch
    // deferred relayout or scroll-restoration feedback loops.
    for (int i = 0; i < 120; ++i) {
        grid.resize(500 + (i % 9) * 67, 400 + (i % 3) * 20);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    }
    grid.resize(840, 480);
    pump();
    check(grid.gridSize() == expectedGridSize(grid),
          "album grid stays stable after repeated responsive relayouts");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("albumgrid_resize_test: all checks passed\n");
    return 0;
}
