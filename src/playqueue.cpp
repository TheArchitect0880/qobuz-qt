#include "playqueue.hpp"

#include <algorithm>
#include <random>

PlayQueue::PlayQueue(QObject *parent) : QObject(parent) {}

int PlayQueue::upcomingStart() const
{
    if (m_index >= 0)
        return qMin(m_index + 1, m_queue.size());
    return qBound(0, m_startIndex, m_queue.size());
}

int PlayQueue::indexOfEntry(quint64 entryUid) const
{
    if (entryUid == 0)
        return -1;
    for (int i = 0; i < m_queue.size(); ++i)
        if (m_queue.at(i).uid == entryUid)
            return i;
    return -1;
}

QueueEntry PlayQueue::makeEntry(const QJsonObject &track, bool playNext,
                                bool explicitAddition)
{
    QueueEntry entry;
    entry.uid = m_nextUid++;
    entry.track = track;
    entry.playNext = playNext;
    entry.explicitAddition = explicitAddition;
    return entry;
}

quint64 PlayQueue::setContext(const QJsonArray &tracks, int startIndex)
{
    // Keep explicitly queued tracks that have not played yet. Starting a new
    // album/playlist should replace the context, not erase the user's queue.
    QVector<QueueEntry> preserved;
    const int oldStart = upcomingStart();
    for (int i = oldStart; i < m_queue.size(); ++i) {
        if (m_queue.at(i).explicitAddition)
            preserved.append(m_queue.at(i));
    }

    ++m_contextGeneration;
    m_queue.clear();
    m_index = -1;
    m_startIndex = 0;

    int filteredStart = 0;
    int filteredIdx = 0;
    bool found = false;
    for (int orig = 0; orig < tracks.size(); ++orig) {
        const QJsonObject t = tracks[orig].toObject();
        if (!t["streamable"].toBool(true))
            continue;
        if (!found && orig >= startIndex) {
            filteredStart = filteredIdx;
            found = true;
        }
        m_queue.append(makeEntry(t));
        ++filteredIdx;
    }

    if (m_queue.isEmpty()) {
        m_queue = preserved;
        m_startIndex = m_queue.isEmpty() ? 0 : 0;
        emit queueChanged();
        return m_queue.isEmpty() ? 0 : m_queue.first().uid;
    }

    if (!found)
        filteredStart = m_queue.size() - 1;
    m_startIndex = qBound(0, filteredStart, m_queue.size() - 1);

    if (!preserved.isEmpty()) {
        QVector<QueueEntry> priority;
        QVector<QueueEntry> queued;
        for (const QueueEntry &entry : preserved) {
            if (entry.playNext)
                priority.append(entry);
            else
                queued.append(entry);
        }
        const int insertAt = m_startIndex + 1;
        for (int i = 0; i < priority.size(); ++i)
            m_queue.insert(insertAt + i, priority.at(i));
        m_queue += queued;
    }

    // With global shuffle enabled, keep the chosen start and explicit play-next
    // entries in place and shuffle only the remaining context tail.
    if (m_shuffle) {
        QVector<QueueEntry> priority;
        QVector<QueueEntry> normal;
        for (int i = m_startIndex + 1; i < m_queue.size(); ++i) {
            if (m_queue.at(i).playNext && m_queue.at(i).explicitAddition)
                priority.append(m_queue.at(i));
            else
                normal.append(m_queue.at(i));
        }
        static thread_local std::mt19937 rng{std::random_device{}()};
        std::shuffle(normal.begin(), normal.end(), rng);
        m_queue.resize(m_startIndex + 1);
        m_queue += priority;
        m_queue += normal;
    }

    emit queueChanged();
    return m_queue.at(m_startIndex).uid;
}

void PlayQueue::reorderContext(const QJsonArray &tracks, qint64 currentId)
{
    QVector<QueueEntry> rebuilt;
    rebuilt.reserve(tracks.size());
    for (const auto &v : tracks) {
        const QJsonObject t = v.toObject();
        if (t["streamable"].toBool(true))
            rebuilt.append(makeEntry(t));
    }
    m_queue = rebuilt;
    m_index = -1;
    m_startIndex = 0;

    if (!m_queue.isEmpty()) {
        for (int i = 0; i < m_queue.size(); ++i) {
            if (static_cast<qint64>(m_queue.at(i).track["id"].toDouble()) == currentId) {
                m_index = i;
                m_startIndex = i;
                break;
            }
        }
    }
    emit queueChanged();
}

