#include "playbackcontroller.hpp"
#include "util/settings.hpp"

#include <QJsonArray>
#include <QTimer>

PlaybackController::PlaybackController(QobuzBackend *backend, PlayQueue *queue, QObject *parent)
    : QObject(parent)
    , m_backend(backend)
    , m_queue(queue)
{
    connect(m_backend, &QobuzBackend::playbackStarted,
            this, &PlaybackController::onPlaybackStarted);
    connect(m_backend, &QobuzBackend::playbackFinished,
            this, &PlaybackController::onPlaybackFinished);
    connect(m_backend, &QobuzBackend::prefetchReady,
            this, &PlaybackController::onPrefetchReady);
    connect(m_backend, &QobuzBackend::prefetchFailed,
            this, &PlaybackController::onPrefetchFailed);
    connect(m_backend, &QobuzBackend::trackChanged,
            this, &PlaybackController::onTrackChanged);
    connect(m_backend, &QobuzBackend::positionChanged,
            this, &PlaybackController::onPositionChanged);
    connect(m_backend, &QobuzBackend::dynamicSuggestionsLoaded,
            this, &PlaybackController::onDynamicSuggestionsLoaded);
    connect(m_queue, &PlayQueue::queueChanged,
            this, &PlaybackController::onQueueChanged);
}

void PlaybackController::playEntry(quint64 entryUid)
{
    beginPlay(entryUid);
}

void PlaybackController::playQueueStart()
{
    const quint64 uid = m_queue->startEntryUid();
    if (uid > 0)
        beginPlay(uid);
}

void PlaybackController::playNext()
{
    QueueEntry next;
    if (m_pending.active && m_queue->hasEntry(m_pending.entryUid))
        next = m_queue->peekEntryAfter(m_pending.entryUid);
    else
        next = m_queue->peekNextEntry();
    if (next.uid > 0)
        beginPlay(next.uid);
}

void PlaybackController::playPrevious()
{
    QueueEntry prev;
    if (m_pending.active && m_queue->hasEntry(m_pending.entryUid))
        prev = m_queue->peekEntryBefore(m_pending.entryUid);
    else
        prev = m_queue->peekPreviousEntry();
    if (prev.uid > 0)
        beginPlay(prev.uid);
}

void PlaybackController::togglePlayPause()
{
    const int state = m_backend->state();
    if (state == 1) {
        m_backend->pause();
        return;
    }
    if (state == 2) {
        m_backend->resume();
        return;
    }
    if (m_pending.active)
        return;

    const quint64 uid = m_queue->hasCurrent()
        ? m_queue->currentEntryUid()
        : m_queue->startEntryUid();
    if (uid > 0)
        beginPlay(uid);
}

void PlaybackController::stop()
{
    cancelPending();
    invalidatePrefetch(true);
    invalidateAutoplay();
    m_waitingForGapless = false;
    m_prefetchFailedEntryUid = 0;
    m_playingRequestId = 0;
    m_playingEntryUid = 0;
    m_backend->stop();
}

void PlaybackController::reloadPlaybackOptions()
{
    AppSettings &settings = AppSettings::instance();
    m_backend->setReplayGain(settings.replayGainEnabled());
    m_backend->setGapless(settings.gaplessEnabled());
    if (!settings.gaplessEnabled()) {
        invalidatePrefetch(true);
    } else {
        ensurePrefetch();
    }
}

void PlaybackController::restorePosition(quint64 entryUid, quint64 positionMs)
{
    m_restoreEntryUid = entryUid;
    m_restorePositionMs = entryUid > 0 ? positionMs : 0;
    if (entryUid == 0 || positionMs == 0) {
        m_restoreEntryUid = 0;
        m_restorePositionMs = 0;
    }
}

void PlaybackController::beginPlay(quint64 entryUid)
{
    const QJsonObject track = m_queue->trackForEntry(entryUid);
    if (track.isEmpty())
        return;
    const qint64 trackId = static_cast<qint64>(track["id"].toDouble());
    if (trackId <= 0)
        return;
    if (m_restoreEntryUid != 0 && entryUid != m_restoreEntryUid) {
        m_restoreEntryUid = 0;
        m_restorePositionMs = 0;
    }

    cancelPending();
    invalidatePrefetch(true);
    invalidateAutoplay();
    m_waitingForGapless = false;
    m_prefetchFailedEntryUid = 0;
    m_pendingRestoreSeekMs = 0;
    emit playbackRequested();

    const quint64 requestId = m_nextRequestId++;
    m_pending.active = true;
    m_pending.requestId = requestId;
    m_pending.entryUid = entryUid;
    m_pending.trackId = trackId;
    m_backend->playTrack(trackId, AppSettings::instance().preferredFormat(), requestId);
}

