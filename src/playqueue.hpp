#pragma once

#include <QObject>
#include <QVector>
#include <QJsonObject>
#include <QJsonArray>

/// One occurrence in the playback queue. The uid is stable for the lifetime
/// of the entry, so duplicate track IDs and UI actions remain unambiguous.
struct QueueEntry {
    quint64 uid = 0;
    QJsonObject track;
    bool playNext = false;
    bool explicitAddition = false;
};

/// Local playback queue. Holds an ordered context (history, current, upcoming)
/// plus explicit "play next" entries inserted at the front of the upcoming list.
class PlayQueue : public QObject
{
    Q_OBJECT

public:
    explicit PlayQueue(QObject *parent = nullptr);

    // ---- Loading a new context ----

    /// Replace the queue with all streamable tracks from a context.
    /// Returns the uid of the selected starting entry (0 if none).
    quint64 setContext(const QJsonArray &tracks, int startIndex = 0);

    /// Reorder the context while keeping the current entry selected.
    void reorderContext(const QJsonArray &tracks, qint64 currentId);

    // ---- Clear / remove upcoming ----

    /// Remove all upcoming entries.
    void clearUpcoming();

    /// Clear the whole queue (used on sign-out).
    void clear();

    /// Serialize/restore the queue for remembering it between launches.
    QJsonObject toJson() const;
    bool restoreFromJson(const QJsonObject &state);

    /// Remove one upcoming entry by uid.
    void removeUpcoming(quint64 entryUid);

    // ---- Shuffle ----

    bool shuffleEnabled() const { return m_shuffle; }

    void setShuffle(bool enabled);

    /// Shuffle the upcoming queue once without changing the global flag.
    void shuffleNow();

    // ---- Queue additions ----

    /// Append to the normal tail of the queue. Returns the new entry uid.
    quint64 addToQueue(const QJsonObject &track);

    /// Insert at the front of the upcoming queue. Returns the new entry uid.
    quint64 playNext(const QJsonObject &track);
    quint64 playNextBatch(const QJsonArray &tracks);

    // ---- Navigation ----

    /// True only after a queue entry has been confirmed as playing.
    bool hasCurrent() const;

    QJsonObject current() const;
    qint64 currentId() const;
    quint64 currentEntryUid() const;

    /// The entry Play should start when nothing is currently playing:
    /// the pending context start, or the current entry after Stop/EOF.
    quint64 startEntryUid() const;

    /// Advance synchronously. Prefer peekNextEntry()/commitEntry() in the
    /// playback controller so failed starts do not consume entries.
    QJsonObject advance();

    /// Step backwards synchronously. Prefer peekPreviousEntry()/commitEntry().
    QJsonObject stepBack();

    bool canGoNext() const;
    bool canGoPrev() const { return m_index > 0; }

    /// Mark a queued entry as the actual current entry after backend confirmation.
    bool commitEntry(quint64 entryUid);

    /// Set the current position by track id (legacy convenience).
    void setCurrentById(qint64 id);

    // ---- Accessors for queue panel ----

    QVector<QueueEntry> upcomingEntries() const;
    QVector<QJsonObject> upcomingTracks() const;

    QueueEntry peekNextEntry() const;
    QueueEntry peekEntryAfter(quint64 entryUid) const;
    QueueEntry peekEntryBefore(quint64 entryUid) const;
    QueueEntry peekPreviousEntry() const;
    QJsonObject peekNext() const;

    bool hasEntry(quint64 entryUid) const;
    QJsonObject trackForEntry(quint64 entryUid) const;

    int playNextCount() const;
    int totalSize() const { return m_queue.size(); }
    int currentIndex() const { return m_index; }
    quint64 contextGeneration() const { return m_contextGeneration; }

    /// Replace the upcoming order using stable entry uids.
    void setUpcomingOrder(const QVector<quint64> &entryUids);

    /// Append tracks to the normal tail (autoplay/discovery).
    void appendToContext(const QJsonArray &tracks);

    /// Move an upcoming entry to the front and mark it as play-next.
    void moveUpcomingToTop(quint64 entryUid);

signals:
    void queueChanged();

private:
    QVector<QueueEntry> m_queue;
    int  m_index      = -1; // confirmed current entry, -1 when not started
    int  m_startIndex = 0;  // first pending context entry when m_index < 0
    bool m_shuffle    = false;
    quint64 m_nextUid = 1;
    quint64 m_contextGeneration = 1;

    int upcomingStart() const;
    int indexOfEntry(quint64 entryUid) const;
    QueueEntry makeEntry(const QJsonObject &track, bool playNext = false,
                         bool explicitAddition = false);
    void shuffleUpcoming();
};
