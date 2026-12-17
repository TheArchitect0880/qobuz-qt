#include "transferspanel.hpp"

#include "../util/icon.hpp"

#include <QColor>
#include <QDesktopServices>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace
{
constexpr int TransferIdRole = Qt::UserRole + 1;
constexpr int StatusRole = Qt::UserRole + 2;
constexpr int PathRole = Qt::UserRole + 3;
constexpr int InfoRole = Qt::UserRole + 4;

QString statusLabel(const QString &status, int failedCount)
{
    if (status == QLatin1String("completed")) {
        return failedCount > 0
            ? TransfersPanel::tr("Completed with errors")
            : TransfersPanel::tr("Completed");
    }
    if (status == QLatin1String("failed"))
        return TransfersPanel::tr("Failed");
    if (status == QLatin1String("cancelled"))
        return TransfersPanel::tr("Cancelled");
    return TransfersPanel::tr("Running");
}

void openContainingFolder(const QString &path)
{
    if (path.isEmpty())
        return;
    QFileInfo info(path);
    const QString folder = info.exists() && info.isDir()
        ? info.absoluteFilePath()
        : info.absolutePath();
    if (!folder.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}
}

TransfersPanel::TransfersPanel(QWidget *parent)
    : QDockWidget(tr("Transfers"), parent)
{
    setObjectName(QStringLiteral("transfersPanel"));
    setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable | QDockWidget::DockWidgetClosable);

    auto *container = new QWidget(this);
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    auto *headerRow = new QHBoxLayout;
    m_summary = new QLabel(tr("No active transfers"), container);
    m_cancelAllBtn = new QPushButton(tr("Cancel all"), container);
    m_clearFinishedBtn = new QPushButton(tr("Clear finished"), container);
    headerRow->addWidget(m_summary, 1);
    headerRow->addWidget(m_cancelAllBtn);
    headerRow->addWidget(m_clearFinishedBtn);
    layout->addLayout(headerRow);

    m_tree = new QTreeWidget(container);
    m_tree->setColumnCount(4);
    m_tree->setHeaderLabels({tr("Transfer"), tr("Status"), tr("Progress"), tr("Current")});
    m_tree->setRootIsDecorated(false);
    m_tree->setAlternatingRowColors(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->header()->setSectionResizeMode(ColTitle, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(ColStatus, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(ColProgress, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(ColCurrent, QHeaderView::Stretch);
    layout->addWidget(m_tree, 1);

    setWidget(container);
    setMinimumWidth(320);

    connect(m_tree, &QTreeWidget::customContextMenuRequested, this, &TransfersPanel::onContextMenuRequested);
    connect(m_cancelAllBtn, &QPushButton::clicked, this, &TransfersPanel::cancelAllTransfersRequested);
    connect(m_clearFinishedBtn, &QPushButton::clicked, this, &TransfersPanel::clearFinished);

    updateSummary();
}

void TransfersPanel::onTransferStarted(const QJsonObject &info)
{
    upsertTransfer(info);
}

void TransfersPanel::onTransferProgress(const QJsonObject &info)
{
    upsertTransfer(info);
}

void TransfersPanel::onTransferFinished(const QJsonObject &info)
{
    upsertTransfer(info);
}

void TransfersPanel::onTransferFailed(const QJsonObject &info)
{
    upsertTransfer(info);
}

void TransfersPanel::onTransferCancelled(const QJsonObject &info)
{
    upsertTransfer(info);
}

void TransfersPanel::onContextMenuRequested(const QPoint &pos)
{
    auto *item = m_tree->itemAt(pos);
    if (!item)
        return;
    if (QTreeWidgetItem *parent = item->parent())
        item = parent;

    const quint64 transferId = item->data(0, TransferIdRole).toULongLong();
    const QString status = item->data(0, StatusRole).toString();
    const QString path = item->data(0, PathRole).toString();
    const QJsonObject info = item->data(0, InfoRole).toJsonObject();
    const QString kind = info["kind"].toString();
    const QString sourceId = info["id"].toString();
    QJsonArray failedIds;
    QJsonArray failedPlaylistIds;
    QSet<qint64> seenFailedIds;
    QSet<qint64> seenPlaylistIds;
    for (const auto &value : info["failed_items"].toArray()) {
        const QJsonObject failure = value.toObject();
        const qint64 trackId = static_cast<qint64>(failure["track_id"].toDouble());
        if (trackId > 0 && !seenFailedIds.contains(trackId)) {
            seenFailedIds.insert(trackId);
            failedIds.append(trackId);
        }
        const qint64 playlistTrackId = static_cast<qint64>(
            failure["playlist_track_id"].toDouble());
        if (playlistTrackId > 0 && !seenPlaylistIds.contains(playlistTrackId)) {
            seenPlaylistIds.insert(playlistTrackId);
            failedPlaylistIds.append(playlistTrackId);
        }
    }

    QMenu menu(this);
    if (!isTerminalStatus(status)) {
        auto *cancel = menu.addAction(Icon::get(QStringLiteral("dialog-cancel")), tr("Cancel transfer"));
        connect(cancel, &QAction::triggered, this, [this, transferId] {
            emit cancelTransferRequested(transferId);
        });
    } else {
        if (!failedIds.isEmpty()
            && (kind == QLatin1String("album")
                || kind == QLatin1String("playlist")
                || kind == QLatin1String("track"))) {
            const int retryCount = kind == QLatin1String("playlist")
                    && !failedPlaylistIds.isEmpty()
                ? failedPlaylistIds.size() : failedIds.size();
            const QString retryText = retryCount == 1
                ? tr("Retry failed track")
                : tr("Retry failed tracks (%1)").arg(retryCount);
            auto *retry = menu.addAction(
                Icon::get(QStringLiteral("view-refresh")), retryText);
            const QJsonObject request{
                {"kind", kind},
                {"id", sourceId},
                {"track_ids", failedIds},
                {"playlist_track_ids", failedPlaylistIds},
                {"format_id", info["format_id"].toInt(7)},
                {"source_transfer_id", static_cast<qint64>(transferId)},
            };
            connect(retry, &QAction::triggered, this, [this, request] {
                emit retryFailedRequested(request);
            });
        }
        if (status == QLatin1String("completed") && !path.isEmpty()) {
            auto *show = menu.addAction(Icon::get(QStringLiteral("folder-txt")), tr("Show in folder"));
            connect(show, &QAction::triggered, this, [path] {
                openContainingFolder(path);
            });
            menu.addSeparator();
        }
        auto *remove = menu.addAction(Icon::get(QStringLiteral("list-remove")), tr("Remove from list"));
        connect(remove, &QAction::triggered, this, [this, transferId] {
            if (auto *item = m_items.take(transferId)) {
                delete item;
                updateSummary();
            }
        });
    }

    menu.exec(m_tree->viewport()->mapToGlobal(pos));
}

void TransfersPanel::clearFinished()
{
    for (auto it = m_items.begin(); it != m_items.end();) {
        QTreeWidgetItem *item = it.value();
        if (isTerminalStatus(item->data(0, StatusRole).toString())) {
            delete item;
            it = m_items.erase(it);
        } else {
            ++it;
        }
    }
    updateSummary();
}

void TransfersPanel::upsertTransfer(const QJsonObject &info, const QString &statusOverride)
{
    const quint64 transferId = static_cast<quint64>(info["transfer_id"].toDouble());
    if (transferId == 0)
        return;

    QTreeWidgetItem *item = m_items.value(transferId, nullptr);
    if (!item) {
        item = new QTreeWidgetItem(m_tree);
        item->setData(0, TransferIdRole, QVariant::fromValue(transferId));
        m_items.insert(transferId, item);
    }

    QJsonObject merged = item->data(0, InfoRole).toJsonObject();
    for (auto it = info.begin(); it != info.end(); ++it) {
        if (it.key() == QLatin1String("total_bytes") && it.value().isNull()) {
            // A backup attempt may have no Content-Length; do not keep the
            // previous attempt's denominator and show a bogus percentage.
            merged.remove(QStringLiteral("total_bytes"));
            continue;
        }
        if (!it.value().isUndefined() && !it.value().isNull())
            merged.insert(it.key(), it.value());
    }

    QString label = merged["label"].toString();
    if (label.isEmpty() && !item->text(ColTitle).isEmpty())
        label = item->text(ColTitle);
    if (label.isEmpty())
        label = merged["id"].toString();
    const QString rawStatus = statusOverride.isEmpty()
        ? info["status"].toString() : statusOverride;
    const QString status = rawStatus.isEmpty() ? QStringLiteral("running") : rawStatus;
    if (isTerminalStatus(status)) {
        merged.remove(QStringLiteral("total_bytes"));
        merged.remove(QStringLiteral("downloaded_bytes"));
    }

    if (status == QLatin1String("failed") && merged["kind"].toString() == QLatin1String("track")
        && merged["failed_items"].toArray().isEmpty()) {
        const qint64 trackId = merged["id"].toString().toLongLong();
        merged.insert("failed_items", QJsonArray{QJsonObject{
            {"track_id", trackId},
            {"title", label},
            {"error", info["error"].toString()},
        }});
        merged.insert("failed_tracks", 1);
    }
    const int current = merged["current"].toInt();
    const int total = merged["total_tracks"].toInt();
    const int failed = merged["failed_tracks"].toInt();
    const QString currentTrack = merged["track_title"].toString();
    const qint64 downloaded = static_cast<qint64>(merged["downloaded_bytes"].toDouble());
    const qint64 totalBytes = static_cast<qint64>(merged["total_bytes"].toDouble(-1));
    item->setData(0, InfoRole, merged);

    item->setText(ColTitle, label);
    item->setText(ColStatus, statusLabel(status, failed));
    item->setData(0, StatusRole, status);

    QString progressText;
    if (total > 0)
        progressText = tr("%1/%2").arg(current).arg(total);
    if (totalBytes > 0) {
        const int percent = qBound(0, static_cast<int>((100.0 * downloaded) / totalBytes), 100);
        progressText += progressText.isEmpty() ? QString() : QStringLiteral("  ");
        progressText += tr("%1%").arg(percent);
    }
    if (failed > 0) {
        progressText += progressText.isEmpty() ? QString() : QStringLiteral("  ");
        progressText += tr("%1 failed").arg(failed);
    }
    item->setText(ColProgress, progressText);

    QString currentText = currentTrack;
    if (status == QLatin1String("failed") || status == QLatin1String("cancelled"))
        currentText = info["error"].toString();
    else if (status == QLatin1String("completed"))
        currentText = merged["path"].toString();
    item->setText(ColCurrent, currentText);
    item->setToolTip(ColCurrent, currentText);
    item->setData(0, PathRole, status == QLatin1String("completed")
        ? merged["path"].toString() : QString());

    while (item->childCount() > 0)
        delete item->takeChild(0);
    const QJsonArray failedItems = merged["failed_items"].toArray();
    if (isTerminalStatus(status) && !failedItems.isEmpty()) {
        for (const auto &value : failedItems) {
            const QJsonObject failure = value.toObject();
            const qint64 failedTrackId = static_cast<qint64>(
                failure["track_id"].toDouble());
            QString title = failure["title"].toString();
            if (title.isEmpty())
                title = tr("Track %1").arg(failedTrackId);
            const QString error = failure["error"].toString();
            auto *child = new QTreeWidgetItem(item);
            child->setText(ColTitle, QStringLiteral("  ") + title);
            child->setText(ColStatus, tr("Failed"));
            child->setForeground(ColStatus, QColor("#d97777"));
            child->setText(ColCurrent, error);
            child->setToolTip(ColTitle, title);
            child->setToolTip(ColCurrent, error);
        }
        item->setExpanded(true);
    }

    updateSummary();
}

void TransfersPanel::updateSummary()
{
    int active = 0;
    int finished = 0;
    for (auto *item : std::as_const(m_items)) {
        if (isTerminalStatus(item->data(0, StatusRole).toString()))
            ++finished;
        else
            ++active;
    }

    if (m_items.isEmpty())
        m_summary->setText(tr("No active transfers"));
    else
        m_summary->setText(tr("%1 active  ·  %2 finished").arg(active).arg(finished));

    m_cancelAllBtn->setEnabled(active > 0);
    m_clearFinishedBtn->setEnabled(finished > 0);
}

bool TransfersPanel::isTerminalStatus(const QString &status) const
{
    return status == QLatin1String("completed")
        || status == QLatin1String("failed")
        || status == QLatin1String("cancelled");
}
