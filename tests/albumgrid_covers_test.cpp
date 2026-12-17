#include "view/albumgridview.hpp"
#include "util/artworkcache.hpp"

#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QListWidgetItem>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QUrl>
#include <cstdio>
#include <functional>

namespace
{
constexpr int AlbumIdRole     = Qt::UserRole + 10;
constexpr int CoverUrlRole    = Qt::UserRole + 12;
constexpr int CoverPixmapRole = Qt::UserRole + 13;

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

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 5000)
{
    if (predicate())
        return true;
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return predicate();
}

QByteArray makePng()
{
    QImage image(32, 32, QImage::Format_ARGB32);
    image.fill(QColor("#FFB232"));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

QJsonArray albumsWithCovers(int count, const QString &baseUrl)
{
    QJsonArray items;
    for (int i = 1; i <= count; ++i) {
        const QString coverUrl = baseUrl
            + QStringLiteral("/cover-%1.png").arg(i);
        items.append(QJsonObject{
            {"id", QString::number(i)},
            {"title", QStringLiteral("Album %1").arg(i)},
            {"artist", QJsonObject{{"id", 1}, {"name", QStringLiteral("Artist")}}},
            {"year", 2020},
            {"tracks_count", 10},
            {"image", QJsonObject{{"small", coverUrl}}},
        });
    }
    return items;
}

QListWidgetItem *albumItem(const AlbumGridView &grid, const QString &id)
{
    for (int i = 0; i < grid.count(); ++i) {
        QListWidgetItem *item = grid.item(i);
        if (item && item->data(AlbumIdRole).toString() == id)
            return item;
    }
    return nullptr;
}

int logicalCoverSide(const AlbumGridView &grid)
{
    const QSize cell = grid.gridSize().isValid()
        ? grid.gridSize() : QSize(184, 254);
    return qMax(1, cell.width() - 22);
}

QPixmap coverPixmap(const AlbumGridView &grid, const QString &id)
{
    QListWidgetItem *item = albumItem(grid, id);
    if (!item)
        return {};
    const QString url = item->data(CoverUrlRole).toString();
    return ArtworkCache::instance().thumbnail(
        url, logicalCoverSide(grid), grid.devicePixelRatioF());
}

int expectedCoverSide(const AlbumGridView &grid)
{
    return qMax(1, qRound(logicalCoverSide(grid)
                         * qMax<qreal>(1.0, grid.devicePixelRatioF())));
}
}

int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc, argv);

    const QByteArray png = makePng();
    QTcpServer server;
    check(server.listen(QHostAddress::LocalHost, 0),
          "local artwork server starts");
    QStringList requestedPaths;
    if (server.isListening()) {
        QObject::connect(&server, &QTcpServer::newConnection, &app, [&] {
            while (QTcpSocket *socket = server.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::readyRead, socket,
                                 [socket, png, &requestedPaths] {
                    QByteArray request = socket->property("request").toByteArray();
                    request += socket->readAll();
                    socket->setProperty("request", request);
                    if (request.contains("\r\n\r\n")) {
                        const QList<QByteArray> line = request.split(' ');
                        if (line.size() >= 2) {
                            requestedPaths.append(
                                QString::fromLatin1(line.at(1)));
                        }
                        const QByteArray response =
                            QByteArrayLiteral("HTTP/1.1 200 OK\r\n"
                                              "Content-Type: image/png\r\n"
                                              "Content-Length: ")
                            + QByteArray::number(png.size())
                            + QByteArrayLiteral("\r\nConnection: close\r\n\r\n")
                            + png;
                        socket->write(response);
                        socket->flush();
                        socket->disconnectFromHost();
                    }
                });
                QObject::connect(socket, &QTcpSocket::disconnected,
                                 socket, &QObject::deleteLater);
            }
        });
    }

    AlbumGridView grid;
    grid.resize(900, 450);
    grid.show();
    pump();

    const QString baseUrl = QStringLiteral("http://127.0.0.1:%1")
        .arg(server.serverPort());
    grid.setAlbums(albumsWithCovers(80, baseUrl));

    check(waitUntil([&] { return !coverPixmap(grid, QStringLiteral("1")).isNull(); }),
          "visible album cover loads asynchronously");
    check(requestedPaths.contains(QStringLiteral("/cover-1.png")),
          "visible cover is requested from the artwork server");
    check(!requestedPaths.contains(QStringLiteral("/cover-80.png")),
          "off-screen album covers are not requested up front");
    check(requestedPaths.size() < 40,
          "initial open only warms covers near the visible viewport");
    QListWidgetItem *firstItem = albumItem(grid, QStringLiteral("1"));
    check(firstItem && !firstItem->data(CoverPixmapRole).isValid(),
          "grid cards do not retain per-item pixmaps");
    check(ArtworkCache::instance().sourceCacheCostKb()
              <= ArtworkCache::kSourceCacheKb
          && ArtworkCache::instance().thumbnailCacheCostKb()
              <= ArtworkCache::kThumbnailCacheKb,
          "artwork memory caches stay within their byte budgets");

    const QPixmap first = coverPixmap(grid, QStringLiteral("1"));
    check(first.width() == expectedCoverSide(grid)
              && first.height() == expectedCoverSide(grid),
          "loaded cover is scaled to the card's sharp physical size");

    QScrollBar *bar = grid.verticalScrollBar();
    check(bar && bar->maximum() > 0, "cover grid with 80 albums scrolls");
    if (bar)
        bar->setValue(bar->maximum());
    pump();

    check(waitUntil([&] { return !coverPixmap(grid, QStringLiteral("80")).isNull(); }),
          "scrolling to the end loads the last album cover");
    check(requestedPaths.contains(QStringLiteral("/cover-80.png")),
          "far album cover is requested once it enters the prefetch range");
    QListWidgetItem *lastItem = albumItem(grid, QStringLiteral("80"));
    check(lastItem && !lastItem->data(CoverPixmapRole).isValid(),
          "scrolling does not attach thumbnail pixmaps to grid cards");
    check(ArtworkCache::instance().thumbnailCacheCostKb()
              <= ArtworkCache::kThumbnailCacheKb,
          "scrolling keeps thumbnail memory within the shared cache budget");

    // Resizing should rescale covers that remain visible to the new card size.
    grid.resize(600, 450);
    pump();
    const int resizedSide = expectedCoverSide(grid);
    check(waitUntil([&] {
        const QPixmap cover = coverPixmap(grid, QStringLiteral("80"));
        return !cover.isNull() && cover.width() == resizedSide
            && cover.height() == resizedSide;
    }, 2000), "visible covers rescale sharply after resizing settles");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("albumgrid_covers_test: all checks passed\n");
    return 0;
}
