#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QListWidget>
#include <QPixmap>
#include <QSet>
#include <QString>

class QTimer;
class QEvent;
class QResizeEvent;

/// Shared responsive cover grid for album lists with artwork caching,
/// Hi-Res/Explicit badges, hover/selection styling, and lazy cover loading.
class AlbumGridView : public QListWidget
{
    Q_OBJECT

public:
    explicit AlbumGridView(QWidget *parent = nullptr);

    void setAlbums(const QJsonArray &albums);
    void appendAlbums(const QJsonArray &albums);
    void removeAlbum(const QString &albumId);

signals:
    void albumActivated(const QString &albumId);
    void albumContextMenuRequested(const QString &albumId, const QPoint &globalPos);

protected:
    void resizeEvent(QResizeEvent *event) override;
    bool viewportEvent(QEvent *event) override;

private:
    QString m_anchorId;
    int m_anchorOffset = 0;
    bool m_resizeAnchorActive = false;
    QTimer *m_layoutTimer = nullptr;
    QTimer *m_coverResizeTimer = nullptr;
    QSet<QString> m_pendingCovers;
    QSet<QString> m_failedCovers;
    int m_coverSize = 162;
    bool m_inLayout = false;
    QString m_lastActivatedAlbumId;
    qint64 m_lastActivatedMs = 0;

    QSize cardSize() const;
    void addAlbumItem(const QJsonObject &album);
    void updateGridForCurrentWidth();
    void queueCoverFetch(const QString &url);
    void applyCoverToGrid(const QString &url, const QPixmap &pixmap);
    void refreshCoverPixmaps();
    void finishResize();
    void captureResizeAnchor();
    void activateAlbum(const QString &albumId);
};
