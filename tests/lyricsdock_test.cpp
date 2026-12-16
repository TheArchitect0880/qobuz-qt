#include "backend/qobuzbackend.hpp"
#include "view/context/lyricsview.hpp"
#include "view/lyricsdock.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QJsonObject>
#include <cstdio>

namespace
{
int failures = 0;
int lyricRequests = 0;
qint64 lastRequestedTrack = 0;
quint64 nextRequestId = 1;
quint64 lastSeekMs = 0;
quint64 currentPositionMs = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

void pump()
{
    for (int i = 0; i < 4; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

QJsonObject track(qint64 id, const QString &title)
{
    return QJsonObject{
        {"id", id},
        {"title", title},
        {"performer", QJsonObject{{"name", QStringLiteral("Artist")}}},
    };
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

quint64 QobuzBackend::getTrackLyrics(qint64 trackId)
{
    ++lyricRequests;
    lastRequestedTrack = trackId;
    return nextRequestId++;
}

quint64 QobuzBackend::position() const
{
    return 0;
}

void QobuzBackend::seekMs(quint64 positionMs)
{
    lastSeekMs = positionMs;
}

quint64 QobuzBackend::positionMs() const
{
    return currentPositionMs;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    QobuzBackend backend;
    LyricsDock dock(&backend);
    dock.resize(360, 420);
    LyricsView *view = dock.findChild<LyricsView *>();
    check(view != nullptr, "lyrics dock contains a lyrics view");

    emit backend.trackChanged(track(42, QStringLiteral("Song one")));
    pump();
    check(lyricRequests == 0,
          "hidden lyrics dock does not fetch lyrics");

    dock.show();
    pump();
    check(lyricRequests == 1 && lastRequestedTrack == 42,
          "showing the lyrics dock fetches the current track");
    const quint64 firstRequest = nextRequestId - 1;

    emit backend.trackLyricsLoaded(
        42,
        QStringLiteral("[00:01.00]Line one\n[00:05.00]Line two"),
        firstRequest);
    pump();
    check(view && view->isSynced() && view->lineCount() == 2,
          "loaded synced lyrics render in the dock");
    currentPositionMs = 6250;
    emit backend.positionChanged(6, 30);
    pump();
    check(view && view->activeLineIndex() == 1,
          "playback position updates the highlighted lyric line");
    emit view->seekRequested(5250);
    pump();
    check(lastSeekMs == 5250,
          "clicking a synced lyric seeks to its start position in milliseconds");

    dock.hide();
    pump();
    emit backend.trackChanged(track(43, QStringLiteral("Song two")));
    pump();
    check(lyricRequests == 1,
          "track changes while the lyrics dock is hidden do not fetch lyrics");

    dock.show();
    pump();
    check(lyricRequests == 2 && lastRequestedTrack == 43,
          "showing the dock fetches lyrics for the new track");
    const quint64 secondRequest = nextRequestId - 1;
    emit backend.trackLyricsLoaded(
        43,
        QStringLiteral("Old response"),
        firstRequest);
    pump();
    check(view && view->lineCount() == 0,
          "stale lyric responses are ignored");
    emit backend.trackLyricsLoaded(
        43,
        QStringLiteral("Plain lyric line"),
        secondRequest);
    pump();
    check(view && !view->isSynced() && view->lineCount() == 1,
          "current plain lyrics are displayed");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("lyricsdock_test: all checks passed\n");
    return 0;
}