void PlayQueue::clearUpcoming()
{
    if (m_index >= 0) {
        if (m_index + 1 < m_queue.size())
            m_queue.resize(m_index + 1);
    } else {
        // Nothing is current yet: drop the pending start and everything after
        // it. Entries before m_startIndex are context history only; treating
        // them as upcoming would resurface tracks the user never played.
        if (m_startIndex < m_queue.size())
            m_queue.resize(m_startIndex);
        m_startIndex = m_queue.size();
    }
    emit queueChanged();
}

void PlayQueue::clear()
{
    ++m_contextGeneration;
    m_queue.clear();
    m_index = -1;
    m_startIndex = 0;
    m_shuffle = false;
    emit queueChanged();
}

QJsonObject PlayQueue::toJson() const
{
    QJsonArray entries;
    for (const QueueEntry &entry : m_queue) {
        entries.append(QJsonObject{
            {"uid", static_cast<qint64>(entry.uid)},
            {"track", entry.track},
            {"play_next", entry.playNext},
            {"explicit_addition", entry.explicitAddition},
        });
    }
    return QJsonObject{
        {"version", 1},
        {"entries", entries},
        {"current_index", m_index},
        {"start_index", m_startIndex},
        {"shuffle", m_shuffle},
    };
}

bool PlayQueue::restoreFromJson(const QJsonObject &state)
{
    if (state["version"].toInt() != 1)
        return false;
    const QJsonArray entries = state["entries"].toArray();
    if (entries.isEmpty())
        return false;

    QVector<QueueEntry> restored;
    restored.reserve(entries.size());
    quint64 maxUid = 0;
    for (const QJsonValue &value : entries) {
        const QJsonObject obj = value.toObject();
        const QJsonObject track = obj["track"].toObject();
        if (track.isEmpty() || !track["streamable"].toBool(true))
            continue;
        QueueEntry entry;
        entry.track = track;
        entry.playNext = obj["play_next"].toBool();
        entry.explicitAddition = obj["explicit_addition"].toBool();
        const quint64 persistedUid = static_cast<quint64>(
            obj["uid"].toDouble());
        entry.uid = persistedUid > 0 && persistedUid > maxUid
            ? persistedUid : maxUid + 1;
        maxUid = qMax(maxUid, entry.uid);
        restored.append(entry);
    }
    if (restored.isEmpty())
        return false;

    const int savedCurrent = state["current_index"].toInt(-1);
    const int savedStart = state["start_index"].toInt(0);
    const bool savedShuffle = state["shuffle"].toBool(false);

    ++m_contextGeneration;
    m_queue = restored;
    m_nextUid = maxUid + 1;
    m_shuffle = savedShuffle;
    if (savedCurrent >= 0 && savedCurrent < m_queue.size()) {
        m_index = savedCurrent;
        m_startIndex = m_index;
    } else {
        m_index = -1;
        m_startIndex = qBound(0, savedStart, m_queue.size());
    }
    emit queueChanged();
    return true;
}

void PlayQueue::removeUpcoming(quint64 entryUid)
{
    const int idx = indexOfEntry(entryUid);
    if (idx < upcomingStart())
        return;
    m_queue.removeAt(idx);
    if (m_index < 0 && idx < m_startIndex)
        --m_startIndex;
    if (m_index < 0)
        m_startIndex = qBound(0, m_startIndex, m_queue.size());
    emit queueChanged();
}

void PlayQueue::setShuffle(bool enabled)
{
    if (m_shuffle == enabled) return;
    m_shuffle = enabled;
    if (enabled && !m_queue.isEmpty())
        shuffleUpcoming();
    emit queueChanged();
}

void PlayQueue::shuffleNow()
{
    if (m_queue.isEmpty()) return;
    shuffleUpcoming();
    emit queueChanged();
}

