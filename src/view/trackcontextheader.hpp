#pragma once

#include "../util/colors.hpp"
#include "../util/album.hpp"
#include "../util/artworkcache.hpp"
#include "../util/clipboard.hpp"
#include "../util/style.hpp"

#include <QWidget>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QFont>
#include <QPixmap>
#include <QPushButton>
#include <QMenu>
#include <QAction>
#include <QStringList>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <functional>

/// Header strip shown above the track list when an album or playlist is open.
/// Displays album art, title, subtitle, metadata, and Play/Shuffle buttons.
class TrackContextHeader : public QWidget
{
public:
    explicit TrackContextHeader(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMinimumHeight(148);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);

        auto *hlay = new QHBoxLayout(this);
        hlay->setContentsMargins(12, 8, 12, 8);
        hlay->setSpacing(14);

        m_art = new QLabel(this);
        m_art->setFixedSize(120, 120);
        m_art->setScaledContents(true);
        m_art->setAlignment(Qt::AlignCenter);
        m_art->setStyleSheet(QStringLiteral("background: #1a1a1a; border-radius: 4px;"));
        hlay->addWidget(m_art, 0, Qt::AlignVCenter);

        auto *info = new QWidget(this);
        auto *vlay = new QVBoxLayout(info);
        vlay->setContentsMargins(0, 0, 0, 0);
        vlay->setSpacing(4);

        m_title = new QLabel(info);
        QFont tf = m_title->font();
        tf.setPointSize(tf.pointSize() + 5);
        tf.setBold(true);
        m_title->setFont(tf);
        m_title->setWordWrap(true);
        m_title->setMinimumWidth(0);
        m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        vlay->addWidget(m_title);

        m_subtitle = new QPushButton(info);
        m_subtitle->setFlat(true);
        m_subtitle->setStyleSheet(AppStyle::inlineLinkStyle());
        m_subtitle->setMinimumWidth(0);
        m_subtitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        QFont sf = m_subtitle->font();
        sf.setPointSize(sf.pointSize() + 1);
        m_subtitle->setFont(sf);
        vlay->addWidget(m_subtitle);

        m_meta = new QLabel(info);
        m_meta->setMinimumWidth(0);
        m_meta->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        QPalette mp = m_meta->palette();
        mp.setColor(QPalette::WindowText, Colors::SubduedText);
        m_meta->setPalette(mp);
        vlay->addWidget(m_meta);