void PlaybackController::cancelPending()
{
    if (!m_pending.active)
        return;
    m_backend->cancelPlaybackRequest(m_pending.requestId);
    m_pending = {};
}

void PlaybackController::invalidatePrefetch(bool cancelBackend)
{
    const bool hadPrefetch = m_prefetchRequestId != 0 || m_prefetchReady;
    m_prefetchRequestId = 0;
    m_prefetchEntryUid = 0;
    m_prefetchReady = false;
    if (cancelBackend && hadPrefetch)
        m_backend->cancelPrefetch();
}

void PlaybackController::ensurePrefetch()
{
    if (m_waitingForGapless)
        return;

    const bool gapless = AppSettings::instance().gaplessEnabled();
    const bool activeEntryCurrent = m_playingEntryUid != 0
        && m_queue->hasCurrent()
        && m_queue->currentEntryUid() == m_playingEntryUid;
    if (!gapless || m_playingRequestId == 0 || m_pending.active || !activeEntryCurrent) {
        invalidatePrefetch(true);
        return;
    }

    const QueueEntry next = m_queue->peekNextEntry();
    if (next.uid == 0) {
        invalidatePrefetch(true);
        return;
    }
    if (next.uid == m_prefetchFailedEntryUid)
        return;

    if (m_prefetchRequestId != 0 && m_prefetchEntryUid == next.uid)
        return;

    invalidatePrefetch(true);

    if (m_duration == 0)
        return;
    const bool thresholdReached =
        (m_position > m_duration / 2)
        || (m_duration > 60 && (m_duration - m_position) <= 60);
    if (!thresholdReached)
        return;

    const qint64 nextId = static_cast<qint64>(next.track["id"].toDouble());
    if (nextId <= 0)
        return;

    const quint64 requestId = m_nextRequestId++;
    m_prefetchRequestId = requestId;
    m_prefetchEntryUid = next.uid;
    m_prefetchReady = false;
    m_backend->prefetchTrack(nextId, AppSettings::instance().preferredFormat(), requestId);
}

void PlaybackController::invalidateAutoplay()
{
    m_autoplayRequestId = 0;
    m_fetchingAutoplay = false;
}

void PlaybackController::requestAutoplay()
{
    if (m_fetchingAutoplay)
        return;

    QJsonArray listenedIds;
    QJsonArray analyze;
    const int n = m_recentTracks.size();
    for (int i = 0; i < n; ++i) {
        const RecentTrackSeed &t = m_recentTracks.at(i);
        listenedIds.append(t.trackId);
        if (i < qMax(0, n - 5))
            continue;
        analyze.append(QJsonObject{
            {"track_id", t.trackId},
            {"artist_id", t.artistId},
            {"genre_id", t.genreId},
            {"label_id", t.labelId},
        });
    }
    if (listenedIds.isEmpty() || analyze.isEmpty())
        return;

    const quint64 requestId = m_nextAutoplayId++;
    m_autoplayRequestId = requestId;
    m_fetchingAutoplay = true;
    m_backend->getDynamicSuggestions(listenedIds, analyze, 50, requestId);
}

