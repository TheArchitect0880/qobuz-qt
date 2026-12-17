#include "playqueue.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <algorithm>
#include <cstdio>

namespace
{
int failures = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

QJsonObject track(int id, bool streamable = true)
{
    return QJsonObject{
        {"id", id},
        {"title", QStringLiteral("Track %1").arg(id)},
        {"streamable", streamable},
        {"duration", 120},
    };
}

QJsonArray tracks(std::initializer_list<int> ids)
{
    QJsonArray result;
    for (int id : ids)
        result.append(track(id));
    return result;
}

QVector<int> ids(const QVector<QueueEntry> &entries)
{
    QVector<int> result;
    for (const QueueEntry &entry : entries)
        result.append(static_cast<int>(entry.track["id"].toInt()));
    return result;
}

bool equalIds(const QVector<QueueEntry> &entries, std::initializer_list<int> expected)
{
    return ids(entries) == QVector<int>(expected);
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // Starting context tracks and streamable filtering/start fallback.
    {
        PlayQueue q;
        const QJsonArray list{
            track(1),
            track(2, false),
            track(3),
            track(4),
        };
        const quint64 start = q.setContext(list, 1);
        check(start > 0, "non-streamable start selects next streamable entry");
        check(equalIds(q.upcomingEntries(), {3, 4}), "upcoming starts at selected streamable track");
        check(q.commitEntry(start), "selected entry can become current");
        check(!q.hasEntry(0), "zero is not a queue entry");
    }

    // Empty queue + Add to queue: first item must be visible and playable.
    {
        PlayQueue q;
        const quint64 uid = q.addToQueue(track(1));
        check(uid > 0, "addToQueue returns an entry id");
        check(equalIds(q.upcomingEntries(), {1}), "addToQueue on empty queue is upcoming");
        check(q.startEntryUid() == uid, "addToQueue on empty queue is the start entry");
        check(q.commitEntry(uid), "queued start entry can be committed");
        check(q.currentId() == 1, "current is the committed queued entry");
        check(q.upcomingEntries().isEmpty(), "current entry is no longer upcoming");
        check(q.startEntryUid() == uid, "stopped/ended current entry can be replayed");
    }

    // Play next / Add to queue ordering, stable UI targeting, and reordering.
    {
        PlayQueue q;
        const quint64 a = q.setContext(tracks({1, 2, 3}), 0);
        check(q.commitEntry(a), "first context entry commits");

        const quint64 p1 = q.playNext(track(9));
        const quint64 p2 = q.playNext(track(8));
        const quint64 tail = q.addToQueue(track(7));
        check(equalIds(q.upcomingEntries(), {8, 9, 2, 3, 7}),
              "play-next prepends and add-to-queue appends");

        check(q.commitEntry(p2), "newest play-next entry commits");
        check(equalIds(q.upcomingEntries(), {9, 2, 3, 7}),
              "committed play-next entry leaves upcoming");
        check(q.currentId() == 8, "play-next becomes current only when committed");

        q.removeUpcoming(p1);
        check(equalIds(q.upcomingEntries(), {2, 3, 7}),
              "remove by uid removes the exact play-next occurrence");

        q.moveUpcomingToTop(tail);
        check(equalIds(q.upcomingEntries(), {7, 2, 3}),
              "move-to-top by uid keeps remaining order");

        const QVector<QueueEntry> before = q.upcomingEntries();
        QVector<quint64> reordered{before.at(2).uid, before.at(0).uid, before.at(1).uid};
        q.setUpcomingOrder(reordered);
        check(equalIds(q.upcomingEntries(), {3, 7, 2}),
              "upcoming reorder follows stable entry ids");
        check(q.currentId() == 8, "reorder does not change current entry");
    }

    // Batch play-next preserves order even on an empty or pending queue.
    {
        PlayQueue empty;
        empty.playNextBatch(QJsonArray{track(1), track(2), track(3)});
        check(equalIds(empty.upcomingEntries(), {1, 2, 3}),
              "batch play-next keeps album order on an empty queue");
        PlayQueue q;
        q.setContext(tracks({1, 2, 3}), 1);
        q.playNextBatch(QJsonArray{track(9), track(8)});
        check(equalIds(q.upcomingEntries(), {2, 9, 8, 3}),
              "batch play-next stays after pending start in order");
    }

    // Play next added while a newly selected context is still resolving.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({1, 2, 3}), 1);
        const quint64 next = q.playNext(track(9));
        check(equalIds(q.upcomingEntries(), {2, 9, 3}),
              "play-next while start pending goes after pending start");
        check(q.commitEntry(start), "pending start commits");
        check(equalIds(q.upcomingEntries(), {9, 3}),
              "play-next follows pending start");
        check(q.commitEntry(next), "play-next commits after start");
        check(q.currentId() == 9, "play-next becomes current");
    }

