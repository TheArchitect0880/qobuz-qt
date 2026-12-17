#pragma once

#include "backend/qobuzbackend.hpp"
#include "playqueue.hpp"

#include <QObject>
#include <QJsonObject>
#include <QVector>

/// Owns playback intent and reconciles it with backend confirmations.
/// Queue entries remain queued until Rust reports that their request started.
class PlaybackController : public QObject
{
    Q_OBJECT

public:
    explicit PlaybackController(QobuzBackend *backend, PlayQueue *queue, QObject *parent = nullptr);

    void playEntry(quint64 entryUid);
    void playQueueStart();
    void playNext();
    void playPrevious();
    void togglePlayPause();
    void stop();
    void reloadPlaybackOptions();
    void restorePosition(quint64 entryUid, quint64 positionMs);
    quint64 pendingRestoreSeekMs() const { return m_pendingRestoreSeekMs; }

signals:
    void errorOccurred(const QString &message);
    void playbackRequested();
    void restoreSeekRequested(quint64 positionMs);

private slots:
    void onPlaybackStarted(quint64 requestId, qint64 trackId);
    void onPlaybackFinished(quint64 requestId, qint64 trackId,
                            const QString &reason, const QString &error);
    void onPrefetchReady(quint64 requestId);
    void onPrefetchFailed(quint64 requestId, const QString &error);
    void onTrackChanged(const QJsonObject &track);
    void onPositionChanged(quint64 position, quint64 duration);
    void onQueueChanged();
    void onDynamicSuggestionsLoaded(const QJsonObject &result);

private:
    struct PendingPlay {
        bool active = false;
        quint64 requestId = 0;
        quint64 entryUid = 0;
        qint64 trackId = 0;
    };

    struct RecentTrackSeed {
        qint64 trackId = 0;
        qint64 artistId = 0;
        qint64 genreId = 0;
        qint64 labelId = 0;
    };

    QobuzBackend *m_backend = nullptr;
    PlayQueue    *m_queue   = nullptr;

    PendingPlay m_pending;
    quint64 m_playingRequestId = 0;
    quint64 m_playingEntryUid = 0;

    quint64 m_prefetchRequestId = 0;
    quint64 m_prefetchEntryUid = 0;
    quint64 m_prefetchFailedEntryUid = 0;
    bool    m_prefetchReady = false;
    bool    m_waitingForGapless = false;

    quint64 m_nextRequestId = 1;
    quint64 m_nextAutoplayId = 1;
    quint64 m_autoplayRequestId = 0;
    bool    m_fetchingAutoplay = false;

    quint64 m_position = 0;
    quint64 m_duration = 0;
    quint64 m_restoreEntryUid = 0;
    quint64 m_restorePositionMs = 0;
    quint64 m_pendingRestoreSeekMs = 0;
    QVector<RecentTrackSeed> m_recentTracks;

    void beginPlay(quint64 entryUid);
    void cancelPending();
    void invalidatePrefetch(bool cancelBackend);
    void ensurePrefetch();
    void invalidateAutoplay();
    void requestAutoplay();
};