quint64 PlayQueue::addToQueue(const QJsonObject &track)
{
    if (!track["streamable"].toBool(true))
        return 0;
    QueueEntry entry = makeEntry(track, false, /*explicitAddition=*/true);
    m_queue.append(entry);
    emit queueChanged();
    return entry.uid;
}

quint64 PlayQueue::playNext(const QJsonObject &track)
{
    return playNextBatch(QJsonArray{track});
}

quint64 PlayQueue::playNextBatch(const QJsonArray &tracks)
{
    QVector<QueueEntry> entries;
    entries.reserve(tracks.size());
    for (const QJsonValue &value : tracks) {
        const QJsonObject track = value.toObject();
        if (track["streamable"].toBool(true))
            entries.append(makeEntry(track, true, /*explicitAddition=*/true));
    }
    if (entries.isEmpty())
        return 0;
    int at = upcomingStart();
    // A new context's selected start entry is already pending playback; a
    // play-next batch belongs immediately after it, not before it.
    if (m_index < 0 && m_startIndex < m_queue.size())
        at = m_startIndex + 1;
    for (int i = 0; i < entries.size(); ++i)
        m_queue.insert(at + i, entries.at(i));
    emit queueChanged();
    return entries.first().uid;
}

bool PlayQueue::hasCurrent() const
{
    return m_index >= 0 && m_index < m_queue.size();
}

QJsonObject PlayQueue::current() const
{
    if (hasCurrent())
        return m_queue.at(m_index).track;
    return {};
}

qint64 PlayQueue::currentId() const
{
    return static_cast<qint64>(current()["id"].toDouble());
}

quint64 PlayQueue::currentEntryUid() const
{
    return hasCurrent() ? m_queue.at(m_index).uid : 0;
}

quint64 PlayQueue::startEntryUid() const
{
    if (hasCurrent())
        return m_queue.at(m_index).uid;
    if (m_startIndex >= 0 && m_startIndex < m_queue.size())
        return m_queue.at(m_startIndex).uid;
    return 0;
}

QJsonObject PlayQueue::advance()
{
    const QueueEntry next = peekNextEntry();
    if (next.uid == 0)
        return {};
    commitEntry(next.uid);
    return next.track;
}

QJsonObject PlayQueue::stepBack()
{
    if (m_index > 0) {
        --m_index;
        emit queueChanged();
    }
    return current();
}

bool PlayQueue::canGoNext() const
{
    return upcomingStart() < m_queue.size();
}

bool PlayQueue::commitEntry(quint64 entryUid)
{
    int idx = indexOfEntry(entryUid);
    if (idx < 0)
        return false;
    if (idx == m_index)
        return true;

    const int start = upcomingStart();
    if (idx > start) {
        // "Play now" on a later upcoming row moves it to the front instead of
        // hiding earlier unplayed rows from Up next.
        QueueEntry entry = m_queue.takeAt(idx);
        m_queue.insert(start, entry);
        idx = start;
    }

    m_index = idx;
    m_startIndex = idx;
    // Consume the play-next marker once the entry has become current.
    m_queue[idx].playNext = false;
    emit queueChanged();
    return true;
}

void PlayQueue::setCurrentById(qint64 id)
{
    for (const QueueEntry &entry : m_queue) {
        if (static_cast<qint64>(entry.track["id"].toDouble()) == id) {
            commitEntry(entry.uid);
            return;
        }
    }
}

QVector<QueueEntry> PlayQueue::upcomingEntries() const
{
    QVector<QueueEntry> result;
    const int start = upcomingStart();
    if (start >= m_queue.size())
        return result;
    result.reserve(m_queue.size() - start);
    for (int i = start; i < m_queue.size(); ++i)
        result.append(m_queue.at(i));
    return result;
}

QVector<QJsonObject> PlayQueue::upcomingTracks() const
{
    QVector<QJsonObject> result;
    const QVector<QueueEntry> entries = upcomingEntries();
    result.reserve(entries.size());
    for (const QueueEntry &entry : entries)
        result.append(entry.track);
    return result;
}

QueueEntry PlayQueue::peekNextEntry() const
{
    const int start = upcomingStart();
    if (start < m_queue.size())
        return m_queue.at(start);
    return {};
}