    // Duplicate track ids remain distinct and Previous can recommit history.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({7, 8, 7, 9}), 1);
        check(q.commitEntry(start), "duplicate context start commits");
        const QVector<QueueEntry> up = q.upcomingEntries();
        check(ids(up) == QVector<int>({7, 9}), "duplicates stay in upcoming");
        check(up.at(0).uid != start, "duplicate occurrences have different uids");
        q.removeUpcoming(up.at(0).uid);
        check(equalIds(q.upcomingEntries(), {9}), "removing one duplicate keeps the other occurrences");

        const quint64 next = q.peekNextEntry().uid;
        check(q.commitEntry(next), "next commits");
        const QueueEntry prev = q.peekPreviousEntry();
        check(prev.uid == start, "previous points to history entry");
        check(q.commitEntry(prev.uid), "previous history entry can be recommitted");
        check(q.currentId() == 8, "previous restores prior track");
        check(equalIds(q.upcomingEntries(), {9}),
              "entries after previous become upcoming again");
    }

    // Empty queue Play next and Clear upcoming behavior.
    {
        PlayQueue q;
        const quint64 next = q.playNext(track(9));
        check(q.startEntryUid() == next, "play-next on empty queue is playable");
        check(equalIds(q.upcomingEntries(), {9}), "play-next on empty queue is visible");
        check(q.commitEntry(next), "play-next on empty queue commits");
        q.clearUpcoming();
        check(q.currentId() == 9, "clear upcoming keeps current entry");
        check(q.startEntryUid() == next, "clear upcoming keeps stopped current replayable");

        PlayQueue single;
        single.addToQueue(track(5));
        single.clearUpcoming();
        check(single.upcomingEntries().isEmpty(), "clear upcoming drops queued-only entries");
        check(single.startEntryUid() == 0, "clear upcoming leaves no start when queue was not started");
    }

    // Shuffle preserves current/history and never resurfaces played tracks.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({1, 2, 3, 4, 5}), 1);
        check(q.commitEntry(start), "shuffle test start commits");
        q.shuffleNow();
        check(q.currentId() == 2, "shuffle keeps current entry");
        check(q.upcomingEntries().size() == 3, "shuffle only shuffles upcoming tail");
        const QVector<QueueEntry> up = q.upcomingEntries();
        QVector<int> sorted = ids(up);
        std::sort(sorted.begin(), sorted.end());
        check(sorted == QVector<int>({3, 4, 5}), "shuffle does not resurface history or duplicate tracks");

        PlayQueue fresh;
        const quint64 first = fresh.setContext(tracks({10, 20, 30, 40}), 0);
        fresh.shuffleNow();
        const quint64 shuffledStart = fresh.startEntryUid();
        check(shuffledStart > 0, "play-all shuffle has a start entry");
        check(fresh.upcomingEntries().size() == 4, "play-all shuffle keeps full context");
        check(fresh.trackForEntry(shuffledStart)["id"].toInt() != 0,
              "shuffled start maps to a real track");
        (void)first;
    }

    // Starting a new context invalidates stale context entries, but keeps
    // explicitly queued tracks.
    {
        PlayQueue q;
        const quint64 old = q.setContext(tracks({1, 2}), 0);
        check(q.commitEntry(old), "old context start commits");
        const quint64 queued = q.addToQueue(track(9));
        const quint64 next = q.playNext(track(8));
        const quint64 generation = q.contextGeneration();
        const quint64 fresh = q.setContext(tracks({3, 4}), 1);
        check(q.contextGeneration() != generation, "new context increments generation");
        check(!q.hasEntry(old), "old context entry id is invalid");
        check(!q.commitEntry(old), "stale entry cannot commit");
        check(q.hasEntry(fresh), "new context entry is valid");
        check(q.hasEntry(queued), "explicit add-to-queue entry survives context change");
        check(q.hasEntry(next), "explicit play-next entry survives context change");
        check(q.commitEntry(fresh), "new context start commits");
        check(equalIds(q.upcomingEntries(), {8, 9}),
              "preserved play-next precedes preserved queued tail");
    }

    // Play now on a later upcoming row moves it to the front instead of
    // dropping the earlier unplayed rows from Up next.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({1, 2, 3, 4}), 0);
        check(q.commitEntry(start), "play-now test start commits");
        const QVector<QueueEntry> up = q.upcomingEntries();
        const quint64 fourth = up.at(2).uid;
        check(q.commitEntry(fourth), "play now on fourth row commits");
        check(q.currentId() == 4, "selected later track becomes current");
        check(equalIds(q.upcomingEntries(), {2, 3}),
              "earlier unplayed rows stay in upcoming after play now");
        check(q.peekPreviousEntry().track["id"].toInt() == 1,
              "previous still points to the track before play now");
    }

    // Queue state survives a restart with current position, upcoming order,
    // and shuffle settings intact.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({1, 2, 3, 4}), 1);
        check(q.commitEntry(start), "persistence test start commits");
        q.playNext(track(9));
        q.addToQueue(track(7));
        q.setShuffle(true);
        const QJsonObject state = q.toJson();
        const int savedCurrent = q.currentIndex();
        const QVector<int> savedUpcoming = ids(q.upcomingEntries());

        PlayQueue restored;
        check(restored.restoreFromJson(state), "saved queue state restores");
        check(restored.currentId() == q.currentId()
                  && restored.currentIndex() == savedCurrent,
              "restored queue keeps the current entry");
        check(ids(restored.upcomingEntries()) == savedUpcoming,
              "restored queue keeps exact upcoming order");
        check(restored.shuffleEnabled(), "restored queue keeps shuffle mode");
        check(restored.totalSize() == q.totalSize(),
              "restored queue keeps played history for Previous");
        check(restored.peekPreviousEntry().track["id"].toInt() == 1,
              "restored queue keeps the previous track");
    }

    // A context whose start entry was selected but never played stays pending.
    {
        PlayQueue q;
        const quint64 pending = q.setContext(tracks({5, 6}), 1);
        PlayQueue restored;
        check(restored.restoreFromJson(q.toJson()),
              "pending-start queue state restores");
        check(!restored.hasCurrent(), "pending start is restored without playing");
        check(restored.startEntryUid() == pending
                  && restored.trackForEntry(restored.startEntryUid())["id"].toInt() == 6,
              "pending start restores the selected track");
    }

    // Malformed saved state is rejected without wiping an existing queue.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({1}), 0);
        check(q.commitEntry(start), "malformed persistence fixture commits");
        check(!q.restoreFromJson(QJsonObject{
                  {"version", 1},
                  {"entries", QJsonArray()},
              }),
              "empty persisted queue state is rejected");
        check(q.currentId() == 1, "rejected state leaves the queue intact");
    }

    // Sign-out clearing empties the queue and invalidates queued entry ids.
    {
        PlayQueue q;
        const quint64 start = q.setContext(tracks({1, 2}), 0);
        check(q.commitEntry(start), "clear test start commits");
        const quint64 queued = q.addToQueue(track(3));
        const quint64 generation = q.contextGeneration();
        q.clear();
        check(q.contextGeneration() != generation, "clear increments generation");
        check(q.totalSize() == 0, "clear removes all queue entries");
        check(!q.hasCurrent(), "clear leaves no current track");
        check(q.startEntryUid() == 0, "clear leaves nothing to play");
        check(!q.hasEntry(queued), "clear invalidates queued entry ids");
        check(q.upcomingEntries().isEmpty(), "clear leaves no upcoming tracks");
    }

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("playqueue_test: all checks passed\n");
    return 0;
}
