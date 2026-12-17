#include "lyricsdock.hpp"
#include "context/lyricsview.hpp"
#include "../backend/qobuzbackend.hpp"
#include "../util/album.hpp"

#include <QLabel>
#include <QVBoxLayout>
#include <QWidget>

LyricsDock::LyricsDock(QobuzBackend *backend, QWidget *parent)
    : QDockWidget(tr("Lyrics"), parent)
    , m_backend(backend)
{
    setObjectName(QStringLiteral("lyricsDock"));
    setFeatures(QDockWidget::DockWidgetMovable
                | QDockWidget::DockWidgetFloatable
                | QDockWidget::DockWidgetClosable);
    setMinimumWidth(220);

    auto *container = new QWidget(this);
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    m_trackLabel = new QLabel(tr("Nothing playing"), container);
    m_trackLabel->setWordWrap(true);
    m_trackLabel->setStyleSheet(QStringLiteral(
        "color: #dddddd; font-weight: 600; padding-bottom: 4px;"
        "border-bottom: 1px solid #2c2c2c;"));
    layout->addWidget(m_trackLabel);

    m_view = new LyricsView(container);
    m_view->showStatus(tr("Nothing playing."));
    layout->addWidget(m_view, 1);
    setWidget(container);

    connect(m_backend, &QobuzBackend::trackChanged,
            this, &LyricsDock::onTrackChanged);
    connect(m_backend, &QobuzBackend::positionChanged,
            this, &LyricsDock::onPositionChanged);
    connect(m_backend, &QobuzBackend::trackLyricsLoaded,
            this, &LyricsDock::onLyricsLoaded);
    connect(m_backend, &QobuzBackend::trackLyricsFailed,
            this, &LyricsDock::onLyricsFailed);
    connect(m_view, &LyricsView::seekRequested, this, [this](qint64 positionMs) {
        if (!m_backend)
            return;
        m_backend->seekMs(static_cast<quint64>(qMax<qint64>(0, positionMs)));
    });
    connect(this, &QDockWidget::visibilityChanged,
            this, &LyricsDock::onVisibilityChanged);
}

void LyricsDock::clear()
{
    m_currentTrack = {};
    m_cache.clear();
    m_requestId = 0;
    m_requestedTrackId = 0;
    m_trackLabel->setText(tr("Nothing playing"));
    m_view->showStatus(tr("Nothing playing."));
}

qint64 LyricsDock::currentTrackId() const
{
    return static_cast<qint64>(m_currentTrack["id"].toDouble());
}

void LyricsDock::updateTrackLabel()
{
    const qint64 trackId = currentTrackId();
    if (trackId <= 0) {
        m_trackLabel->setText(tr("Nothing playing"));
        return;
    }
    const QString title = m_currentTrack["title"].toString();
    QString artist = m_currentTrack["performer"].toObject()["name"].toString().trimmed();
    if (artist.isEmpty())
        artist = AlbumInfo::artistName(m_currentTrack["album"].toObject());
    if (title.isEmpty())
        m_trackLabel->setText(artist);
    else if (artist.isEmpty())
        m_trackLabel->setText(title);
    else
        m_trackLabel->setText(tr("%1 — %2").arg(title, artist));
}

void LyricsDock::onTrackChanged(const QJsonObject &track)
{
    m_currentTrack = track;
    updateTrackLabel();
    if (!isVisible())
        return;

    const qint64 trackId = currentTrackId();
    if (trackId <= 0) {
        m_requestId = 0;
        m_view->showStatus(tr("Nothing playing."));
        return;
    }
    const bool samePending = trackId == m_requestedTrackId && m_requestId != 0;
    if (!samePending)
        requestLyricsForTrack(trackId);
}

void LyricsDock::onPositionChanged(quint64 position, quint64 duration)
{
    Q_UNUSED(duration);
    if (isVisible()) {
        const quint64 positionMs = m_backend
            ? m_backend->positionMs()
            : position * 1000;
        m_view->setPositionMs(static_cast<qint64>(positionMs));
    }
}

void LyricsDock::onVisibilityChanged(bool visible)
{
    if (!visible)
        return;
    const qint64 trackId = currentTrackId();
    if (trackId <= 0) {
        m_view->showStatus(tr("Nothing playing."));
        return;
    }
    if (m_cache.contains(trackId)) {
        showCachedLyrics(trackId);
        return;
    }
    if (m_requestId != 0 && m_requestedTrackId == trackId)
        return;
    requestLyricsForTrack(trackId);
}

void LyricsDock::requestLyricsForTrack(qint64 trackId)
{
    m_requestedTrackId = trackId;
    if (m_cache.contains(trackId)) {
        m_requestId = 0;
        showCachedLyrics(trackId);
        return;
    }
    if (!m_backend)
        return;
    m_view->showStatus(tr("Loading lyrics…"));
    m_requestId = m_backend->getTrackLyrics(trackId);
}

void LyricsDock::showCachedLyrics(qint64 trackId)
{
    const QString lyrics = m_cache.value(trackId);
    if (lyrics.trimmed().isEmpty()) {
        m_view->showStatus(tr("No lyrics available for this track."));
        return;
    }
    m_view->setLyrics(lyrics);
    const quint64 positionMs = m_backend ? m_backend->positionMs() : 0;
    m_view->setPositionMs(static_cast<qint64>(positionMs));
}

void LyricsDock::onLyricsLoaded(qint64 trackId, const QString &lyrics, quint64 requestId)
{
    if (requestId == 0 || requestId != m_requestId)
        return;
    if (trackId != currentTrackId())
        return;
    m_requestId = 0;
    m_cache.insert(trackId, lyrics);
    if (isVisible())
        showCachedLyrics(trackId);
}

void LyricsDock::onLyricsFailed(qint64 trackId, const QString &error, quint64 requestId)
{
    if (requestId == 0 || requestId != m_requestId)
        return;
    if (!isVisible() || trackId != currentTrackId())
        return;
    m_requestId = 0;
    m_view->showStatus(tr("Couldn't load lyrics: %1").arg(error), true);
}
