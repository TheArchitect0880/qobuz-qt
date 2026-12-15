#pragma once

#include "../backend/qobuzbackend.hpp"
#include "../playqueue.hpp"
#include "../playbackcontroller.hpp"
#include "../util/albumqueuehelper.hpp"
#include "../widget/volumebutton.hpp"
#include "../widget/clickableslider.hpp"
#include "../util/icon.hpp"

#include <QToolBar>
#include <QLabel>
#include <QAction>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonObject>
#include <QPair>
#include <QSet>
#include <QVector>

class MainToolBar : public QToolBar
{
    Q_OBJECT

public:
    explicit MainToolBar(QobuzBackend *backend, PlayQueue *queue, PlaybackController *controller, QWidget *parent = nullptr);

    void setPlaying(bool playing);
    void setCurrentTrack(const QJsonObject &track);
    void updateProgress(quint64 position, quint64 duration);
    void setQueueToggleChecked(bool checked);
    void setSearchToggleChecked(bool checked);
    void setTransfersToggleChecked(bool checked);
    void setBackEnabled(bool enabled);
    void setForwardEnabled(bool enabled);
    QAction *backAction() const { return m_backAction; }
    QAction *forwardAction() const { return m_forwardAction; }

    void setUserPlaylists(const QVector<QPair<qint64, QString>> &playlists) { m_userPlaylists = playlists; }
    void setFavTrackIds(const QSet<qint64> &ids) { m_favTrackIds = ids; }
    void addFavTrackId(qint64 id) { m_favTrackIds.insert(id); }
    void removeFavTrackId(qint64 id) { m_favTrackIds.remove(id); }

signals:
    void searchToggled(bool visible);
    void queueToggled(bool visible);
    void transfersToggled(bool visible);
    void albumRequested(const QString &albumId);
    void artistRequested(qint64 artistId);
    void addToPlaylistRequested(qint64 trackId, qint64 playlistId);
    void favTrackRequested(qint64 trackId);
    void unfavTrackRequested(qint64 trackId);
    void backRequested();
    void forwardRequested();

protected:
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *event) override;

private slots:
    void onPlayPause();
    void onPrevious();
    void onNext();
    void onProgressReleased();
    void onVolumeChanged(int volume);

    void onBackendStateChanged(const QString &state);
    void onTrackChanged(const QJsonObject &track);
    void onPositionChanged(quint64 position, quint64 duration);
    void onQueueChanged();
    void onShuffleToggled(bool checked);
    void onAutoplayToggled(bool checked);

    void fetchAlbumArt(const QString &url);
    void onAlbumArtReady(QNetworkReply *reply);

private:
    QobuzBackend       *m_backend    = nullptr;
    PlayQueue          *m_queue      = nullptr;
    PlaybackController *m_controller = nullptr;

    QLabel          *m_artLabel    = nullptr;
    QLabel          *m_trackLabel  = nullptr;
    QAction         *m_backAction  = nullptr;
    QAction         *m_forwardAction = nullptr;
    QAction         *m_previous    = nullptr;
    QAction         *m_playPause   = nullptr;
    QAction         *m_next        = nullptr;
    QWidget         *m_leftSpacer  = nullptr;
    ClickableSlider *m_progress    = nullptr;
    QLabel          *m_position    = nullptr;
    QWidget         *m_rightSpacer = nullptr;
    QAction         *m_shuffle     = nullptr;
    QAction         *m_autoplay    = nullptr;
    VolumeButton    *m_volume      = nullptr;
    QAction         *m_queueBtn    = nullptr;
    QAction         *m_search      = nullptr;
    QAction         *m_transfers   = nullptr;

    QNetworkAccessManager *m_nam = nullptr;
    AlbumQueueHelper      *m_albumQueueHelper = nullptr;
    QString     m_currentArtUrl;
    QJsonObject m_currentTrack;
    bool        m_playing = false;
    bool        m_seeking = false;
    bool        m_seekPending = false;
    quint64     m_pendingSeekTarget = 0;
    qint64      m_pendingSeekStartedMs = 0;

    QVector<QPair<qint64, QString>> m_userPlaylists;
    QSet<qint64> m_favTrackIds;
};