void PlaybackController::onPlaybackStarted(quint64 requestId, qint64 trackId)
{
    const bool matchesPending = m_pending.active && requestId == m_pending.requestId;
    const bool matchesPrefetch = !matchesPending
        && m_prefetchRequestId != 0 && requestId == m_prefetchRequestId;

    quint64 entryUid = 0;
    if (matchesPending) {
        entryUid = m_pending.entryUid;
        m_pending = {};
    } else if (matchesPrefetch) {
        entryUid = m_prefetchEntryUid;
        m_prefetchRequestId = 0;
        m_prefetchEntryUid = 0;
        m_prefetchReady = false;
        m_waitingForGapless = false;
        m_prefetchFailedEntryUid = 0;
    } else if (requestId != m_playingRequestId) {
        // A revoked or superseded request managed to start. Never let it
        // become current; restart the authorized pending request if there is
        // one, otherwise stop the stale audio.
        if (m_pending.active) {
            const quint64 pendingEntry = m_pending.entryUid;
            cancelPending();
            if (m_queue->hasEntry(pendingEntry))
                beginPlay(pendingEntry);
            else
                m_backend->stop();
        } else {
            m_backend->stop();
        }
        return;
    } else {
        return;
    }

    const QJsonObject entryTrack = m_queue->trackForEntry(entryUid);
    const qint64 entryTrackId = static_cast<qint64>(entryTrack["id"].toDouble());
    const bool alreadyCurrent =
        m_queue->hasCurrent() && m_queue->currentEntryUid() == entryUid;
    const bool committed = alreadyCurrent || m_queue->commitEntry(entryUid);
    if (entryTrackId != trackId || !committed) {
        // The queue changed while the request was resolving.
        if (matchesPrefetch) {
            const QueueEntry next = m_queue->peekNextEntry();
            if (next.uid > 0)
                beginPlay(next.uid);
            else
                m_backend->stop();
        } else {
            m_backend->stop();
        }
        return;
    }

    m_playingRequestId = requestId;
    m_playingEntryUid = entryUid;
    m_position = 0;
    m_duration = 0;
    if (entryUid == m_restoreEntryUid && m_restorePositionMs > 0) {
        const quint64 target = m_restorePositionMs;
        m_restoreEntryUid = 0;
        m_restorePositionMs = 0;
        m_pendingRestoreSeekMs = target;
        m_position = target / 1000;
        m_backend->seekMs(target);
        emit restoreSeekRequested(target);
    }
}

void PlaybackController::onPlaybackFinished(quint64 requestId, qint64 /*trackId*/,
                                            const QString &reason, const QString &error)
{
    m_pendingRestoreSeekMs = 0;
    if (m_pending.active && requestId == m_pending.requestId) {
        m_pending = {};
        if (reason == QStringLiteral("error")) {
            invalidatePrefetch(true);
            emit errorOccurred(tr("Could not play track: %1").arg(error));
        }
        return;
    }

    if (!m_pending.active && m_prefetchRequestId != 0 && requestId == m_prefetchRequestId
        && reason != QStringLiteral("eof") && reason != QStringLiteral("interrupted")) {
        const quint64 entryUid = m_prefetchEntryUid;
        invalidatePrefetch(true);
        m_playingRequestId = 0;
        m_playingEntryUid = 0;
        if (reason == QStringLiteral("error") && !error.isEmpty())
            emit errorOccurred(tr("Playback failed: %1").arg(error));
        if (reason != QStringLiteral("stopped")
            && m_queue->peekNextEntry().uid == entryUid)
            beginPlay(entryUid);
        return;
    }

    if (requestId != m_playingRequestId)
        return;

    if (m_pending.active) {
        // A newer explicit Play (for example "Play now" on a later queue
        // entry) supersedes this track's outgoing EOF; do not auto-advance.
        m_playingRequestId = 0;
        m_playingEntryUid = 0;
        invalidatePrefetch(true);
        return;
    }

    m_playingRequestId = 0;
    m_playingEntryUid = 0;

    if (reason == QStringLiteral("interrupted"))
        return;

    if (reason == QStringLiteral("stopped")) {
        invalidatePrefetch(true);
        return;
    }

    if (reason == QStringLiteral("error")) {
        invalidatePrefetch(true);
        invalidateAutoplay();
        if (!error.isEmpty())
            emit errorOccurred(tr("Playback failed: %1").arg(error));
        return;
    }

    if (reason != QStringLiteral("eof"))
        return;

    const QueueEntry next = m_queue->peekNextEntry();
    if (next.uid != 0) {
        if (m_prefetchRequestId != 0 && m_prefetchReady
            && m_prefetchEntryUid == next.uid) {
            // Rust is performing the gapless handoff. If its started event
            // never arrives (for example the prefetch was revoked at EOF),
            // fall back to a normal play request.
            m_waitingForGapless = true;
            const quint64 expectedPrefetch = m_prefetchRequestId;
            const quint64 expectedEntry = next.uid;
            QTimer::singleShot(1000, this, [this, expectedPrefetch, expectedEntry] {
                if (!m_waitingForGapless)
                    return;
                if (m_playingRequestId != 0 || m_pending.active)
                    return;
                if (m_prefetchRequestId != expectedPrefetch
                    || m_prefetchEntryUid != expectedEntry)
                    return;
                m_waitingForGapless = false;
                invalidatePrefetch(true);
                if (m_queue->peekNextEntry().uid == expectedEntry)
                    beginPlay(expectedEntry);
            });
            return;
        }
        invalidatePrefetch(true);
        beginPlay(next.uid);
        return;
    }

    invalidatePrefetch(true);
    if (AppSettings::instance().autoplayEnabled()) {
        requestAutoplay();
    } else {
        invalidateAutoplay();
    }
}

