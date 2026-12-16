#pragma once

#include <QDockWidget>
#include <QHash>
#include <QJsonObject>
#include <QString>

class QLabel;
class QobuzBackend;
class LyricsView;

/// Dedicated lyrics pane. Fetches only while visible and follows playback.
class LyricsDock : public QDockWidget
{
    Q_OBJECT

public:
    explicit LyricsDock(QobuzBackend *backend, QWidget *parent = nullptr);

    void clear();

private slots:
    void onTrackChanged(const QJsonObject &track);
    void onPositionChanged(quint64 position, quint64 duration);
    void onLyricsLoaded(qint64 trackId, const QString &lyrics, quint64 requestId);
    void onLyricsFailed(qint64 trackId, const QString &error, quint64 requestId);
    void onVisibilityChanged(bool visible);

private:
    void requestLyricsForTrack(qint64 trackId);
    void showCachedLyrics(qint64 trackId);
    qint64 currentTrackId() const;
    void updateTrackLabel();

    QobuzBackend          *m_backend = nullptr;
    QLabel                *m_trackLabel = nullptr;
    LyricsView            *m_view = nullptr;
    QJsonObject            m_currentTrack;
    QHash<qint64, QString> m_cache;
    quint64                m_requestId = 0;
    qint64                 m_requestedTrackId = 0;
};
