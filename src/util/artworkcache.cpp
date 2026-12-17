#include "artworkcache.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFutureWatcher>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>

namespace
{
constexpr int kDiskCacheBytes = 200 * 1024 * 1024;
constexpr int kMaxStoredDimension = 1024;
constexpr int kRequestTimeoutMs = 20000;
constexpr int kMaxPendingThumbnailsPerUrl = 4;

qreal normalizedDpr(qreal dpr)
{
    return qMax<qreal>(1.0, dpr);
}

int physicalThumbnailSize(int logicalSize, qreal dpr)
{
    return qMax(1, qRound(qMax(1, logicalSize) * normalizedDpr(dpr)));
}

QString thumbnailKey(const QString &url, int logicalSize, qreal dpr)
{
    return url + QChar(0x1f) + QString::number(qMax(1, logicalSize))
        + QChar(0x1f) + QString::number(qRound(normalizedDpr(dpr) * 100.0));
}

QImage makeSquareThumbnail(const QImage &source, int size)
{
    QImage out(qMax(1, size), qMax(1, size), QImage::Format_ARGB32_Premultiplied);
    out.fill(QColor("#1a1a1a"));
    if (source.isNull() || size <= 0)
        return out;
    const QImage scaled = source.scaled(size, size, Qt::KeepAspectRatioByExpanding,
                                        Qt::SmoothTransformation);
    QPainter painter(&out);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage((size - scaled.width()) / 2,
                      (size - scaled.height()) / 2, scaled);
    return out;
}

struct ThumbnailOutput {
    QString key;
    int logicalSize = 0;
    qreal dpr = 1.0;
    QImage image;
};

struct DecodedArtwork {
    QImage source;
    QVector<ThumbnailOutput> thumbs;
};

int pixmapCostKb(int width, int height)
{
    return static_cast<int>(qMax<qint64>(
        1, (static_cast<qint64>(width) * height * 4) / 1024));
}
}

ArtworkCache &ArtworkCache::instance()
{
    static ArtworkCache *cache = nullptr;
    if (!cache)
        cache = new ArtworkCache(QCoreApplication::instance());
    return *cache;
}

