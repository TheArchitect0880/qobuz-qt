#pragma once

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace AlbumInfo
{
enum class Quality {
    Unknown = 0,
    Cd = 1,
    HiRes = 2,
};

inline bool isHiRes(const QJsonObject &album)
{
    return album["hires_streamable"].toBool()
        || album["hires"].toBool()
        || album["rights"].toObject()["hires_streamable"].toBool();
}

inline Quality quality(const QJsonObject &album)
{
    const QJsonObject audio = album["audio_info"].toObject();
    int bits = audio["maximum_bit_depth"].toInt();
    if (bits <= 0)
        bits = album["maximum_bit_depth"].toInt();
    double rate = audio["maximum_sampling_rate"].toDouble();
    if (rate <= 0.0)
        rate = album["maximum_sampling_rate"].toDouble();

    if (isHiRes(album) || bits > 16 || rate > 48.0)
        return Quality::HiRes;
    if (bits == 16 && rate > 0.0 && rate <= 48.0)
        return Quality::Cd;
    return Quality::Unknown;
}

inline QString year(const QJsonObject &album)
{
    QString date = album["release_date_original"].toString();
    if (date.isEmpty())
        date = album["dates"].toObject()["original"].toString();
    return date.left(4);
}

inline QString artistNameValue(const QJsonValue &value)
{
    if (value.isString())
        return value.toString();
    if (value.isObject()) {
        const QJsonObject obj = value.toObject();
        QString name = obj["display"].toString();
        if (name.isEmpty())
            name = obj["name"].toString();
        return name;
    }
    return {};
}

inline QString artistName(const QJsonObject &album)
{
    QString name = artistNameValue(album["artist"].toObject()["name"]);
    if (!name.isEmpty())
        return name;
    if (album["artist"].isString())
        return album["artist"].toString();

    const QJsonArray artists = album["artists"].toArray();
    QStringList mainArtists;
    QString firstArtist;
    for (const QJsonValue &value : artists) {
        const QJsonObject artist = value.toObject();
        const QString artistName = artistNameValue(artist["name"]);
        if (artistName.isEmpty())
            continue;
        if (firstArtist.isEmpty())
            firstArtist = artistName;
        bool isMain = false;
        for (const QJsonValue &role : artist["roles"].toArray()) {
            if (role.toString().compare(QStringLiteral("main-artist"),
                                        Qt::CaseInsensitive) == 0) {
                isMain = true;
                break;
            }
        }
        if (isMain && !mainArtists.contains(artistName))
            mainArtists.append(artistName);
    }
    if (!mainArtists.isEmpty())
        return mainArtists.join(QStringLiteral(", "));
    return firstArtist;
}

inline qint64 artistId(const QJsonObject &album)
{
    const QJsonObject artist = album["artist"].toObject();
    qint64 id = static_cast<qint64>(artist["id"].toDouble());
    if (id > 0)
        return id;

    qint64 firstId = 0;
    for (const QJsonValue &value : album["artists"].toArray()) {
        const QJsonObject entry = value.toObject();
        const qint64 entryId = static_cast<qint64>(entry["id"].toDouble());
        if (entryId <= 0)
            continue;
        if (firstId <= 0)
            firstId = entryId;
        for (const QJsonValue &role : entry["roles"].toArray()) {
            if (role.toString().compare(QStringLiteral("main-artist"),
                                        Qt::CaseInsensitive) == 0)
                return entryId;
        }
    }
    return firstId;
}

inline QString coverUrl(const QJsonObject &album)
{
    const QJsonObject image = album["image"].toObject();
    QString url = image["small"].toString();
    if (url.isEmpty())
        url = image["thumbnail"].toString();
    if (url.isEmpty())
        url = image["large"].toString();
    return url;
}

inline QString title(const QJsonObject &album)
{
    const QString base = album["title"].toString();
    const QString version = album["version"].toString().trimmed();
    return version.isEmpty()
        ? base
        : base + QStringLiteral(" (") + version + QLatin1Char(')');
}

inline bool isExplicit(const QJsonObject &album)
{
    if (album["parental_warning"].toBool(false))
        return true;
    const QString combined = album["title"].toString() + QLatin1Char(' ')
        + album["version"].toString();
    return combined.contains(QStringLiteral("explicit"), Qt::CaseInsensitive);
}

inline QString displayTitle(const QJsonObject &album)
{
    const QString value = title(album);
    if (!isExplicit(album)
        || value.contains(QStringLiteral("explicit"), Qt::CaseInsensitive))
        return value;
    return value + QStringLiteral(" [")
        + QCoreApplication::translate("AlbumInfo", "Explicit")
        + QLatin1Char(']');
}

inline QString webUrl(const QString &albumId)
{
    const QString id = albumId.trimmed();
    if (id.isEmpty())
        return {};
    return QStringLiteral("https://open.qobuz.com/album/")
        + QString::fromLatin1(QUrl::toPercentEncoding(id));
}

/// Extracts an album ID from an open/play.qobuz.com album link pasted into
/// search. Returns an empty string when the text is not an album URL.
inline QString albumIdFromUrl(const QString &text)
{
    QString raw = text.trimmed();
    if (raw.isEmpty() || raw.contains(QLatin1Char(' ')))
        return {};
    if (!raw.contains(QStringLiteral("://")))
        raw.prepend(QStringLiteral("https://"));
    const QUrl url(raw, QUrl::StrictMode);
    if (!url.isValid())
        return {};
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("https") && scheme != QStringLiteral("http"))
        return {};
    const QString host = url.host().toLower();
    if (host != QStringLiteral("open.qobuz.com")
        && host != QStringLiteral("play.qobuz.com"))
        return {};
    const QStringList segments = url.path(QUrl::FullyEncoded)
        .split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (segments.size() < 2
        || segments.at(0).compare(QStringLiteral("album"), Qt::CaseInsensitive) != 0)
        return {};
    const QString id = QUrl::fromPercentEncoding(segments.at(1).toUtf8()).trimmed();
    if (id.isEmpty() || id.contains(QLatin1Char('/')) || id.contains(QLatin1Char(' ')))
        return {};
    return id;
}

inline QJsonArray awards(const QJsonObject &album)
{
    return album["awards"].toArray();
}

inline QString awardId(const QJsonObject &award)
{
    QJsonValue value = award["award_id"];
    if (value.isUndefined() || value.isNull())
        value = award["id"];
    if (value.isString())
        return value.toString();
    if (value.isDouble())
        return QString::number(static_cast<qint64>(value.toDouble()));
    return {};
}

inline QString awardName(const QJsonObject &award)
{
    QString name = award["name"].toString();
    if (name.isEmpty())
        name = award["award_name"].toString();
    return name.trimmed();
}

inline QString awardPublication(const QJsonObject &award)
{
    QString publication = award["publication_name"].toString();
    if (publication.isEmpty()) {
        const QJsonValue value = award["publication"];
        if (value.isObject())
            publication = value.toObject()["name"].toString();
        else if (value.isString())
            publication = value.toString();
    }
    return publication.trimmed();
}

inline QString awardDisplay(const QJsonObject &award)
{
    const QString name = awardName(award);
    const QString publication = awardPublication(award);
    if (name.isEmpty())
        return publication;
    if (publication.isEmpty()
        || name.contains(publication, Qt::CaseInsensitive))
        return name;
    return publication + QStringLiteral(": ") + name;
}
}