        m_awardsLabel = new QLabel(info);
        m_awardsLabel->setTextFormat(Qt::RichText);
        m_awardsLabel->setOpenExternalLinks(false);
        m_awardsLabel->setTextInteractionFlags(
            Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
        m_awardsLabel->setFocusPolicy(Qt::StrongFocus);
        m_awardsLabel->setMinimumWidth(0);
        m_awardsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        QPalette ap = m_awardsLabel->palette();
        ap.setColor(QPalette::Link, Colors::QobuzOrange);
        m_awardsLabel->setPalette(ap);
        m_awardsLabel->setAccessibleName(tr("Album awards"));
        m_awardsLabel->setStyleSheet(QStringLiteral(
            "QLabel { color: #FFB232; padding: 1px 2px; border-radius: 3px; }"
            "QLabel:focus { background: #262626; color: #FFD27A; }"));
        m_awardsLabel->hide();
        vlay->addWidget(m_awardsLabel);
        QObject::connect(m_awardsLabel, &QLabel::linkActivated, this,
                [this](const QString &link) {
            const auto it = m_awardLinks.constFind(link);
            if (it != m_awardLinks.constEnd() && m_awardCallback)
                m_awardCallback(it.value());
        });

        // Play / Shuffle buttons
        auto *btnRow = new QHBoxLayout;
        btnRow->setSpacing(8);
        btnRow->setContentsMargins(0, 4, 0, 0);

        m_playBtn = new QPushButton(tr("▶  Play"), info);
        m_playBtn->setStyleSheet(AppStyle::primaryButtonStyle());
        btnRow->addWidget(m_playBtn);

        m_shuffleBtn = new QPushButton(tr("⇄  Shuffle"), info);
        m_shuffleBtn->setStyleSheet(AppStyle::outlineButtonStyle());
        btnRow->addWidget(m_shuffleBtn);

        m_favBtn = new QPushButton(tr("♡  Favourite"), info);
        m_favBtn->setStyleSheet(AppStyle::neutralButtonStyle());
        m_favBtn->hide();
        btnRow->addWidget(m_favBtn);

        m_followBtn = new QPushButton(tr("Follow"), info);
        m_followBtn->setStyleSheet(AppStyle::neutralButtonStyle());
        m_followBtn->hide();
        btnRow->addWidget(m_followBtn);

        m_downloadBtn = new QPushButton(tr("Download"), info);
        m_downloadBtn->setStyleSheet(AppStyle::neutralButtonStyle());
        m_downloadBtn->hide();
        btnRow->addWidget(m_downloadBtn);

        btnRow->addStretch();
        vlay->addLayout(btnRow);
        vlay->addStretch(1);

        hlay->addWidget(info, 1);

        setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(this, &QWidget::customContextMenuRequested, this,
                [this](const QPoint &pos) {
            showAlbumLinkContextMenu(mapToGlobal(pos));
        });
        m_title->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(m_title, &QWidget::customContextMenuRequested, this,
                [this](const QPoint &pos) {
            showAlbumLinkContextMenu(m_title->mapToGlobal(pos));
        });
        m_art->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(m_art, &QWidget::customContextMenuRequested, this,
                [this](const QPoint &pos) {
            showAlbumLinkContextMenu(m_art->mapToGlobal(pos));
        });

        QObject::connect(&ArtworkCache::instance(), &ArtworkCache::loaded, this,
                [this](const QString &url, const QPixmap &pixmap) {
            if (url == m_currentArtUrl)
                m_art->setPixmap(pixmap);
        });
        QObject::connect(&ArtworkCache::instance(), &ArtworkCache::failed, this,
                [this](const QString &url) {
            if (url == m_currentArtUrl)
                m_art->setPixmap(QPixmap());
        });
    }

    QPushButton *playButton()    { return m_playBtn; }
    QPushButton *shuffleButton() { return m_shuffleBtn; }
    QPushButton *favButton()     { return m_favBtn; }
    QPushButton *followButton()  { return m_followBtn; }
    QPushButton *downloadButton() { return m_downloadBtn; }

    QPushButton *subtitleButton() { return m_subtitle; }
    void setAwardCallback(std::function<void(const QJsonObject &)> callback)
    {
        m_awardCallback = std::move(callback);
    }
    QString albumId() const      { return m_albumId; }
    bool albumFaved() const      { return m_albumFaved; }
    qint64 artistId() const      { return m_artistId; }
    qint64 playlistId() const    { return m_playlistId; }
    bool playlistFollowed() const { return m_playlistFollowed; }
    bool playlistOwned() const    { return m_playlistOwned; }

