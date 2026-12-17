#include "util/lyrics.hpp"
#include "view/context/lyricsview.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QMouseEvent>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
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
    for (int i = 0; i < 4; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    const LyricsParser::Parsed synced = LyricsParser::parse(QStringLiteral(
        "[00:01.00]First line\r\n[00:02.50]Second line\n[00:09.00]"));
    check(synced.synced, "LRC timestamps are detected as synced lyrics");
    check(synced.lines.size() == 3, "all timed lines are parsed");
    check(synced.lines.at(0).timeMs == 1000
              && synced.lines.at(0).text == QStringLiteral("First line"),
          "centisecond LRC timestamps parse to milliseconds");
    check(synced.lines.at(1).timeMs == 2500
              && synced.lines.at(1).text == QStringLiteral("Second line"),
          "CRLF and second timed line parse correctly");
    check(LyricsParser::activeLine(synced.lines, 500) == -1,
          "no line is active before the first timestamp");
    check(LyricsParser::activeLine(synced.lines, 1000) == 0,
          "lyric line activates at its timestamp");
    check(LyricsParser::activeLine(synced.lines, 2499) == 0,
          "lyric line stays active until the next timestamp");
    check(LyricsParser::activeLine(synced.lines, 2500) == 1,
          "next lyric line activates at its timestamp");
    check(LyricsParser::activeLine(synced.lines, 9000) == -1,
          "blank clear marker removes active line highlighting");

    const LyricsParser::Parsed bracketText = LyricsParser::parse(
        QStringLiteral("[00:05.00][Chorus] Hello"));
    check(bracketText.synced && bracketText.lines.size() == 1
              && bracketText.lines.first().timeMs == 5000
              && bracketText.lines.first().text == QStringLiteral("[Chorus] Hello"),
          "non-timestamp brackets remain lyric text after a valid timestamp");

    const LyricsParser::Parsed plain = LyricsParser::parse(
        QStringLiteral("\nVerse one\n\nVerse two\n"));
    check(!plain.synced, "plain lyrics are not marked as synced");
    check(plain.plain == QStringLiteral("Verse one\n\nVerse two"),
          "plain lyrics preserve verse breaks and trim outer blanks");

    const LyricsParser::Parsed repeated = LyricsParser::parse(
        QStringLiteral("[00:05.25][00:09.5]Chorus\n[00:03]Intro"));
    check(repeated.lines.size() == 3,
          "multiple timestamps on one line expand into timed entries");
    check(repeated.lines.at(0).timeMs == 3000
              && repeated.lines.at(0).text == QStringLiteral("Intro"),
          "timed entries are sorted by timestamp");
    check(repeated.lines.at(2).timeMs == 9500
              && repeated.lines.at(2).text == QStringLiteral("Chorus"),
          "single-digit fractions use tenths of a second");

    LyricsView view;
    view.resize(320, 180);
    view.show();
    pump();
    view.setLyrics(QStringLiteral(
        "[00:01.00]Line one\n[00:05.00]Line two\n[00:10.00]Line three"));
    check(view.isSynced() && view.lineCount() == 3,
          "lyrics view renders timed lines");
    view.setPositionMs(6000);
    pump();
    check(view.activeLineIndex() == 1,
          "position updates select the active timed line");
    view.setPositionMs(11000);
    pump();
    check(view.activeLineIndex() == 2,
          "seeking forward updates the active timed line");
    view.setPositionMs(0);
    pump();
    check(view.activeLineIndex() == -1,
          "seeking before the first line clears the active line");

    qint64 requestedSeekMs = -1;
    QObject::connect(&view, &LyricsView::seekRequested,
                     [&](qint64 positionMs) { requestedSeekMs = positionMs; });
    const QTextBlock secondBlock = view.document()->findBlockByNumber(1);
    const QPoint clickPos = view.cursorRect(QTextCursor(secondBlock)).center();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(clickPos),
                      QPointF(view.viewport()->mapToGlobal(clickPos)),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(clickPos),
                        QPointF(view.viewport()->mapToGlobal(clickPos)),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &press);
    QCoreApplication::sendEvent(view.viewport(), &release);
    pump();
    check(requestedSeekMs == 5000,
          "clicking a synced lyric requests a seek to its start time");

    requestedSeekMs = -1;
    view.setLyrics(QStringLiteral("Plain lyrics\nSecond line"));
    check(!view.isSynced() && view.lineCount() == 2,
          "plain lyrics display as non-synced lines");
    view.setPositionMs(6000);
    check(view.activeLineIndex() == -1,
          "plain lyrics do not highlight timed lines");
    const QTextBlock plainBlock = view.document()->findBlockByNumber(1);
    const QPoint plainClick = view.cursorRect(QTextCursor(plainBlock)).center();
    QMouseEvent plainPress(QEvent::MouseButtonPress, QPointF(plainClick),
                           QPointF(view.viewport()->mapToGlobal(plainClick)),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent plainRelease(QEvent::MouseButtonRelease, QPointF(plainClick),
                             QPointF(view.viewport()->mapToGlobal(plainClick)),
                             Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &plainPress);
    QCoreApplication::sendEvent(view.viewport(), &plainRelease);
    pump();
    check(requestedSeekMs == -1,
          "clicking plain lyrics does not seek");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("lyrics_test: all checks passed\n");
    return 0;
}
