#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QtGlobal>

/// Formats the quality of the stream that is actually playing. The catalog's
/// maximum quality is only used as a fallback for events without stream data.
namespace PlaybackQuality
{
inline QString rateLabel(double rawRate)
{
    if (rawRate <= 0.0)
        return {};
    // file/url may report Hz (48000) or kHz (48.0), while catalog metadata
    // reports kHz. Normalize both to kHz.
    const double khz = rawRate >= 1000.0 ? rawRate / 1000.0 : rawRate;
    const double rounded = qRound(khz);
    const QString value = qAbs(khz - rounded) < 0.001
        ? QString::number(qRound(khz))
        : QString::number(khz, 'g', 4);
    return QStringLiteral("%1 kHz").arg(value);
}

inline bool isMp3(const QJsonObject &streamQuality)
{
    const int formatId = streamQuality["format_id"].toInt();
    const QString mime = streamQuality["mime_type"].toString().toLower();
    return formatId == 5 || mime.contains(QStringLiteral("mpeg"))
        || mime.contains(QStringLiteral("mp3"));
}

inline QString label(const QJsonObject &track,
                     const QJsonObject &streamQuality = {})
{
    if (!streamQuality.isEmpty()) {
        const int formatId = streamQuality["format_id"].toInt();
        if (isMp3(streamQuality))
            return QStringLiteral("MP3 · 320 kbps");

        int bits = streamQuality["bit_depth"].toInt();
        const QString rate = rateLabel(streamQuality["sampling_rate"].toDouble());
        if (bits <= 0 && formatId == 6)
            bits = 16;
        else if (bits <= 0 && (formatId == 7 || formatId == 27))
            bits = 24;

        if (bits > 0 && !rate.isEmpty())
            return QStringLiteral("%1-bit / %2").arg(bits).arg(rate);
        if (!rate.isEmpty())
            return rate;
        if (bits > 0)
            return QStringLiteral("%1-bit").arg(bits);
        if (formatId == 7 || formatId == 27)
            return QStringLiteral("Hi-Res");
        if (formatId == 6)
            return QStringLiteral("CD quality");
    }

    // Fallback for tracks emitted without actual stream metadata.
    const QJsonObject album = track["album"].toObject();
    int bits = track["maximum_bit_depth"].toInt();
    double rate = track["maximum_sampling_rate"].toDouble();
    if (bits <= 0)
        bits = album["maximum_bit_depth"].toInt();
    if (rate <= 0)
        rate = album["maximum_sampling_rate"].toDouble();
    const QString rateText = rateLabel(rate);
    if (bits > 0 && !rateText.isEmpty())
        return QStringLiteral("%1-bit / %2").arg(bits).arg(rateText);
    if (bits > 0)
        return QStringLiteral("%1-bit").arg(bits);
    return rateText;
}
}
