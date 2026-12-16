#pragma once

#include "../backend/qobuzbackend.hpp"
#include "../playqueue.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QHash>
#include <QString>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QStackedWidget;
class AlbumGridView;
class AlbumQueueHelper;

/// Browse page for Qobuz awards / press distinctions: an award picker on the
/// left and a responsive album cover grid on the right.
class AwardsView : public QWidget
{
    Q_OBJECT

public:
    explicit AwardsView(QobuzBackend *backend, PlayQueue *queue,
                        QWidget *parent = nullptr);

    void showAwards(const QString &awardId = QString(),
                    const QString &awardName = QString(),
                    const QString &publicationName = QString());
    void setFavAlbumIds(const QSet<QString> &ids);

signals:
    void albumSelected(const QString &albumId);
    void artistSelected(qint64 artistId);
    void albumFavoriteToggled(const QString &albumId, bool favorite);
    void downloadAlbumRequested(const QString &albumId);

private:
    QobuzBackend *m_backend = nullptr;
    PlayQueue    *m_queue   = nullptr;
    AlbumQueueHelper *m_albumQueueHelper = nullptr;

    QLineEdit  *m_awardFilter = nullptr;
    QStackedWidget *m_awardStack = nullptr;
    QListWidget *m_awardList = nullptr;
    QLabel      *m_awardStatus = nullptr;
    QPushButton *m_awardRetryBtn = nullptr;
    QPushButton *m_awardLoadMoreBtn = nullptr;

    QLabel      *m_awardTitle = nullptr;
    QLabel      *m_awardPublication = nullptr;
    QLabel      *m_countLabel = nullptr;
    QComboBox   *m_genreCombo = nullptr;
    QStackedWidget *m_albumStack = nullptr;
    AlbumGridView *m_grid = nullptr;
    QPushButton *m_loadMoreBtn = nullptr;
    QLabel      *m_albumStatus = nullptr;
    QPushButton *m_albumRetryBtn = nullptr;

    QJsonArray m_albums;
    QSet<QString> m_albumIds;
    QSet<QString> m_favAlbumIds;
    QSet<QString> m_awardIds;

    bool m_awardsLoaded = false;
    bool m_awardsLoading = false;
    bool m_hasMoreAwards = false;
    bool m_awardsAppendFailed = false;
    int m_awardsNextOffset = 0;
    int m_awardsTotal = -1;
    int m_pendingAwardsOffset = 0;
    quint64 m_awardsRequestId = 0;
    bool m_genresRequested = false;
    bool m_genresLoaded = false;

    QString m_requestedAwardId;
    QString m_requestedAwardName;
    QString m_requestedPublication;

    QString m_selectedAwardId;
    QString m_currentGenreIds;
    QString m_lastAlbumError;

    bool m_loadingAlbums = false;
    bool m_appendFailed = false;
    bool m_hasMore = false;
    int m_nextOffset = 0;
    int m_total = -1;
    QString m_pendingAwardId;
    QString m_pendingGenreIds;
    int m_pendingOffset = 0;
    quint64 m_pendingAlbumRequestId = 0;

    void ensureAwardsLoaded();
    void ensureGenresLoaded();
    void appendAwards(const QJsonArray &awards);
    void populateAwards(const QJsonArray &awards);
    void requestAwardsPage(int offset, bool append);
    void updateAwardsLoadMore();
    void maybeFillAwardViewport();
    void applyAwardFilter();
    void selectAward(const QString &awardId, const QString &fallbackName,
                     const QString &fallbackPublication);
    QJsonObject awardById(const QString &awardId) const;
    QJsonObject selectedAward() const;

    void onAwardsLoaded(const QJsonObject &result);
    void onAwardsFailed(const QString &error, int offset);
    void onAwardSelectionChanged();
    void onAwardAlbumsLoaded(const QJsonObject &result);
    void onAwardAlbumsFailed(const QString &awardId, const QString &genreIds,
                             int offset, const QString &error, quint64 requestId);
    void onGenresLoaded(const QJsonObject &result);

    void requestAwardAlbums(bool append);
    void rebuildGrid();
    void updateAwardDetails();
    void updateAlbumStatus();
    void showAlbumContextMenu(const QString &albumId, const QPoint &globalPos);
};
