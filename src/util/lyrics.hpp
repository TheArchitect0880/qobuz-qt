#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <algorithm>

namespace LyricsParser
{
struct Line {
    qint64 timeMs = -1;
    QString text;
};

struct Parsed {
    bool synced = false;
    QVector<Line> lines;
    QString plain;
};

inline qint64 parseTimestampTag(const QString &tag)
{
    const QString trimmed = tag.trimmed();
    const int colon = trimmed.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return -1;

    bool ok = false;
    const qint64 minutes = trimmed.left(colon).trimmed().toLongLong(&ok);
    if (!ok || minutes < 0)
        return -1;

    const QString secondsPart = trimmed.mid(colon + 1).trimmed();
    int fractionSeparator = -1;
    for (int i = 0; i < secondsPart.size(); ++i) {
        const QChar ch = secondsPart.at(i);
        if (ch == QLatin1Char('.') || ch == QLatin1Char(',')) {
            fractionSeparator = i;
            break;
        }
    }
    const QString secondsText = fractionSeparator >= 0
        ? secondsPart.left(fractionSeparator) : secondsPart;
    const QString fraction = fractionSeparator >= 0
        ? secondsPart.mid(fractionSeparator + 1) : QString();
    const qint64 seconds = secondsText.toLongLong(&ok);
    if (!ok || seconds < 0 || seconds >= 60 || fraction.size() > 3)
        return -1;
    for (const QChar ch : fraction) {
        if (!ch.isDigit())
            return -1;
    }

    qint64 millis = 0;
    if (!fraction.isEmpty()) {
        millis = fraction.toLongLong(&ok);
        if (!ok)
            return -1;
        if (fraction.size() == 1)
            millis *= 100;
        else if (fraction.size() == 2)
            millis *= 10;
    }
    return (minutes * 60 + seconds) * 1000 + millis;
}

inline Parsed parse(const QString &rawLyrics)
{
    Parsed parsed;
    QString normalized = rawLyrics;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    QVector<Line> timed;
    const QStringList sourceLines = normalized.split(QLatin1Char('\n'));
    for (const QString &rawLine : sourceLines) {
        QString rest = rawLine.trimmed();
        QVector<qint64> stamps;
        while (rest.startsWith(QLatin1Char('['))) {
            const int close = rest.indexOf(QLatin1Char(']'));
            if (close < 0)
                break;
            const qint64 timestamp = parseTimestampTag(rest.mid(1, close - 1));
            if (timestamp < 0) {
                stamps.clear();
                break;
            }
            stamps.append(timestamp);
            rest = rest.mid(close + 1).trimmed();
        }
        if (stamps.isEmpty())
            continue;
        const QString text = rest.trimmed();
        for (qint64 stamp : stamps)
            timed.append(Line{stamp, text});
    }

    if (!timed.isEmpty()) {
        std::stable_sort(timed.begin(), timed.end(),
                         [](const Line &a, const Line &b) {
            return a.timeMs < b.timeMs;
        });
        parsed.synced = true;
        parsed.lines = timed;
        return parsed;
    }

    QStringList plainLines = normalized.split(QLatin1Char('\n'));
    for (QString &line : plainLines) {
        while (line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('\t')))
            line.chop(1);
    }
    while (!plainLines.isEmpty() && plainLines.first().trimmed().isEmpty())
        plainLines.removeFirst();
    while (!plainLines.isEmpty() && plainLines.last().trimmed().isEmpty())
        plainLines.removeLast();
    parsed.plain = plainLines.join(QLatin1Char('\n'));
    return parsed;
}

inline int activeLine(const QVector<Line> &lines, qint64 positionMs)
{
    int active = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).timeMs < 0)
            continue;
        if (lines.at(i).timeMs > positionMs)
            break;
        active = i;
    }
    if (active >= 0 && lines.at(active).text.trimmed().isEmpty())
        return -1;
    return active;
}
}
