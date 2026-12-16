#pragma once

#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include <QDateTime>
#include <QJsonObject>
#include <QJsonArray>

/// A simple list of artists.
/// Double-clicking an item emits artistSelected(artistId).
class ArtistListView : public QTreeWidget
{
    Q_OBJECT

public:
    explicit ArtistListView(QWidget *parent = nullptr) : QTreeWidget(parent)
    {
        setColumnCount(2);
        setHeaderLabels({tr("Artist"), tr("Albums")});
        setRootIsDecorated(false);
        setAlternatingRowColors(true);
        setSelectionBehavior(QAbstractItemView::SelectRows);

        header()->setStretchLastSection(false);
        header()->setSectionResizeMode(0, QHeaderView::Stretch);
        header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        setAccessibleName(tr("Artists"));

        connect(this, &QTreeWidget::itemDoubleClicked,
                this, [this](QTreeWidgetItem *item, int) {
            activateItem(item);
        });
        connect(this, &QTreeWidget::itemActivated,
                this, [this](QTreeWidgetItem *item, int) {
            activateItem(item);
        });
    }

    void setArtists(const QJsonArray &artists)
    {
        clear();
        appendArtists(artists);
    }

    void appendArtists(const QJsonArray &artists)
    {
        for (const auto &v : artists) {
            const QJsonObject a = v.toObject();
            const qint64 id     = static_cast<qint64>(a["id"].toDouble());
            const QJsonValue nameValue = a["name"];
            const QString name = nameValue.isObject()
                ? nameValue.toObject()["display"].toString()
                : nameValue.toString();
            const int albums    = a["albums_count"].toInt();

            auto *item = new QTreeWidgetItem(this);
            item->setText(0, name);
            item->setText(1, albums > 0 ? QString::number(albums) : QString());
            item->setData(0, Qt::UserRole, id);
            item->setToolTip(0, albums > 0
                ? tr("%1 — %2 albums").arg(name).arg(albums) : name);
        }
    }

signals:
    void artistSelected(qint64 artistId);

private:
    qint64 m_lastActivatedId = 0;
    qint64 m_lastActivatedMs = 0;

    void activateItem(QTreeWidgetItem *item)
    {
        if (!item)
            return;
        const qint64 id = item->data(0, Qt::UserRole).toLongLong();
        if (id <= 0)
            return;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (id == m_lastActivatedId && now - m_lastActivatedMs < 400)
            return;
        m_lastActivatedId = id;
        m_lastActivatedMs = now;
        emit artistSelected(id);
    }
};