    void setAlbum(const QJsonObject &album, bool isFaved)
    {
        m_title->setText(AlbumInfo::displayTitle(album));
        m_title->setToolTip(m_title->text());
        m_albumId = album["id"].toString();
        if (m_albumId.isEmpty() && album["id"].isDouble())
            m_albumId = QString::number(static_cast<qint64>(album["id"].toDouble()));
        m_artistId = AlbumInfo::artistId(album);
        m_subtitle->setText(AlbumInfo::artistName(album));
        m_subtitle->setEnabled(m_artistId > 0);
        m_subtitle->setCursor(m_artistId > 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        m_meta->setText(buildAlbumMeta(album));
        setAlbumAwards(album);

        setAlbumFaved(isFaved);
        m_favBtn->setEnabled(!m_albumId.isEmpty());
        m_favBtn->show();
        m_downloadBtn->setText(tr("Download Album"));
        m_downloadBtn->setEnabled(!m_albumId.isEmpty());
        m_downloadBtn->show();

        m_followBtn->hide();
        m_playlistId = 0;
        m_playlistFollowed = false;
        m_playlistOwned = false;
        fetchArt(album["image"].toObject());
        show();
    }

    void setPlaylist(const QJsonObject &playlist, bool isFollowed, bool isOwned)
    {
        m_title->setText(playlist["name"].toString());
        m_title->setToolTip(m_title->text());
        m_artistId = 0;
        m_playlistId = static_cast<qint64>(playlist["id"].toDouble());
        m_playlistFollowed = isFollowed;
        m_playlistOwned = isOwned;
        const QString desc  = playlist["description"].toString();
        const QString owner = playlist["owner"].toObject()["name"].toString();
        m_subtitle->setText(desc.isEmpty() ? owner : desc);
        m_subtitle->setEnabled(false);
        m_subtitle->setCursor(Qt::ArrowCursor);
        m_meta->setText(buildPlaylistMeta(playlist));
        m_awardLinks.clear();
        m_awardsLabel->clear();
        m_awardsLabel->hide();

        m_albumId.clear();
        m_albumFaved = false;
        m_favBtn->hide();

        if (m_playlistOwned) {
            m_followBtn->setText(tr("Owned"));
            m_followBtn->setEnabled(false);
            m_followBtn->show();
        } else {
            m_followBtn->setText(m_playlistFollowed ? tr("Unfollow") : tr("Follow"));
            m_followBtn->setEnabled(m_playlistId > 0);
            m_followBtn->show();
        }

        // Try images300 → images150 → images (API returns mosaic arrays, not image_rectangle)
        const QJsonArray imgs300 = playlist["images300"].toArray();
        const QJsonArray imgs150 = playlist["images150"].toArray();
        const QJsonArray imgs    = playlist["images"].toArray();
        const QJsonArray &best   = !imgs300.isEmpty() ? imgs300
                                 : !imgs150.isEmpty() ? imgs150 : imgs;
        if (!best.isEmpty()) {
            fetchUrl(best.first().toString());
        } else {
            m_currentArtUrl.clear();
            m_art->setPixmap(QPixmap());
        }

        m_downloadBtn->setText(tr("Download Playlist"));
        m_downloadBtn->setEnabled(m_playlistId > 0);
        m_downloadBtn->show();

        show();
    }

    void setPlaylistName(const QString &name)
    {
        if (m_playlistId > 0) {
            m_title->setText(name);
            m_title->setToolTip(name);
        }
    }

    void setPlaylistFollowed(bool followed)
    {
        m_playlistFollowed = followed;
        if (!m_playlistOwned)
            m_followBtn->setText(m_playlistFollowed ? tr("Unfollow") : tr("Follow"));
    }

    void setAlbumFaved(bool faved)
    {
        m_albumFaved = faved;
        if (faved) {
            m_favBtn->setText(tr("♥  Favourited"));
            m_favBtn->setStyleSheet(AppStyle::favoriteActiveButtonStyle());
        } else {
            m_favBtn->setText(tr("♡  Favourite"));
            m_favBtn->setStyleSheet(AppStyle::neutralButtonStyle());
        }
    }

private:
    void showAlbumLinkContextMenu(const QPoint &globalPos)
    {
        if (m_albumId.isEmpty())
            return;
        QMenu menu(this);
        auto *copyLink = menu.addAction(
            QIcon(QStringLiteral(":/res/icons/edit-copy.svg")), tr("Copy album link"));
        QObject::connect(copyLink, &QAction::triggered, this, [this] {
            Clipboard::copyAlbumUrl(m_albumId);
        });
        menu.exec(globalPos);
    }

    void setAlbumAwards(const QJsonObject &album)
    {
        m_awardLinks.clear();
        m_awardsLabel->clear();
        m_awardsLabel->hide();
        const QJsonArray awards = AlbumInfo::awards(album);
        if (awards.isEmpty())
            return;

        QStringList links;
        int shown = 0;
        for (int i = 0; i < awards.size() && shown < 3; ++i) {
            const QJsonObject award = awards.at(i).toObject();
            const QString display = AlbumInfo::awardDisplay(award);
            if (display.isEmpty())
                continue;
            QString key = AlbumInfo::awardId(award);
            if (key.isEmpty())
                key = QStringLiteral("award-%1").arg(i);
            if (m_awardLinks.contains(key))
                key = QStringLiteral("%1-%2").arg(key).arg(i);
            m_awardLinks.insert(key, award);
            links << QStringLiteral("<a href=\"%1\">★ %2</a>")
                         .arg(key.toHtmlEscaped(), display.toHtmlEscaped());
            ++shown;
        }
        if (links.isEmpty())
            return;
        if (awards.size() > shown) {
            links << QStringLiteral("<span style=\"color:#9a9a9a;\">+%1</span>")
                         .arg(awards.size() - shown);
        }
        m_awardsLabel->setText(links.join(QStringLiteral("&nbsp;&nbsp; ")));
        m_awardsLabel->setToolTip(awards.size() > shown
            ? tr("%1 awards — use Tab to reach the links").arg(awards.size()) : QString());
        m_awardsLabel->show();
    }

    void fetchArt(const QJsonObject &img)
    {
        QString url = img["large"].toString();
        if (url.isEmpty()) url = img["small"].toString();
        fetchUrl(url);
    }

    void fetchUrl(const QString &url)
    {
        if (url.isEmpty()) {
            m_currentArtUrl.clear();
            m_art->setPixmap(QPixmap());
            return;
        }
        if (url == m_currentArtUrl)
            return;
        m_currentArtUrl = url;
        const QPixmap cached = ArtworkCache::instance().pixmap(url);
        if (!cached.isNull()) {
            m_art->setPixmap(cached);
        } else {
            m_art->setPixmap(QPixmap());
            ArtworkCache::instance().request(url);
        }
    }

    static QString formatDuration(int totalSecs)
    {
        const int h = totalSecs / 3600;
        const int m = (totalSecs % 3600) / 60;
        if (h > 0)
            return QStringLiteral("%1h %2m").arg(h).arg(m);
        return QStringLiteral("%1 min").arg(m);
    }

    static QString buildAlbumMeta(const QJsonObject &album)
    {
        QStringList parts;
        const QString year = AlbumInfo::year(album);
        if (!year.isEmpty()) parts << year;
        const int tracks = album["tracks_count"].toInt();
        if (tracks > 0) parts << QStringLiteral("%1 tracks").arg(tracks);
        const int dur = static_cast<int>(album["duration"].toDouble());
        if (dur > 0) parts << formatDuration(dur);
        const int    bits = album["maximum_bit_depth"].toInt();
        const double rate = album["maximum_sampling_rate"].toDouble();
        if (bits > 0 && rate > 0) {
            const QString rateStr = (rate == static_cast<int>(rate))
                ? QString::number(static_cast<int>(rate))
                : QString::number(rate, 'g', 4);
            parts << QStringLiteral("%1-bit / %2 kHz").arg(bits).arg(rateStr);
        }
        return parts.join(QStringLiteral("  ·  "));
    }

    static QString buildPlaylistMeta(const QJsonObject &playlist)
    {
        QStringList parts;
        const int tracks = playlist["tracks_count"].toInt();
        if (tracks > 0) parts << QStringLiteral("%1 tracks").arg(tracks);
        const int dur = static_cast<int>(playlist["duration"].toDouble());
        if (dur > 0) parts << formatDuration(dur);
        return parts.join(QStringLiteral("  ·  "));
    }

    QLabel                *m_art        = nullptr;
    QLabel                *m_title      = nullptr;
    QPushButton           *m_subtitle   = nullptr;
    QLabel                *m_meta       = nullptr;
    QLabel                *m_awardsLabel = nullptr;
    QHash<QString, QJsonObject> m_awardLinks;
    std::function<void(const QJsonObject &)> m_awardCallback;
    QPushButton           *m_playBtn    = nullptr;
    QPushButton           *m_shuffleBtn = nullptr;
    QPushButton           *m_favBtn     = nullptr;
    QPushButton           *m_followBtn  = nullptr;
    QPushButton           *m_downloadBtn = nullptr;
    QString                m_currentArtUrl;
    QString                m_albumId;
    bool                   m_albumFaved = false;
    qint64                 m_artistId   = 0;
    qint64                 m_playlistId = 0;
    bool                   m_playlistFollowed = false;
    bool                   m_playlistOwned = false;
};
