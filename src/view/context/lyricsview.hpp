#pragma once

#include "../../util/lyrics.hpp"

#include <QTextBrowser>
#include <QVector>

class QMouseEvent;

/// Read-only lyrics display with timed-line highlighting for LRC lyrics.
class LyricsView : public QTextBrowser
{
    Q_OBJECT

public:
    explicit LyricsView(QWidget *parent = nullptr);

    void showStatus(const QString &text, bool error = false);
    void setLyrics(const QString &lyrics);
    void setPositionMs(qint64 positionMs);

    bool isSynced() const { return m_synced; }
    int activeLineIndex() const { return m_activeLine; }
    int lineCount() const { return m_lines.size(); }

signals:
    void seekRequested(qint64 positionMs);

protected:
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    QVector<LyricsParser::Line> m_lines;
    bool m_synced = false;
    int m_activeLine = -1;
    qint64 m_positionMs = 0;

    void rebuildDocument();
    void applyActiveLine(bool scrollToLine);
    void scrollToLine(int index);
};
