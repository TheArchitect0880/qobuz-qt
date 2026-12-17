#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QString>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;
class QThreadPool;

/// Shared album/artist artwork loader with bounded source and thumbnail LRU
/// caches, a persistent HTTP disk cache, and request de-duplication.
class ArtworkCache : public QObject
{
    Q_OBJECT

public:
    static constexpr int kSourceCacheKb = 64 * 1024;
    static constexpr int kThumbnailCacheKb = 24 * 1024;

    static ArtworkCache &instance();

    /// Returns the cached full-size artwork if available; null otherwise.
    QPixmap pixmap(const QString &url) const;

    /// Returns a cached square thumbnail for a card of logicalSize pixels at
    /// the given device pixel ratio; null when it has not been produced yet.
    QPixmap thumbnail(const QString &url, int logicalSize, qreal dpr = 1.0) const;

    /// Requests artwork, emitting loaded() or failed() for the URL.
    /// Concurrent requests for the same URL are coalesced.
    void request(const QString &url);

    /// Requests a square thumbnail, producing it off the UI thread. Concurrent
    /// requests for the same URL/size/DPR are coalesced.
    void requestThumbnail(const QString &url, int logicalSize, qreal dpr = 1.0);

    bool hasSource(const QString &url) const;

    void clearMemory();

    int sourceCacheCostKb() const { return m_memory.totalCost(); }
    int thumbnailCacheCostKb() const { return m_thumbnails.totalCost(); }

signals:
    void loaded(const QString &url, const QPixmap &pixmap);
    void thumbnailLoaded(const QString &url, int logicalSize, qreal dpr,
                         const QPixmap &pixmap);
    void failed(const QString &url);

private:
    struct ThumbnailRequest {
        QString key;
        int logicalSize = 0;
        int physicalSize = 0;
        qreal dpr = 1.0;
    };

    explicit ArtworkCache(QObject *parent = nullptr);
    void onReplyFinished(QNetworkReply *reply);
    void scheduleScale(const QString &url, const QImage &source,
                       const QVector<ThumbnailRequest> &requests);

    QNetworkAccessManager *m_nam = nullptr;
    QThreadPool *m_decodePool = nullptr;
    QCache<QString, QImage> m_memory;
    QCache<QString, QPixmap> m_thumbnails;
    QSet<QString> m_pending;
    QSet<QString> m_pendingThumbnailKeys;
    QHash<QString, QVector<ThumbnailRequest>> m_pendingThumbnails;
};
