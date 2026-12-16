#pragma once

#include <QCache>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;

/// Shared album/artist artwork loader with an in-memory LRU cache, a
/// persistent HTTP disk cache, and request de-duplication.
class ArtworkCache : public QObject
{
    Q_OBJECT

public:
    static ArtworkCache &instance();

    /// Returns the cached artwork if available; null otherwise.
    QPixmap pixmap(const QString &url) const;

    /// Requests artwork, emitting loaded() or failed() for the URL.
    /// Concurrent requests for the same URL are coalesced.
    void request(const QString &url);

    void clearMemory();

signals:
    void loaded(const QString &url, const QPixmap &pixmap);
    void failed(const QString &url);

private:
    explicit ArtworkCache(QObject *parent = nullptr);
    void onReplyFinished(QNetworkReply *reply);

    QNetworkAccessManager *m_nam = nullptr;
    QCache<QString, QPixmap> m_memory;
    QSet<QString> m_pending;
};