void PlaybackController::onPrefetchReady(quint64 requestId)
{
    if (requestId != 0 && requestId == m_prefetchRequestId)
        m_prefetchReady = true;
}

void PlaybackController::onPrefetchFailed(quint64 requestId, const QString &)
{
    if (requestId == 0 || requestId != m_prefetchRequestId)
        return;
    m_prefetchFailedEntryUid = m_prefetchEntryUid;
    m_prefetchRequestId = 0;
    m_prefetchEntryUid = 0;
    m_prefetchReady = false;
}

void PlaybackController::onTrackChanged(const QJsonObject &track)
{
    const qint64 trackId = static_cast<qint64>(track["id"].toDouble());
    if (trackId <= 0)
        return;
    const RecentTrackSeed seed{
        trackId,
        static_cast<qint64>(track["performer"].toObject()["id"].toDouble()),
        static_cast<qint64>(track["album"].toObject()["genre"].toObject()["id"].toDouble()),
        static_cast<qint64>(track["album"].toObject()["label"].toObject()["id"].toDouble()),
    };
    m_recentTracks.append(seed);
    while (m_recentTracks.size() > 32)
        m_recentTracks.removeFirst();
}

void PlaybackController::onPositionChanged(quint64 position, quint64 duration)
{
    m_position = position;
    m_duration = duration;
    if (m_pendingRestoreSeekMs > 0
        && position + 2 >= m_pendingRestoreSeekMs / 1000)
        m_pendingRestoreSeekMs = 0;
    ensurePrefetch();
}

void PlaybackController::onQueueChanged()
{
    if (m_pending.active && !m_queue->hasEntry(m_pending.entryUid))
        cancelPending();

    const QueueEntry next = m_queue->peekNextEntry();
    if (m_prefetchFailedEntryUid != 0 && next.uid != m_prefetchFailedEntryUid)
        m_prefetchFailedEntryUid = 0;

    if (m_prefetchRequestId != 0 && next.uid != m_prefetchEntryUid)
        invalidatePrefetch(true);

    if (m_waitingForGapless && m_prefetchRequestId == 0) {
        // The upcoming order changed while Rust was handing off the
        // previously prefetched track. Start the new next entry instead.
        m_waitingForGapless = false;
        const QueueEntry pending = m_queue->peekNextEntry();
        if (pending.uid > 0) {
            beginPlay(pending.uid);
            return;
        }
    }
    ensurePrefetch();
}

void PlaybackController::onDynamicSuggestionsLoaded(const QJsonObject &result)
{
    const quint64 requestId = static_cast<quint64>(result["_request_id"].toDouble());
    if (!m_fetchingAutoplay || requestId == 0 || requestId != m_autoplayRequestId)
        return;
    m_fetchingAutoplay = false;
    m_autoplayRequestId = 0;

    if (!AppSettings::instance().autoplayEnabled())
        return;
    if (m_playingRequestId != 0 || m_pending.active || m_backend->state() != 0)
        return;
    if (m_queue->canGoNext())
        return;

    QJsonArray items;
    if (result["tracks"].isObject())
        items = result["tracks"].toObject()["items"].toArray();
    if (items.isEmpty() && result["dynamic"].isObject())
        items = result["dynamic"].toObject()["items"].toArray();
    if (items.isEmpty())
        items = result["items"].toArray();
    if (items.isEmpty())
        return;

    m_queue->appendToContext(items);
    const QueueEntry next = m_queue->peekNextEntry();
    if (next.uid > 0)
        beginPlay(next.uid);
}