ArtworkCache::ArtworkCache(QObject *parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
{
    m_memory.setMaxCost(kSourceCacheKb);
    m_thumbnails.setMaxCost(kThumbnailCacheKb);

    // Limit concurrent decodes so fast scrolling through many covers cannot
    // spike CPU and transient image memory.
    m_decodePool = new QThreadPool(this);
    const int ideal = QThread::idealThreadCount();
    m_decodePool->setMaxThreadCount(qBound(1, ideal > 0 ? ideal / 2 : 1, 2));
    m_decodePool->setExpiryTimeout(30000);

    auto *diskCache = new QNetworkDiskCache(this);
    QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (cacheDir.isEmpty())
        cacheDir = QDir::tempPath() + QStringLiteral("/qobuz-qt");
    cacheDir += QStringLiteral("/artwork");
    QDir().mkpath(cacheDir);
    diskCache->setCacheDirectory(cacheDir);
    diskCache->setMaximumCacheSize(kDiskCacheBytes);
    m_nam->setCache(diskCache);

    connect(m_nam, &QNetworkAccessManager::finished,
            this, &ArtworkCache::onReplyFinished);
}

QPixmap ArtworkCache::pixmap(const QString &url) const
{
    const QString key = url.trimmed();
    if (key.isEmpty())
        return {};
    if (const QImage *cached = m_memory.object(key))
        return QPixmap::fromImage(*cached);
    return {};
}

QPixmap ArtworkCache::thumbnail(const QString &url, int logicalSize, qreal dpr) const
{
    const QString key = url.trimmed();
    if (key.isEmpty() || logicalSize <= 0)
        return {};
    if (const QPixmap *cached =
            m_thumbnails.object(thumbnailKey(key, logicalSize, dpr)))
        return *cached;
    return {};
}

bool ArtworkCache::hasSource(const QString &url) const
{
    const QString key = url.trimmed();
    return !key.isEmpty() && m_memory.object(key) != nullptr;
}

void ArtworkCache::request(const QString &url)
{
    const QString key = url.trimmed();
    if (key.isEmpty())
        return;

    if (const QImage *cached = m_memory.object(key)) {
        const QPixmap copy = QPixmap::fromImage(*cached);
        QTimer::singleShot(0, this, [this, key, copy] { emit loaded(key, copy); });
        return;
    }
    if (m_pending.contains(key))
        return;

    m_pending.insert(key);
    QNetworkRequest request{QUrl(key)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                         QNetworkRequest::PreferCache);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Mozilla/5.0"));
    request.setTransferTimeout(kRequestTimeoutMs);

    QNetworkReply *reply = m_nam->get(request);
    reply->setProperty("artworkUrl", key);
}

void ArtworkCache::requestThumbnail(const QString &url, int logicalSize, qreal dpr)
{
    const QString key = url.trimmed();
    if (key.isEmpty() || logicalSize <= 0)
        return;
    const qreal normDpr = normalizedDpr(dpr);
    const QString thumbKey = thumbnailKey(key, logicalSize, normDpr);
    if (m_thumbnails.object(thumbKey) || m_pendingThumbnailKeys.contains(thumbKey))
        return;

    ThumbnailRequest spec;
    spec.key = thumbKey;
    spec.logicalSize = qMax(1, logicalSize);
    spec.dpr = normDpr;
    spec.physicalSize = physicalThumbnailSize(logicalSize, normDpr);

    m_pendingThumbnailKeys.insert(thumbKey);
    if (const QImage *source = m_memory.object(key)) {
        scheduleScale(key, *source, QVector<ThumbnailRequest>{spec});
        return;
    }

    // Keep the most recent sizes requested while a network fetch is pending.
    QVector<ThumbnailRequest> &pending = m_pendingThumbnails[key];
    while (pending.size() >= kMaxPendingThumbnailsPerUrl) {
        m_pendingThumbnailKeys.remove(pending.takeFirst().key);
    }
    pending.append(spec);
    request(key);
}

void ArtworkCache::clearMemory()
{
    m_memory.clear();
    m_thumbnails.clear();
}

void ArtworkCache::onReplyFinished(QNetworkReply *reply)
{
    const QString url = reply->property("artworkUrl").toString();
    const auto error = reply->error();
    const QByteArray data = reply->readAll();
    reply->deleteLater();
    if (url.isEmpty())
        return;

    if (error != QNetworkReply::NoError || data.isEmpty()) {
        m_pending.remove(url);
        const QVector<ThumbnailRequest> pending = m_pendingThumbnails.take(url);
        for (const ThumbnailRequest &spec : pending)
            m_pendingThumbnailKeys.remove(spec.key);
        emit failed(url);
        return;
    }

    const QVector<ThumbnailRequest> specs = m_pendingThumbnails.take(url);
    QVector<QString> requestedKeys;
    requestedKeys.reserve(specs.size());
    for (const ThumbnailRequest &spec : specs)
        requestedKeys.append(spec.key);

    // Decode and downscale off the UI thread. Keep the URL pending until the
    // decode completes so scrolling cannot enqueue a duplicate network fetch.
    auto *watcher = new QFutureWatcher<DecodedArtwork>(this);
    connect(watcher, &QFutureWatcher<DecodedArtwork>::finished, this,
            [this, watcher, url, requestedKeys] {
        const DecodedArtwork result = watcher->result();
        watcher->deleteLater();
        m_pending.remove(url);
        if (result.source.isNull()) {
            for (const QString &key : requestedKeys)
                m_pendingThumbnailKeys.remove(key);
            const QVector<ThumbnailRequest> leftover = m_pendingThumbnails.take(url);
            for (const ThumbnailRequest &spec : leftover)
                m_pendingThumbnailKeys.remove(spec.key);
            emit failed(url);
            return;
        }

        const int cost = pixmapCostKb(result.source.width(), result.source.height());
        m_memory.insert(url, new QImage(result.source),
                        qMin(cost, kSourceCacheKb));

        for (const ThumbnailOutput &thumb : result.thumbs) {
            m_pendingThumbnailKeys.remove(thumb.key);
            if (thumb.image.isNull())
                continue;
            QPixmap pixmap = QPixmap::fromImage(thumb.image);
            pixmap.setDevicePixelRatio(thumb.dpr);
            const int thumbCost = pixmapCostKb(pixmap.width(), pixmap.height());
            m_thumbnails.insert(thumb.key, new QPixmap(pixmap),
                                qMin(thumbCost, kThumbnailCacheKb));
            emit thumbnailLoaded(url, thumb.logicalSize, thumb.dpr, pixmap);
        }

        emit loaded(url, QPixmap::fromImage(result.source));

        // New sizes requested while the decode was running.
        const QVector<ThumbnailRequest> leftover = m_pendingThumbnails.take(url);
        if (!leftover.isEmpty())
            scheduleScale(url, result.source, leftover);
    });
    watcher->setFuture(QtConcurrent::run(
        m_decodePool,
        [data, specs]() -> DecodedArtwork {
            DecodedArtwork result;
            QImage image;
            if (!image.loadFromData(data))
                return result;
            if (image.width() > kMaxStoredDimension || image.height() > kMaxStoredDimension) {
                image = image.scaled(kMaxStoredDimension, kMaxStoredDimension,
                                     Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            result.source = image;
            result.thumbs.reserve(specs.size());
            for (const ThumbnailRequest &spec : specs) {
                ThumbnailOutput out;
                out.key = spec.key;
                out.logicalSize = spec.logicalSize;
                out.dpr = spec.dpr;
                out.image = makeSquareThumbnail(image, spec.physicalSize);
                result.thumbs.append(out);
            }
            return result;
        }));
}

void ArtworkCache::scheduleScale(const QString &url, const QImage &source,
                                 const QVector<ThumbnailRequest> &requests)
{
    if (requests.isEmpty())
        return;
    auto *watcher = new QFutureWatcher<QVector<ThumbnailOutput>>(this);
    connect(watcher, &QFutureWatcher<QVector<ThumbnailOutput>>::finished, this,
            [this, watcher, url] {
        const QVector<ThumbnailOutput> outputs = watcher->result();
        watcher->deleteLater();
        for (const ThumbnailOutput &thumb : outputs) {
            m_pendingThumbnailKeys.remove(thumb.key);
            if (thumb.image.isNull())
                continue;
            QPixmap pixmap = QPixmap::fromImage(thumb.image);
            pixmap.setDevicePixelRatio(thumb.dpr);
            const int cost = pixmapCostKb(pixmap.width(), pixmap.height());
            m_thumbnails.insert(thumb.key, new QPixmap(pixmap),
                                qMin(cost, kThumbnailCacheKb));
            emit thumbnailLoaded(url, thumb.logicalSize, thumb.dpr, pixmap);
        }
    });
    watcher->setFuture(QtConcurrent::run(
        m_decodePool,
        [source, requests]() -> QVector<ThumbnailOutput> {
            QVector<ThumbnailOutput> outputs;
            outputs.reserve(requests.size());
            for (const ThumbnailRequest &spec : requests) {
                ThumbnailOutput out;
                out.key = spec.key;
                out.logicalSize = spec.logicalSize;
                out.dpr = spec.dpr;
                out.image = makeSquareThumbnail(source, spec.physicalSize);
                outputs.append(out);
            }
            return outputs;
        }));
}
