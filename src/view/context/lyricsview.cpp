#include "lyricsview.hpp"

#include <QFont>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

LyricsView::LyricsView(QWidget *parent)
    : QTextBrowser(parent)
{
    setObjectName(QStringLiteral("lyricsView"));
    setReadOnly(true);
    setOpenExternalLinks(false);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setStyleSheet(QStringLiteral(
        "QTextBrowser#lyricsView { background: transparent; border: none; color: #bdbdbd; }"));
    document()->setDocumentMargin(8);
}

void LyricsView::showStatus(const QString &text, bool error)
{
    m_lines.clear();
    m_synced = false;
    m_activeLine = -1;
    setExtraSelections({});
    clear();

    QTextCursor cursor(document());
    QTextBlockFormat blockFormat;
    blockFormat.setAlignment(Qt::AlignCenter);
    blockFormat.setTopMargin(16);
    cursor.setBlockFormat(blockFormat);
    QTextCharFormat textFormat;
    textFormat.setForeground(QColor(error ? QStringLiteral("#d97777")
                                           : QStringLiteral("#999999")));
    cursor.insertText(text, textFormat);
    verticalScrollBar()->setValue(0);
}

void LyricsView::setLyrics(const QString &lyrics)
{
    if (lyrics.trimmed().isEmpty()) {
        showStatus(tr("No lyrics available for this track."));
        return;
    }

    const LyricsParser::Parsed parsed = LyricsParser::parse(lyrics);
    m_lines.clear();
    m_synced = parsed.synced;
    if (parsed.synced) {
        m_lines = parsed.lines;
    } else {
        for (const QString &line : parsed.plain.split(QLatin1Char('\n')))
            m_lines.append(LyricsParser::Line{-1, line});
    }
    if (m_lines.isEmpty()) {
        showStatus(tr("No lyrics available for this track."));
        return;
    }

    m_activeLine = -1;
    rebuildDocument();
    if (m_synced) {
        m_activeLine = LyricsParser::activeLine(m_lines, m_positionMs);
        applyActiveLine(true);
    } else {
        setExtraSelections({});
    }
    verticalScrollBar()->setValue(0);
    if (m_synced && m_activeLine >= 0)
        scrollToLine(m_activeLine);
}

void LyricsView::rebuildDocument()
{
    clear();
    QTextCursor cursor(document());
    cursor.beginEditBlock();

    QTextBlockFormat blockFormat;
    blockFormat.setBottomMargin(m_synced ? 4 : 6);
    blockFormat.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
    QTextCharFormat textFormat;
    textFormat.setForeground(QColor(QStringLiteral("#bdbdbd")));

    for (int i = 0; i < m_lines.size(); ++i) {
        if (i == 0)
            cursor.setBlockFormat(blockFormat);
        else
            cursor.insertBlock(blockFormat);
        const QString text = m_lines.at(i).text.trimmed().isEmpty()
            ? QStringLiteral(" ") : m_lines.at(i).text;
        cursor.insertText(text, textFormat);
    }
    cursor.endEditBlock();
}

void LyricsView::setPositionMs(qint64 positionMs)
{
    m_positionMs = positionMs;
    if (!m_synced)
        return;
    const int active = LyricsParser::activeLine(m_lines, positionMs);
    if (active == m_activeLine) {
        if (isVisible())
            scrollToLine(active);
        return;
    }
    m_activeLine = active;
    applyActiveLine(isVisible());
}

void LyricsView::applyActiveLine(bool scrollToLineActive)
{
    QList<QTextEdit::ExtraSelection> selections;
    if (m_synced && m_activeLine >= 0) {
        const QTextBlock block = document()->findBlockByNumber(m_activeLine);
        if (block.isValid()) {
            QTextCursor cursor(block);
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            QTextEdit::ExtraSelection selection;
            selection.cursor = cursor;
            selection.format.setForeground(QColor(QStringLiteral("#FFD27A")));
            selection.format.setBackground(QColor(QStringLiteral("#2b2415")));
            selection.format.setFontWeight(QFont::DemiBold);
            selection.format.setProperty(QTextFormat::FullWidthSelection, true);
            selections.append(selection);
        }
    }
    setExtraSelections(selections);
    if (scrollToLineActive && m_activeLine >= 0)
        scrollToLine(m_activeLine);
}

void LyricsView::scrollToLine(int index)
{
    if (!isVisible() || viewport()->height() <= 0)
        return;
    const QTextBlock block = document()->findBlockByNumber(index);
    if (!block.isValid())
        return;
    QScrollBar *bar = verticalScrollBar();
    if (!bar)
        return;
    const QRect rect = cursorRect(QTextCursor(block));
    const int delta = rect.center().y() - viewport()->height() / 2;
    if (qAbs(delta) > rect.height() / 2)
        bar->setValue(qBound(bar->minimum(), bar->value() + delta, bar->maximum()));
}

void LyricsView::mouseReleaseEvent(QMouseEvent *event)
{
    QTextBrowser::mouseReleaseEvent(event);
    if (!m_synced || event->button() != Qt::LeftButton)
        return;
    if (textCursor().hasSelection())
        return;
    const QTextCursor cursor = cursorForPosition(event->position().toPoint());
    const int index = cursor.blockNumber();
    if (index < 0 || index >= m_lines.size())
        return;
    const LyricsParser::Line &line = m_lines.at(index);
    if (line.timeMs >= 0 && !line.text.trimmed().isEmpty())
        emit seekRequested(line.timeMs);
}