QueueEntry PlayQueue::peekEntryAfter(quint64 entryUid) const
{
    if (hasCurrent() && m_queue.at(m_index).uid == entryUid)
        return peekNextEntry();
    const int idx = indexOfEntry(entryUid);
    if (idx >= upcomingStart() && idx + 1 < m_queue.size())
        return m_queue.at(idx + 1);
    return {};
}

QueueEntry PlayQueue::peekEntryBefore(quint64 entryUid) const
{
    const int idx = indexOfEntry(entryUid);
    if (idx > 0)
        return m_queue.at(idx - 1);
    return {};
}

QueueEntry PlayQueue::peekPreviousEntry() const
{
    if (m_index > 0)
        return m_queue.at(m_index - 1);
    return {};
}

QJsonObject PlayQueue::peekNext() const
{
    return peekNextEntry().track;
}

bool PlayQueue::hasEntry(quint64 entryUid) const
{
    return indexOfEntry(entryUid) >= 0;
}

QJsonObject PlayQueue::trackForEntry(quint64 entryUid) const
{
    const int idx = indexOfEntry(entryUid);
    return idx >= 0 ? m_queue.at(idx).track : QJsonObject{};
}

int PlayQueue::playNextCount() const
{
    int count = 0;
    for (int i = upcomingStart(); i < m_queue.size(); ++i)
        if (m_queue.at(i).playNext)
            ++count;
    return count;
}

void PlayQueue::setUpcomingOrder(const QVector<quint64> &entryUids)
{
    const int start = upcomingStart();
    if (start >= m_queue.size())
        return;

    QVector<QueueEntry> oldTail;
    oldTail.reserve(m_queue.size() - start);
    for (int i = start; i < m_queue.size(); ++i)
        oldTail.append(m_queue.at(i));

    QVector<QueueEntry> newTail;
    QVector<bool> used(oldTail.size(), false);
    newTail.reserve(oldTail.size());

    for (quint64 uid : entryUids) {
        for (int i = 0; i < oldTail.size(); ++i) {
            if (!used[i] && oldTail.at(i).uid == uid) {
                newTail.append(oldTail.at(i));
                used[i] = true;
                break;
            }
        }
    }
    // Preserve any entry omitted by a stale UI model.
    for (int i = 0; i < oldTail.size(); ++i)
        if (!used[i])
            newTail.append(oldTail.at(i));

    m_queue.resize(start);
    m_queue += newTail;
    if (m_index < 0)
        m_startIndex = qBound(0, m_startIndex, m_queue.size());
    emit queueChanged();
}

void PlayQueue::appendToContext(const QJsonArray &tracks)
{
    for (const auto &v : tracks) {
        const QJsonObject t = v.toObject();
        if (t["streamable"].toBool(true))
            m_queue.append(makeEntry(t, false, false));
    }
    emit queueChanged();
}

void PlayQueue::moveUpcomingToTop(quint64 entryUid)
{
    const int idx = indexOfEntry(entryUid);
    if (idx < upcomingStart())
        return;
    const int start = upcomingStart();
    if (idx == start) {
        if (!m_queue.at(start).playNext) {
            m_queue[start].playNext = true;
            emit queueChanged();
        }
        return;
    }
    QueueEntry entry = m_queue.takeAt(idx);
    entry.playNext = true;
    m_queue.insert(start, entry);
    emit queueChanged();
}

void PlayQueue::shuffleUpcoming()
{
    const int start = upcomingStart();
    if (start >= m_queue.size())
        return;

    QVector<QueueEntry> priority;
    QVector<QueueEntry> normal;
    for (int i = start; i < m_queue.size(); ++i) {
        if (m_queue.at(i).playNext)
            priority.append(m_queue.at(i));
        else
            normal.append(m_queue.at(i));
    }

    static thread_local std::mt19937 rng{std::random_device{}()};
    std::shuffle(normal.begin(), normal.end(), rng);

    m_queue.resize(start);
    m_queue += priority;
    m_queue += normal;
    if (m_index < 0)
        m_startIndex = qBound(0, m_startIndex, m_queue.size());
}
