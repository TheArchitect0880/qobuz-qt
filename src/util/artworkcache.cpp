#include "artworkcache.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

namespace
{
constexpr int kMemoryCacheKb = 64 * 1024;
constexpr int kDiskCacheBytes = 200 * 1024 * 1024;
constexpr int kMaxStoredDimension = 1024;
constexpr int kRequestTimeoutMs = 20000;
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
    m_memory.setMaxCost(kMemoryCacheKb);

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
    if (const QPixmap *cached = m_memory.object(key))
        return *cached;
    return {};
}

void ArtworkCache::request(const QString &url)
{
    const QString key = url.trimmed();
    if (key.isEmpty())
        return;

    if (const QPixmap *cached = m_memory.object(key)) {
        const QPixmap copy = *cached;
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

void ArtworkCache::clearMemory()
{
    m_memory.clear();
}

void ArtworkCache::onReplyFinished(QNetworkReply *reply)
{
    reply->deleteLater();
    const QString url = reply->property("artworkUrl").toString();
    if (url.isEmpty())
        return;
    m_pending.remove(url);

    if (reply->error() != QNetworkReply::NoError) {
        emit failed(url);
        return;
    }

    QImage image;
    if (!image.loadFromData(reply->readAll())) {
        emit failed(url);
        return;
    }
    if (image.width() > kMaxStoredDimension || image.height() > kMaxStoredDimension)
        image = image.scaled(kMaxStoredDimension, kMaxStoredDimension,
                             Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QPixmap pixmap = QPixmap::fromImage(image);
    const qint64 costKb = qMax<qint64>(
        1, (static_cast<qint64>(pixmap.width()) * pixmap.height() * 4) / 1024);
    m_memory.insert(url, new QPixmap(pixmap), static_cast<int>(qMin<qint64>(costKb, kMemoryCacheKb)));
    emit loaded(url, pixmap);
}
