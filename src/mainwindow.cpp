#include "mainwindow.hpp"
#include "dialog/login.hpp"
#include "dialog/settings.hpp"
#include "util/settings.hpp"
#include "util/icon.hpp"
#include "view/lyricsdock.hpp"

#ifdef USE_DBUS
#include "backend/mpris.hpp"
#endif

#include <QApplication>
#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAbstractItemView>
#include <QComboBox>
#include <QMenuBar>
#include <QSlider>
#include <QMenu>
#include <QAction>
#include <QShortcut>
#include <QStatusBar>
#include <QLabel>
#include <QLineEdit>
#include <QDateTime>
#include <QMessageBox>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCloseEvent>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <algorithm>

namespace
{
constexpr int kWindowStateVersion = 1;
}

MainWindow::MainWindow(QobuzBackend *backend, QWidget *parent)
    : QMainWindow(parent)
    , m_backend(backend)
{
    setWindowTitle(QStringLiteral("Qobuz"));
    setMinimumSize(800, 500);
    resize(defaultSize());
    m_rememberLogin = AppSettings::instance().rememberLogin();

    // ---- Queue (owned here, shared with toolbar and track list) ----
    m_queue = new PlayQueue(this);
    m_playbackController = new PlaybackController(m_backend, m_queue, this);
    connect(m_playbackController, &PlaybackController::errorOccurred,
            this, [this](const QString &message) {
        statusBar()->showMessage(message, 6000);
    });
    m_queueSaveTimer = new QTimer(this);
    m_queueSaveTimer->setSingleShot(true);
    m_queueSaveTimer->setInterval(300);
    connect(m_queueSaveTimer, &QTimer::timeout, this, &MainWindow::saveQueueState);
    connect(m_queue, &PlayQueue::queueChanged, this, &MainWindow::scheduleQueueSave);
    m_queuePositionTimer = new QTimer(this);
    m_queuePositionTimer->setInterval(5000);
    connect(m_queuePositionTimer, &QTimer::timeout, this, [this] {
        if (m_signedIn && m_queue->totalSize() > 0
            && m_backend->state() != 0) {
            saveQueuePosition();
        }
    });
    m_queuePositionTimer->start();

    // Scrobbler listens to backend playback lifecycle signals.
    setupScrobbler();

    // ---- Toolbar ----
    m_toolBar = new MainToolBar(m_backend, m_queue, m_playbackController, this);
    addToolBar(Qt::TopToolBarArea, m_toolBar);

    // ---- Central content ----
    m_content = new MainContent(m_backend, m_queue, this);
    setCentralWidget(m_content);

    setupDocks();
    m_defaultWindowState = saveState(kWindowStateVersion);
    restoreWindowLayout();
    setupMenuBar();
    statusBar()->showMessage(tr("Ready"));
    setupGapless();
    setupMpris();
    connectBackendSignals();
    connectLibrarySignals();
    connectContentSignals();
    connectToolbarSignals();
    updateNavigationActions();
    qApp->installEventFilter(this);

    // Ctrl+F opens search panel and focuses the search box
    auto *searchShortcut = new QShortcut(QKeySequence::Find, this);
    connect(searchShortcut, &QShortcut::activated, this, [this] {
        if (!m_sidePanel->isVisible())
            m_sidePanel->setVisible(true);
        m_sidePanel->focusSearchBox();
    });

    // Apply playback options from saved settings
    m_backend->setReplayGain(AppSettings::instance().replayGainEnabled());
    m_backend->setGapless(AppSettings::instance().gaplessEnabled());

    tryRestoreSession();
}

MainWindow::~MainWindow()
{
    qApp->removeEventFilter(this);
}

void MainWindow::setupDocks()
{
    // ---- Library dock (left) ----
    m_library = new List::Library(m_backend, this);
    m_libraryDock = new QDockWidget(tr("Library"), this);
    m_libraryDock->setObjectName(QStringLiteral("libraryDock"));
    m_libraryDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    m_libraryDock->setWidget(m_library);
    m_libraryDock->setMinimumWidth(150);
    addDockWidget(Qt::LeftDockWidgetArea, m_libraryDock);

    // ---- Now-playing context dock (left, below library) ----
    m_contextView = new Context::View(m_backend, this);
    addDockWidget(Qt::LeftDockWidgetArea, m_contextView);

    // ---- Queue panel (right) ----
    m_queuePanel = new QueuePanel(m_backend, m_queue, this);
    m_queuePanel->hide();
    addDockWidget(Qt::RightDockWidgetArea, m_queuePanel);

    // ---- Lyrics pane (right, tabbed with Queue, hidden by default) ----
    m_lyricsDock = new LyricsDock(m_backend, this);
    m_lyricsDock->hide();
    addDockWidget(Qt::RightDockWidgetArea, m_lyricsDock);
    tabifyDockWidget(m_queuePanel, m_lyricsDock);
    connect(m_lyricsDock, &QDockWidget::visibilityChanged, this,
            [this](bool visible) {
        if (m_contextView)
            m_contextView->setLyricsVisible(visible);
    });

    m_transfersPanel = new TransfersPanel(this);
    m_transfersPanel->hide();
    addDockWidget(Qt::RightDockWidgetArea, m_transfersPanel);

    // ---- Search side panel (right) ----
    m_sidePanel = new SidePanel::View(m_backend, m_queue, this);
    m_sidePanel->hide();
    addDockWidget(Qt::RightDockWidgetArea, m_sidePanel);

    for (QDockWidget *dock : layoutDocks())
        dock->installEventFilter(this);
}

QVector<QDockWidget *> MainWindow::layoutDocks() const
{
    return {
        m_libraryDock,
        m_contextView,
        m_queuePanel,
        m_lyricsDock,
        m_transfersPanel,
        m_sidePanel,
    };
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonPress
        || event->type() == QEvent::MouseButtonRelease) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::BackButton || mouse->button() == Qt::ForwardButton) {
            QWidget *target = qobject_cast<QWidget *>(watched);
            if (target && isVisible() && isActiveWindow() && !m_loginDialogOpen
                && (target == this || isAncestorOf(target))) {
                if (event->type() == QEvent::MouseButtonPress) {
                    if (mouse->button() == Qt::BackButton)
                        goBack();
                    else
                        goForward();
                }
                return true;
            }
        }
    }
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Space && !key->isAutoRepeat()
            && !key->modifiers()) {
            QWidget *focus = QApplication::focusWidget();
            if (!m_loginDialogOpen && !QApplication::activeModalWidget()
                && !QApplication::activePopupWidget()
                && !qobject_cast<QLineEdit *>(focus)
                && !qobject_cast<QAbstractSpinBox *>(focus)
                && !qobject_cast<QAbstractButton *>(focus)
                && !qobject_cast<QComboBox *>(focus)
                && !qobject_cast<QSlider *>(focus)
                && !qobject_cast<QAbstractItemView *>(focus)) {
                m_playbackController->togglePlayPause();
                return true;
            }
        }
        if (key->key() == Qt::Key_Back || key->key() == Qt::Key_Forward) {
            QWidget *target = qobject_cast<QWidget *>(watched);
            if (target && isVisible() && isActiveWindow() && !m_loginDialogOpen
                && (target == this || isAncestorOf(target))) {
                if (key->key() == Qt::Key_Back)
                    goBack();
                else
                    goForward();
                return true;
            }
        }
    }
    if (event->type() == QEvent::Resize) {
        if (auto *dock = qobject_cast<QDockWidget *>(watched))
            rememberDockSize(dock);
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::rememberDockSize(QDockWidget *dock)
{
    if (!dock || dock->isFloating() || !dock->isVisible())
        return;
    const QString name = dock->objectName();
    const QSize size = dock->size();
    if (!name.isEmpty() && size.width() > 0 && size.height() > 0)
        m_dockSizes.insert(name, size);
}

int MainWindow::currentLibraryDockWidth() const
{
    if (!m_libraryDock || m_libraryDock->isFloating())
        return -1;
    return m_libraryDock->width();
}

void MainWindow::restoreLibraryDockWidth(int width)
{
    if (width <= 0)
        return;

    QTimer::singleShot(0, this, [this, width] {
        if (!m_libraryDock || m_libraryDock->isFloating())
            return;
        resizeDocks(QList<QDockWidget *>{m_libraryDock},
                    QList<int>{width},
                    Qt::Horizontal);
    });
}

void MainWindow::restoreWindowLayout()
{
    AppSettings &settings = AppSettings::instance();

    m_dockSizes.clear();
    for (QDockWidget *dock : layoutDocks()) {
        if (!dock)
            continue;
        const QString name = dock->objectName();
        QSize size = settings.dockSize(name);
        if (size.width() <= 0 && size.height() <= 0 && dock == m_libraryDock) {
            const int legacyWidth = settings.libraryDockWidth();
            if (legacyWidth > 0)
                size = QSize(legacyWidth, 0);
        }
        if (size.width() > 0 || size.height() > 0)
            m_dockSizes.insert(name, size);
    }

    const QByteArray geometry = settings.windowGeometry();
    if (!geometry.isEmpty())
        restoreGeometry(geometry);

    const QByteArray state = settings.windowState();
    if (!state.isEmpty())
        restoreState(state, kWindowStateVersion);

    // Apply after the first layout pass and once more after queued window
    // show/resize events so stacked dock heights settle correctly.
    QTimer::singleShot(0, this, [this] {
        restoreDockSizes();
        QTimer::singleShot(0, this, &MainWindow::restoreDockSizes);
    });
}

void MainWindow::restoreDockSizes()
{
    const AppSettings &settings = AppSettings::instance();
    QHash<int, QList<QDockWidget *>> horizontalDocks;
    QHash<int, QList<int>> horizontalSizes;
    QHash<int, QList<QDockWidget *>> verticalDocks;
    QHash<int, QList<int>> verticalSizes;

    for (QDockWidget *dock : layoutDocks()) {
        if (!dock || dock->isFloating() || dock->isHidden())
            continue;
        const Qt::DockWidgetArea area = dockWidgetArea(dock);
        if (area == Qt::NoDockWidgetArea)
            continue;

        QSize size = settings.dockSize(dock->objectName());
        if (size.width() <= 0 && size.height() <= 0 && dock == m_libraryDock) {
            const int legacyWidth = settings.libraryDockWidth();
            if (legacyWidth > 0)
                size = QSize(legacyWidth, 0);
        }

        const auto inSameTabGroup = [&](const QList<QDockWidget *> &docks) {
            for (QDockWidget *existing : docks) {
                if (tabifiedDockWidgets(existing).contains(dock)
                    || tabifiedDockWidgets(dock).contains(existing))
                    return true;
            }
            return false;
        };
        if (size.width() > 0 && !inSameTabGroup(horizontalDocks[area])) {
            horizontalDocks[area].append(dock);
            horizontalSizes[area].append(size.width());
        }
        if (size.height() > 0 && !inSameTabGroup(verticalDocks[area])) {
            verticalDocks[area].append(dock);
            verticalSizes[area].append(size.height());
        }
    }

    for (auto it = horizontalDocks.cbegin(); it != horizontalDocks.cend(); ++it)
        resizeDocks(it.value(), horizontalSizes.value(it.key()), Qt::Horizontal);
    for (auto it = verticalDocks.cbegin(); it != verticalDocks.cend(); ++it)
        resizeDocks(it.value(), verticalSizes.value(it.key()), Qt::Vertical);
}

void MainWindow::saveWindowLayout() const
{
    AppSettings &settings = AppSettings::instance();
    settings.setWindowGeometry(saveGeometry());
    settings.setWindowState(saveState(kWindowStateVersion));

    QHash<QString, QSize> sizes = m_dockSizes;
    for (QDockWidget *dock : layoutDocks()) {
        if (!dock || dock->isFloating())
            continue;
        if (dock->isVisible()) {
            const QSize size = dock->size();
            if (size.width() > 0 && size.height() > 0)
                sizes.insert(dock->objectName(), size);
        }
        const QSize saved = sizes.value(dock->objectName());
        if (saved.width() > 0 && saved.height() > 0)
            settings.setDockSize(dock->objectName(), saved);
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_signedIn)
        saveQueueState();
    saveWindowLayout();
    QMainWindow::closeEvent(event);
}

void MainWindow::setupScrobbler()
{
    m_scrobbler = new LastFmScrobbler(this);
    connect(m_backend, &QobuzBackend::trackChanged,
            m_scrobbler, &LastFmScrobbler::onTrackStarted);
    connect(m_backend, &QobuzBackend::positionChanged,
            m_scrobbler, &LastFmScrobbler::onPositionChanged);
    connect(m_backend, &QobuzBackend::trackFinished,
            m_scrobbler, &LastFmScrobbler::onTrackFinished);
}

void MainWindow::setupGapless()
{
    // Gapless prefetch and handoff are coordinated by PlaybackController.
}

void MainWindow::setupMpris()
{
#ifdef USE_DBUS
    m_mpris = new Mpris(this);
    connect(m_mpris->player(), &MprisPlayerAdaptor::playRequested, this, [this] {
        const int state = m_backend->state();
        if (state == 2)
            m_backend->resume();
        else if (state == 0)
            m_playbackController->togglePlayPause();
    });
    connect(m_mpris->player(), &MprisPlayerAdaptor::pauseRequested, m_backend, &QobuzBackend::pause);
    connect(m_mpris->player(), &MprisPlayerAdaptor::playPauseRequested,
            m_playbackController, &PlaybackController::togglePlayPause);
    connect(m_mpris->player(), &MprisPlayerAdaptor::stopRequested,
            m_playbackController, &PlaybackController::stop);
    connect(m_mpris->player(), &MprisPlayerAdaptor::nextRequested,
            m_playbackController, &PlaybackController::playNext);
    connect(m_mpris->player(), &MprisPlayerAdaptor::previousRequested,
            m_playbackController, &PlaybackController::playPrevious);
    connect(m_mpris->player(), &MprisPlayerAdaptor::seekRequested, m_backend, [this](qlonglong offsetMicroseconds) {
        const qint64 currentMs = static_cast<qint64>(m_backend->positionMs());
        const qint64 newPos = qMax<qint64>(0, currentMs + offsetMicroseconds / 1000LL);
        m_backend->seekMs(static_cast<quint64>(newPos));
    });
    connect(m_mpris->player(), &MprisPlayerAdaptor::seekToRequested, m_backend, [this](qlonglong positionMicroseconds) {
        m_backend->seekMs(static_cast<quint64>(qMax<qlonglong>(0, positionMicroseconds / 1000LL)));
    });
    connect(m_mpris->player(), &MprisPlayerAdaptor::volumeChangeRequested, m_backend, [this](double vol) {
        m_backend->setVolume(vol * 100);
    });

    connect(m_backend, &QobuzBackend::stateChanged, this, [this](const QString &state) {
        if (state == "playing") m_mpris->player()->setPlaybackStatus("Playing");
        else if (state == "paused") m_mpris->player()->setPlaybackStatus("Paused");
        else m_mpris->player()->setPlaybackStatus("Stopped");
    });
    connect(m_backend, &QobuzBackend::positionChanged, this, [this](quint64 pos) {
        m_mpris->player()->updatePosition(pos);
    });
    auto updateMprisNav = [this] {
        m_mpris->player()->setCanGoNext(m_queue->canGoNext());
        m_mpris->player()->setCanGoPrevious(m_queue->canGoPrev());
    };
    connect(m_queue, &PlayQueue::queueChanged, this, updateMprisNav);
    updateMprisNav();
#endif
}

void MainWindow::connectBackendSignals()
{
    connect(m_backend, &QobuzBackend::loginSuccess,   this, &MainWindow::onLoginSuccess);
    connect(m_backend, &QobuzBackend::loginError,     this, &MainWindow::onLoginError);
    connect(m_backend, &QobuzBackend::authRefreshSuccess,
            this, &MainWindow::handleAuthRefreshSuccess);
    connect(m_backend, &QobuzBackend::authRefreshFailed,
            this, &MainWindow::handleAuthRefreshFailed);
    connect(m_backend, &QobuzBackend::authExpired,
            this, &MainWindow::handleAuthExpired);
    connect(m_backend, &QobuzBackend::userLoaded, this, [this](const QJsonObject &user) {
        if (!m_signedIn)
            return;
        const qint64 id = static_cast<qint64>(user["id"].toDouble());
        if (id > 0) {
            AppSettings::instance().setUserId(id);
            m_library->refresh();  // re-load playlists with correct ownership now
        }
    });
    connect(m_backend, &QobuzBackend::favTracksLoaded,  this, &MainWindow::onFavTracksLoaded);
    connect(m_backend, &QobuzBackend::favAlbumsLoaded,  this, &MainWindow::onFavAlbumsLoaded);
    connect(m_backend, &QobuzBackend::favArtistsLoaded, this, &MainWindow::onFavArtistsLoaded);
    connect(m_backend, &QobuzBackend::favTracksFailed,  this, &MainWindow::onFavTracksFailed);
    connect(m_backend, &QobuzBackend::favAlbumsFailed,  this, &MainWindow::onFavAlbumsFailed);
    connect(m_backend, &QobuzBackend::favArtistsFailed, this, &MainWindow::onFavArtistsFailed);
    connect(m_backend, &QobuzBackend::albumLoaded,      this, &MainWindow::onAlbumLoaded);
    connect(m_backend, &QobuzBackend::artistLoaded,     this, &MainWindow::onArtistLoaded);
    connect(m_backend, &QobuzBackend::artistReleasesLoaded,
            m_content, &MainContent::updateArtistReleases);
    connect(m_backend, &QobuzBackend::artistReleasesFailed,
            m_content, &MainContent::onArtistReleasesFailed);
    connect(m_backend, &QobuzBackend::deepShuffleTracksLoaded,
            m_content, &MainContent::onDeepShuffleTracks);
    connect(m_backend, &QobuzBackend::playlistLoaded,   this, &MainWindow::onPlaylistLoaded);
    connect(m_backend, &QobuzBackend::playlistPageFailed, this,
            [this](qint64 playlistId, int offset, const QString &error) {
        if (m_currentNav.type != NavType::Playlist || m_currentNav.numericId != playlistId)
            return;
        m_content->tracksList()->onPlaylistPageFailed(playlistId, offset, error);
        statusBar()->showMessage(tr("Could not load more playlist tracks: %1").arg(error), 6000);
    });
    connect(m_backend, &QobuzBackend::playlistCreated,   this, &MainWindow::onPlaylistCreated);
    connect(m_backend, &QobuzBackend::playlistUpdated, this,
            [this](qint64 playlistId, const QString &name) {
        m_library->refresh();
        m_content->setCurrentPlaylistName(playlistId, name);
        statusBar()->showMessage(tr("Playlist renamed to '%1'").arg(name), 4000);
    });
    connect(m_backend, &QobuzBackend::playlistDuplicated, this,
            [this](const QJsonObject &playlist) {
        statusBar()->showMessage(
            tr("Playlist duplicated: %1").arg(playlist["name"].toString()), 4000);
    });
    connect(m_backend, &QobuzBackend::playlistTrackAdded, this, [this](qint64 playlistId) {
        // Refresh the currently shown playlist only; a stale track view must
        // not cancel an album/artist navigation already in flight.
        if (m_currentNav.type == NavType::Playlist && m_currentNav.numericId == playlistId)
            m_backend->getPlaylist(playlistId);
        statusBar()->showMessage(tr("Track added to playlist"), 3000);
    });
    connect(m_backend, &QobuzBackend::playlistDeleted, this, [this](const QJsonObject &result) {
        const qint64 deletedId = static_cast<qint64>(result["playlist_id"].toDouble());
        if (deletedId <= 0)
            return;
        auto matchesDeleted = [deletedId](const NavEntry &entry) {
            return entry.type == NavType::Playlist && entry.numericId == deletedId;
        };
        m_navHistory.erase(
            std::remove_if(m_navHistory.begin(), m_navHistory.end(), matchesDeleted),
            m_navHistory.end());
        m_forwardHistory.erase(
            std::remove_if(m_forwardHistory.begin(), m_forwardHistory.end(), matchesDeleted),
            m_forwardHistory.end());
        if (!matchesDeleted(m_currentNav)) {
            updateNavigationActions();
            return;
        }
        m_backend->invalidatePendingNavigation();
        m_currentNav = NavEntry{};
        m_content->showWelcome();
        m_library->setActiveItem(List::Library::ActiveItem::None);
        updateNavigationActions();
        statusBar()->showMessage(tr("Playlist deleted"), 3000);
    });
    connect(m_backend, &QobuzBackend::playlistSubscribed, this, [this](qint64 playlistId) {
        m_userPlaylistIds.insert(playlistId);
        m_library->refresh();
        if (m_currentNav.type == NavType::Playlist && m_currentNav.numericId == playlistId)
            m_content->setCurrentPlaylistFollowed(true);
        statusBar()->showMessage(tr("Playlist followed"), 3000);
    });
    connect(m_backend, &QobuzBackend::playlistUnsubscribed, this, [this](qint64 playlistId) {
        m_userPlaylistIds.remove(playlistId);
        m_library->refresh();
        if (m_currentNav.type == NavType::Playlist && m_currentNav.numericId == playlistId)
            m_content->setCurrentPlaylistFollowed(false);
        statusBar()->showMessage(tr("Playlist unfollowed"), 3000);
    });
    connect(m_backend, &QobuzBackend::trackChanged,   this, &MainWindow::onTrackChanged);
    connect(m_backend, &QobuzBackend::downloadStarted, this, &MainWindow::onDownloadStarted);
    connect(m_backend, &QobuzBackend::downloadProgress, this, &MainWindow::onDownloadProgress);
    connect(m_backend, &QobuzBackend::downloadFinished, this, &MainWindow::onDownloadFinished);
    connect(m_backend, &QobuzBackend::downloadFailed, this, &MainWindow::onDownloadFailed);
    connect(m_backend, &QobuzBackend::downloadCancelled, m_transfersPanel, &TransfersPanel::onTransferCancelled);
    connect(m_backend, &QobuzBackend::downloadCancelled, this, [this](const QJsonObject &info) {
        statusBar()->showMessage(tr("Download cancelled: %1").arg(info["label"].toString()), 5000);
    });
    connect(m_backend, &QobuzBackend::error, this, [this](const QString &msg) {
        statusBar()->showMessage(tr("Error: %1").arg(msg), 6000);
    });
}

void MainWindow::connectLibrarySignals()
{
    connect(m_library, &List::Library::userPlaylistIdsChanged,
            this, [this](const QSet<qint64> &playlistIds) {
        m_userPlaylistIds = playlistIds;
        const qint64 currentPlaylistId = m_content->tracksList()->playlistId();
        if (currentPlaylistId > 0)
            m_content->setCurrentPlaylistFollowed(m_userPlaylistIds.contains(currentPlaylistId));
    });
    connect(m_library, &List::Library::userPlaylistsChanged,
            this, &MainWindow::onUserPlaylistsChanged);
    connect(m_library, &List::Library::openPlaylistDeleted,
            this, [this] {
        const int libraryWidth = currentLibraryDockWidth();
        m_currentNav = NavEntry{};
        m_content->showWelcome();
        m_library->setActiveItem(List::Library::ActiveItem::None);
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Playlist deleted"), 3000);
    });

    // ---- Library → backend ----
    connect(m_library, &List::Library::favTracksRequested, this, [this] {
        navigateTo({NavType::FavTracks, {}, 0});
        m_showFavTracksOnLoad = true;
        m_content->showFavTracksLoading();
        m_backend->getFavTracks(0, 500);
        statusBar()->showMessage(tr("Loading favorite tracks…"));
    });
    connect(m_library, &List::Library::favAlbumsRequested, this, [this] {
        navigateTo({NavType::FavAlbums, {}, 0});
        m_showFavAlbumsOnLoad = true;
        m_content->showFavAlbumsLoading();
        m_backend->getFavAlbums(0, 100);
        statusBar()->showMessage(tr("Loading favorite albums…"));
    });
    connect(m_library, &List::Library::favArtistsRequested, this, [this] {
        navigateTo({NavType::FavArtists, {}, 0});
        m_showFavArtistsOnLoad = true;
        m_content->showFavArtistsLoading();
        m_backend->getFavArtists(0, 100);
        statusBar()->showMessage(tr("Loading favorite artists…"));
    });
    connect(m_library, &List::Library::playlistRequested,
            this, [this](qint64 id, const QString &name) {
        navigateTo({NavType::Playlist, {}, id});
        m_backend->getPlaylist(id);
        statusBar()->showMessage(tr("Loading playlist: %1…").arg(name));
    });
    connect(m_library, &List::Library::playlistDownloadRequested,
            this, [this](qint64 id, const QString &name) {
        m_backend->downloadPlaylist(id, AppSettings::instance().downloadFormat());
        statusBar()->showMessage(tr("Downloading playlist: %1…").arg(name));
    });
    connect(m_library, &List::Library::playlistRenameRequested,
            this, [this](qint64 id, const QString &name) {
        m_backend->renamePlaylist(id, name);
        statusBar()->showMessage(tr("Renaming playlist…"), 3000);
    });
    connect(m_library, &List::Library::playlistDuplicateRequested,
            this, [this](qint64 id, const QString &name) {
        m_backend->duplicatePlaylist(id, name);
        statusBar()->showMessage(tr("Duplicating playlist…"), 3000);
    });
    connect(m_library, &List::Library::browseGenresRequested, this, [this] {
        navigateTo({NavType::Genres, {}, 0});
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showGenreBrowser();
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Browse Genres"));
    });
    connect(m_library, &List::Library::browseAwardsRequested, this, [this] {
        navigateTo({NavType::Awards, {}, 0});
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showAwards();
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Awards"));
    });
    connect(m_library, &List::Library::browsePlaylistsRequested, this, [this] {
        navigateTo({NavType::Playlists, {}, 0});
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showPlaylistBrowser();
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Browse Playlists"));
    });
}

void MainWindow::connectContentSignals()
{
    // ---- Track list → playback / playlist management ----
    connect(m_content->tracksList(), &List::Tracks::playTrackRequested,
            this, &MainWindow::onPlayTrackRequested);
    connect(m_content->tracksList(), &List::Tracks::downloadTracksRequested,
            this, [this](const QVector<qint64> &trackIds) {
        const int formatId = AppSettings::instance().downloadFormat();
        for (qint64 trackId : trackIds)
            m_backend->downloadTrack(trackId, formatId);
        statusBar()->showMessage(
            trackIds.size() == 1
                ? tr("Downloading track…")
                : tr("Downloading %1 tracks…").arg(trackIds.size()));
    });
    connect(m_content->tracksList(), &List::Tracks::addToPlaylistRequested,
            this, [this](qint64 trackId, qint64 playlistId) {
        m_backend->addTrackToPlaylist(playlistId, trackId);
        statusBar()->showMessage(tr("Adding track to playlist…"), 3000);
    });
    connect(m_content->tracksList(), &List::Tracks::removeFromPlaylistRequested,
            this, [this](qint64 playlistId, qint64 playlistTrackId) {
        m_backend->deleteTrackFromPlaylist(playlistId, playlistTrackId);
        statusBar()->showMessage(tr("Removing track from playlist…"), 3000);
    });
    connect(m_content->artistView(), &ArtistView::downloadTracksRequested,
            this, [this](const QVector<qint64> &trackIds) {
        const int formatId = AppSettings::instance().downloadFormat();
        for (qint64 trackId : trackIds)
            m_backend->downloadTrack(trackId, formatId);
        statusBar()->showMessage(
            trackIds.size() == 1
                ? tr("Downloading track…")
                : tr("Downloading %1 tracks…").arg(trackIds.size()));
    });
    connect(m_content->artistView(), &ArtistView::addToPlaylistRequested,
            this, [this](qint64 trackId, qint64 playlistId) {
        m_backend->addTrackToPlaylist(playlistId, trackId);
        statusBar()->showMessage(tr("Adding track to playlist…"), 3000);
    });
    connect(m_content, &MainContent::favTrackRequested,
            this, &MainWindow::setTrackFavorite);
    connect(m_content, &MainContent::favTracksLoadMoreRequested, this,
            [this](int offset, int limit) {
        m_backend->getFavTracks(static_cast<quint32>(offset), static_cast<quint32>(limit));
        statusBar()->showMessage(tr("Loading more favorite tracks…"));
    });
    connect(m_content, &MainContent::favTracksRetryRequested, this,
            [this](int offset, int limit) {
        if (offset <= 0) {
            m_showFavTracksOnLoad = true;
            m_content->showFavTracksLoading();
        }
        m_backend->getFavTracks(static_cast<quint32>(offset), static_cast<quint32>(limit));
        statusBar()->showMessage(tr("Loading favorite tracks…"));
    });
    connect(m_content, &MainContent::favAlbumsLoadMoreRequested, this,
            [this](int offset, int limit) {
        m_backend->getFavAlbums(static_cast<quint32>(offset), static_cast<quint32>(limit));
        statusBar()->showMessage(tr("Loading more favorite albums…"));
    });
    connect(m_content, &MainContent::favAlbumsRetryRequested, this,
            [this](int offset, int limit) {
        if (offset <= 0) {
            m_showFavAlbumsOnLoad = true;
            m_content->showFavAlbumsLoading();
        }
        m_backend->getFavAlbums(static_cast<quint32>(offset), static_cast<quint32>(limit));
        statusBar()->showMessage(tr("Loading favorite albums…"));
    });
    connect(m_content, &MainContent::favArtistsLoadMoreRequested, this,
            [this](int offset, int limit) {
        m_backend->getFavArtists(static_cast<quint32>(offset), static_cast<quint32>(limit));
        statusBar()->showMessage(tr("Loading more favorite artists…"));
    });
    connect(m_content, &MainContent::favArtistsRetryRequested, this,
            [this](int offset, int limit) {
        if (offset <= 0) {
            m_showFavArtistsOnLoad = true;
            m_content->showFavArtistsLoading();
        }
        m_backend->getFavArtists(static_cast<quint32>(offset), static_cast<quint32>(limit));
        statusBar()->showMessage(tr("Loading favorite artists…"));
    });

    // ---- Search panel ----
    connect(m_sidePanel, &SidePanel::View::albumSelected,
            this, &MainWindow::onSearchAlbumSelected);
    connect(m_sidePanel, &SidePanel::View::artistSelected,
            this, &MainWindow::onSearchArtistSelected);
    connect(m_sidePanel, &SidePanel::View::trackPlayRequested,
            this, &MainWindow::onPlayTrackRequested);
    connect(m_sidePanel, &SidePanel::View::addToPlaylistRequested,
            this, [this](qint64 trackId, qint64 playlistId) {
        m_backend->addTrackToPlaylist(playlistId, trackId);
        statusBar()->showMessage(tr("Adding track to playlist..."), 3000);
    });
    connect(m_sidePanel, &SidePanel::View::favTrackRequested,
            this, &MainWindow::setTrackFavorite);
    connect(m_sidePanel, &SidePanel::View::favAlbumRequested,
            this, [this](const QString &albumId) {
        setAlbumFavorite(albumId, true);
    });
    connect(m_sidePanel, &SidePanel::View::unfavAlbumRequested,
            this, [this](const QString &albumId) {
        setAlbumFavorite(albumId, false);
    });
    connect(m_sidePanel, &SidePanel::View::downloadTrackRequested,
            this, [this](qint64 trackId) {
        m_backend->downloadTrack(trackId, AppSettings::instance().downloadFormat());
        statusBar()->showMessage(tr("Downloading track…"));
    });
    connect(m_sidePanel, &SidePanel::View::downloadAlbumRequested,
            this, [this](const QString &albumId) {
        m_backend->downloadAlbum(albumId, AppSettings::instance().downloadFormat());
        statusBar()->showMessage(tr("Downloading album…"));
    });

    // ---- Album / artist navigation from content views ----
    connect(m_content, &MainContent::albumRequested,
            this, &MainWindow::onSearchAlbumSelected);
    connect(m_content, &MainContent::artistRequested,
            this, &MainWindow::onSearchArtistSelected);
    connect(m_content, &MainContent::albumFavoriteToggled,
            this, &MainWindow::setAlbumFavorite);
    connect(m_content, &MainContent::playlistRequested,
            this, [this](qint64 playlistId) {
        navigateTo({NavType::Playlist, {}, playlistId});
        m_backend->getPlaylist(playlistId);
        statusBar()->showMessage(tr("Loading playlist…"));
    });
    connect(m_content, &MainContent::downloadAlbumRequested,
            this, [this](const QString &albumId) {
        m_backend->downloadAlbum(albumId, AppSettings::instance().downloadFormat());
        statusBar()->showMessage(tr("Downloading album…"));
    });
    connect(m_content, &MainContent::downloadPlaylistRequested,
            this, [this](qint64 playlistId) {
        m_backend->downloadPlaylist(playlistId, AppSettings::instance().downloadFormat());
        statusBar()->showMessage(tr("Downloading playlist…"));
    });
    connect(m_content, &MainContent::playlistFollowToggled,
            this, [this](qint64 playlistId, bool follow) {
        if (follow)
            m_backend->subscribePlaylist(playlistId);
        else
            m_backend->unsubscribePlaylist(playlistId);
    });
    connect(m_content, &MainContent::playTrackRequested,
            this, &MainWindow::onPlayTrackRequested);
    connect(m_content, &MainContent::awardRequested, this,
            [this](const QString &awardId, const QString &awardName,
                   const QString &publication) {
        NavEntry entry{NavType::Awards, awardId, 0};
        entry.awardName = awardName;
        entry.awardPublication = publication;
        navigateTo(entry);
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showAwards(awardId, awardName, publication);
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(awardName.isEmpty()
            ? tr("Awards") : tr("Award: %1").arg(awardName));
    });
    connect(m_content->artistView(), &ArtistView::artistFavoriteChanged,
            this, [this](qint64 artistId, bool favorite) {
        const bool wasFav = m_favArtistIds.contains(artistId);
        if (favorite && !wasFav) {
            m_favArtistIds.insert(artistId);
            ++m_favArtistTotal;
        } else if (!favorite && wasFav) {
            m_favArtistIds.remove(artistId);
            if (m_favArtistTotal > 0)
                --m_favArtistTotal;
        }
        m_content->setFavArtistIds(m_favArtistIds);
        m_library->setFavArtistCount(m_favArtistTotal);
    });

    // ---- Now-playing context dock ----
    connect(m_contextView, &Context::View::albumRequested,
            this, &MainWindow::onSearchAlbumSelected);
    connect(m_contextView, &Context::View::artistRequested,
            this, &MainWindow::onSearchArtistSelected);
    connect(m_contextView, &Context::View::favTrackRequested,
            this, [this](qint64 trackId) { setTrackFavorite(trackId, true); });
    connect(m_contextView, &Context::View::unfavTrackRequested,
            this, [this](qint64 trackId) { setTrackFavorite(trackId, false); });
    connect(m_contextView, &Context::View::lyricsVisibilityRequested,
            this, [this](bool visible) {
        if (!m_lyricsDock)
            return;
        if (visible) {
            m_lyricsDock->show();
            m_lyricsDock->raise();
        } else {
            m_lyricsDock->hide();
        }
        m_contextView->setLyricsVisible(m_lyricsDock->isVisible());
    });

    // ---- Queue panel ----
    connect(m_playbackController, &PlaybackController::playbackRequested,
            m_content, &MainContent::cancelPendingDeepShuffle);
    connect(m_queuePanel, &QueuePanel::playEntryRequested,
            m_playbackController, &PlaybackController::playEntry);
    connect(m_queuePanel, &QueuePanel::addToPlaylistRequested,
            this, [this](qint64 trackId, qint64 playlistId) {
        m_backend->addTrackToPlaylist(playlistId, trackId);
        statusBar()->showMessage(tr("Adding track to playlist…"), 3000);
    });
    connect(m_queuePanel, &QueuePanel::favTrackRequested,
            this, [this](qint64 trackId) { setTrackFavorite(trackId, true); });
    connect(m_queuePanel, &QueuePanel::unfavTrackRequested,
            this, [this](qint64 trackId) { setTrackFavorite(trackId, false); });
    connect(m_queuePanel, &QueuePanel::albumRequested,
            this, &MainWindow::onSearchAlbumSelected);
    connect(m_queuePanel, &QueuePanel::artistRequested,
            this, &MainWindow::onSearchArtistSelected);
}

void MainWindow::connectToolbarSignals()
{
    connect(m_toolBar, &MainToolBar::searchToggled, this, &MainWindow::onSearchToggled);
    connect(m_toolBar, &MainToolBar::queueToggled,
            this, [this](bool v) { m_queuePanel->setVisible(v); });
    connect(m_toolBar, &MainToolBar::transfersToggled,
            this, [this](bool v) { m_transfersPanel->setVisible(v); });
    connect(m_queuePanel, &QDockWidget::visibilityChanged,
            m_toolBar, &MainToolBar::setQueueToggleChecked);
    connect(m_sidePanel, &QDockWidget::visibilityChanged,
            m_toolBar, &MainToolBar::setSearchToggleChecked);
    connect(m_transfersPanel, &QDockWidget::visibilityChanged,
            m_toolBar, &MainToolBar::setTransfersToggleChecked);
    connect(m_transfersPanel, &TransfersPanel::cancelTransferRequested,
            this, [this](quint64 transferId) { m_backend->cancelDownload(transferId); });
    connect(m_transfersPanel, &TransfersPanel::cancelAllTransfersRequested,
            this, [this] { m_backend->cancelAllDownloads(); });
    connect(m_transfersPanel, &TransfersPanel::retryFailedRequested,
            this, [this](const QJsonObject &info) {
        const QString kind = info["kind"].toString();
        const QString id = info["id"].toString();
        const QJsonArray trackIds = info["track_ids"].toArray();
        const QJsonArray playlistTrackIds = info["playlist_track_ids"].toArray();
        if (kind.isEmpty() || id.isEmpty() || trackIds.isEmpty())
            return;
        const int formatId = info["format_id"].toInt() > 0
            ? info["format_id"].toInt()
            : AppSettings::instance().downloadFormat();
        const quint64 sourceTransferId = static_cast<quint64>(
            info["source_transfer_id"].toDouble());
        m_backend->retryDownload(kind, id, trackIds, playlistTrackIds, formatId,
                                 sourceTransferId);
        const int retryCount = kind == QLatin1String("playlist")
                && !playlistTrackIds.isEmpty()
            ? playlistTrackIds.size() : trackIds.size();
        statusBar()->showMessage(
            retryCount == 1
                ? tr("Retrying failed track…")
                : tr("Retrying %1 failed tracks…").arg(retryCount),
            4000);
    });
    m_toolBar->setQueueToggleChecked(m_queuePanel->isVisible());
    m_toolBar->setSearchToggleChecked(m_sidePanel->isVisible());
    m_toolBar->setTransfersToggleChecked(m_transfersPanel->isVisible());

    connect(m_toolBar, &MainToolBar::albumRequested,  this, &MainWindow::onSearchAlbumSelected);
    connect(m_toolBar, &MainToolBar::artistRequested, this, &MainWindow::onSearchArtistSelected);
    connect(m_toolBar, &MainToolBar::addToPlaylistRequested,
            this, [this](qint64 trackId, qint64 playlistId) {
        m_backend->addTrackToPlaylist(playlistId, trackId);
        statusBar()->showMessage(tr("Adding track to playlist…"), 3000);
    });
    connect(m_toolBar, &MainToolBar::favTrackRequested,
            this, [this](qint64 trackId) { setTrackFavorite(trackId, true); });
    connect(m_toolBar, &MainToolBar::unfavTrackRequested,
            this, [this](qint64 trackId) { setTrackFavorite(trackId, false); });
    connect(m_toolBar, &MainToolBar::backRequested, this, &MainWindow::goBack);
    connect(m_toolBar, &MainToolBar::forwardRequested, this, &MainWindow::goForward);
    connect(m_playbackController, &PlaybackController::restoreSeekRequested,
            m_toolBar, &MainToolBar::holdSeekTarget);
}

void MainWindow::setupMenuBar()
{
    auto *fileMenu = menuBar()->addMenu(tr("&File"));
    m_signInAction = fileMenu->addAction(Icon::get("im-user-away"), tr("&Sign in…"),
                        this, [this] { showLoginDialog(); });
    m_signOutAction = fileMenu->addAction(Icon::get("im-user-away"), tr("Sign &out"),
                        this, &MainWindow::signOut);
    updateAuthActions();
    fileMenu->addSeparator();
    fileMenu->addAction(Icon::settings(), tr("&Settings…"),
                        this, &MainWindow::showSettingsDialog);
    fileMenu->addSeparator();
    auto *quitAction = fileMenu->addAction(Icon::get("application-exit"), tr("&Quit"),
                                           qApp, &QApplication::quit);
    quitAction->setShortcut(QKeySequence::Quit);

    auto *viewMenu = menuBar()->addMenu(tr("&View"));
    viewMenu->addAction(m_toolBar->backAction());
    viewMenu->addAction(m_toolBar->forwardAction());
    viewMenu->addSeparator();
    viewMenu->addAction(m_libraryDock->toggleViewAction());
    viewMenu->addAction(m_contextView->toggleViewAction());
    viewMenu->addAction(m_queuePanel->toggleViewAction());
    viewMenu->addAction(m_lyricsDock->toggleViewAction());
    viewMenu->addAction(m_transfersPanel->toggleViewAction());
    viewMenu->addAction(m_sidePanel->toggleViewAction());
    viewMenu->addSeparator();
    viewMenu->addAction(Icon::get("view-refresh"), tr("Reset layout"),
                        this, &MainWindow::resetLayout);

    auto *helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(Icon::get("help-about"), tr("&About"), this, [this] {
        QMessageBox::about(this, tr("About Qobuz"),
            tr("<h3>qobuz-qt</h3>"
               "<p>A lightweight Qt client for the Qobuz streaming service.</p>"
               "<p>Audio engine: <b>Symphonia</b> (Rust) via CPAL/ALSA.<br>"
               "Icons: <b>spotify-qt</b> (dark variant).</p>"));
    });
}

void MainWindow::tryRestoreSession()
{
    AppSettings &settings = AppSettings::instance();
    m_rememberLogin = settings.rememberLogin();

    if (!m_rememberLogin || settings.sessionRestoreBlocked()) {
        clearStoredAuth(false);
        QTimer::singleShot(200, this, [this] { showLoginDialog(); });
        return;
    }

    StoredAuthCredentials stored;
    QString keyringError;
    const StoredAuthLoadResult loadResult = m_backend->loadStoredAuth(stored, &keyringError);
    QString storageWarning;
    if (loadResult == StoredAuthLoadResult::Error)
        storageWarning = keyringError;

    const QString legacyToken = settings.authToken();
    const QString legacyRefresh = settings.authRefreshToken();
    const bool hasLegacy = !legacyToken.isEmpty() || !legacyRefresh.isEmpty();
    if (hasLegacy) {
        StoredAuthCredentials legacy;
        legacy.token = legacyToken;
        legacy.refreshToken = legacyRefresh;
        legacy.expiresAt = settings.authExpiresAt();
        if (loadResult == StoredAuthLoadResult::NotFound) {
            // Migrate only after the secure write definitely succeeded.
            QString storeError;
            if (m_backend->storeStoredAuth(legacy, &storeError)) {
                stored = legacy;
                storageWarning.clear();
                settings.clearStoredAuthTokens();
            } else {
                storageWarning = storeError;
                stored = legacy;
            }
        } else if (loadResult == StoredAuthLoadResult::Found) {
            settings.clearStoredAuthTokens();
        } else {
            // Keyring read failed: use the legacy session for this run but do
            // not delete the only copy or overwrite an unreadable entry.
            stored = legacy;
            storageWarning = keyringError.isEmpty()
                ? tr("Credential store unavailable")
                : keyringError;
        }
    }

    if (stored.token.isEmpty() && stored.refreshToken.isEmpty()) {
        const bool hadKnownUser = !settings.userEmail().isEmpty()
            || settings.userId() > 0
            || !settings.displayName().isEmpty();
        if (!storageWarning.isEmpty() && hadKnownUser) {
            statusBar()->showMessage(
                tr("Could not load saved session: %1").arg(storageWarning), 9000);
        }
        QTimer::singleShot(200, this, [this] { showLoginDialog(); });
        return;
    }

    if (!storageWarning.isEmpty()) {
        const QString warning = storageWarning;
        QTimer::singleShot(0, this, [this, warning] {
            statusBar()->showMessage(
                tr("Could not save session securely: %1").arg(warning), 9000);
        });
    }

    m_backend->restoreSession(stored.token, stored.refreshToken, stored.expiresAt);
    if (!stored.refreshToken.isEmpty()
        && (stored.expiresAt <= 0
            || QDateTime::currentSecsSinceEpoch() + 60 >= stored.expiresAt)) {
        m_restoringSessionRefresh = true;
        m_restorePending = true;
        statusBar()->showMessage(tr("Refreshing session..."));
        m_backend->refreshAuth();
        return;
    }

    m_restorePending = false;
    continueRestoredSession();
}

void MainWindow::continueRestoredSession()
{
    m_restorePending = false;
    m_signedIn = true;
    updateAuthActions();

    if (AppSettings::instance().userId() == 0)
        m_backend->getUser();  // userLoaded will call m_library->refresh()
    else
        m_library->refresh();

    m_backend->getFavTracks(0, 500);
    m_backend->getFavAlbums(0, 100);
    m_backend->getFavArtists(0, 100);

    const QString name = AppSettings::instance().displayName();
    statusBar()->showMessage(tr("Signed in as %1").arg(
        name.isEmpty() ? AppSettings::instance().userEmail() : name));
    restoreQueueState();
}

void MainWindow::restoreQueueState()
{
    if (m_queueStateRestored)
        return;
    m_queueStateRestored = true;
    AppSettings &settings = AppSettings::instance();
    const QByteArray stored = settings.playbackQueueState();
    if (stored.isEmpty())
        return;
    const QByteArray raw = qUncompress(stored);
    if (raw.isEmpty()) {
        settings.clearPlaybackQueueState();
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) {
        settings.clearPlaybackQueueState();
        return;
    }
    QJsonObject state = doc.object();
    const qint64 savedUser = static_cast<qint64>(state["user_id"].toDouble());
    const qint64 currentUser = settings.userId();
    if (savedUser > 0 && currentUser > 0 && savedUser != currentUser) {
        settings.clearPlaybackQueueState();
        return;
    }
    quint64 savedPosition = static_cast<quint64>(
        qMax<qint64>(0, static_cast<qint64>(state["position_ms"].toDouble())));
    state.remove(QStringLiteral("position_ms"));
    state.remove(QStringLiteral("user_id"));

    m_suppressQueueSaves = true;
    const bool restored = m_queue->restoreFromJson(state);
    m_suppressQueueSaves = false;
    if (!restored) {
        settings.clearPlaybackQueueState();
        return;
    }
    if (m_queue->hasCurrent()) {
        const QJsonObject current = m_queue->current();
        const quint64 currentUid = m_queue->currentEntryUid();
        const QByteArray checkpointRaw = settings.playbackQueuePosition();
        if (!checkpointRaw.isEmpty()) {
            const QJsonDocument checkpointDoc = QJsonDocument::fromJson(checkpointRaw);
            if (checkpointDoc.isObject()) {
                const QJsonObject checkpoint = checkpointDoc.object();
                const qint64 checkpointUser =
                    static_cast<qint64>(checkpoint["user_id"].toDouble());
                const quint64 checkpointUid = static_cast<quint64>(
                    checkpoint["entry_uid"].toDouble());
                const quint64 checkpointPosition = static_cast<quint64>(
                    qMax<qint64>(0, static_cast<qint64>(
                        checkpoint["position_ms"].toDouble())));
                if ((checkpointUser <= 0 || checkpointUser == currentUser)
                    && checkpointUid == currentUid) {
                    savedPosition = checkpointPosition;
                }
            }
        }
        m_toolBar->setCurrentTrack(current);
        m_contextView->setRestoredTrack(current);
        m_restoredPositionMs = savedPosition;
        onTrackChanged(current);
        if (savedPosition > 0) {
            m_playbackController->restorePosition(currentUid, savedPosition);
        }
    }
    statusBar()->showMessage(tr("Queue restored — press Play to resume"), 6000);
}

void MainWindow::scheduleQueueSave()
{
    if (m_suppressQueueSaves || !m_queueSaveTimer)
        return;
    m_queueSaveTimer->start();
}

void MainWindow::saveQueueState()
{
    if (m_suppressQueueSaves)
        return;
    AppSettings &settings = AppSettings::instance();
    if (!m_signedIn || m_queue->totalSize() == 0) {
        settings.clearPlaybackQueueState();
        return;
    }
    QJsonObject state = m_queue->toJson();
    // Idle after EOF/stop has no resumable position; only a just-restored
    // queue keeps its saved target while waiting for Play.
    quint64 position = m_backend->state() == 0
        ? m_restoredPositionMs : m_backend->positionMs();
    if (m_playbackController->pendingRestoreSeekMs() > 0)
        position = m_playbackController->pendingRestoreSeekMs();
    state["position_ms"] = static_cast<qint64>(position);
    state["user_id"] = settings.userId();
    const QByteArray raw = QJsonDocument(state).toJson(QJsonDocument::Compact);
    settings.setPlaybackQueueState(qCompress(raw, 6));
    settings.clearPlaybackQueuePosition();
    m_lastPositionCheckpoint = -1;
    m_lastPositionCheckpointUid = 0;
    m_lastPositionCheckpointUser = -1;
}

void MainWindow::saveQueuePosition()
{
    if (m_suppressQueueSaves)
        return;
    AppSettings &settings = AppSettings::instance();
    if (!m_signedIn || m_queue->totalSize() == 0 || m_backend->state() == 0)
        return;
    quint64 position = m_backend->positionMs();
    if (m_playbackController->pendingRestoreSeekMs() > 0)
        position = m_playbackController->pendingRestoreSeekMs();
    const qint64 pos = static_cast<qint64>(position);
    const qint64 user = settings.userId();
    const quint64 uid = m_queue->currentEntryUid();
    if (pos == m_lastPositionCheckpoint
        && user == m_lastPositionCheckpointUser
        && uid == m_lastPositionCheckpointUid)
        return;
    const QJsonObject checkpoint{
        {QStringLiteral("user_id"), user},
        {QStringLiteral("position_ms"), pos},
        {QStringLiteral("entry_uid"), static_cast<qint64>(uid)},
    };
    settings.setPlaybackQueuePosition(
        QJsonDocument(checkpoint).toJson(QJsonDocument::Compact));
    m_lastPositionCheckpoint = pos;
    m_lastPositionCheckpointUser = user;
    m_lastPositionCheckpointUid = uid;
}

void MainWindow::handleAuthRefreshSuccess(const QString &token,
                                          const QString &refreshToken,
                                          qint64 expiresAt)
{
    // A refresh can finish after sign-out or session expiry and its queued
    // event must never write credentials back into the keyring.
    if (!m_signedIn && !m_restoringSessionRefresh)
        return;
    if (m_rememberLogin)
        persistStoredAuth(token, refreshToken, expiresAt);

    if (!m_restoringSessionRefresh)
        return;
    m_restoringSessionRefresh = false;
    m_restorePending = false;
    continueRestoredSession();
}

void MainWindow::handleAuthRefreshFailed(const QString &error)
{
    if (m_restoringSessionRefresh && m_restorePending) {
        statusBar()->showMessage(
            tr("Couldn't refresh session: %1. Retrying…").arg(error), 8000);
        QTimer::singleShot(15000, this, [this] {
            if (!m_restoringSessionRefresh || !m_restorePending)
                return;
            statusBar()->showMessage(tr("Refreshing session..."));
            m_backend->refreshAuth();
        });
        return;
    }
    statusBar()->showMessage(tr("Couldn't refresh session: %1").arg(error), 8000);
}

void MainWindow::handleAuthExpired(const QString &reason)
{
    m_restoringSessionRefresh = false;
    m_restorePending = false;
    AppSettings::instance().setSessionRestoreBlocked(true);
    m_backend->logout();
    clearStoredAuth(false);
    AppSettings &settings = AppSettings::instance();
    settings.setDisplayName(QString());
    settings.setUserId(0);
    m_signedIn = false;
    updateAuthActions();
    clearUserData();
    statusBar()->showMessage(tr("Session expired: %1").arg(reason), 6000);

    const QString message = tr("Your session expired. Please sign in again.");
    QTimer::singleShot(0, this, [this, message] {
        openLoginDialog(message);
    });
}

void MainWindow::persistStoredAuth(const QString &token,
                                   const QString &refreshToken,
                                   qint64 expiresAt)
{
    AppSettings::instance().clearStoredAuthTokens();
    if (!m_rememberLogin) {
        clearStoredAuth(false);
        return;
    }
    if (token.isEmpty() && refreshToken.isEmpty())
        return;

    StoredAuthCredentials credentials;
    credentials.token = token;
    credentials.refreshToken = refreshToken;
    credentials.expiresAt = expiresAt;
    QString error;
    if (!m_backend->storeStoredAuth(credentials, &error)) {
        // Never silently fall back to a previous account's keyring entry.
        AppSettings::instance().setSessionRestoreBlocked(true);
        const QString message = tr("Could not save session securely: %1").arg(error);
        QTimer::singleShot(0, this, [this, message] {
            statusBar()->showMessage(message, 8000);
        });
    } else {
        AppSettings::instance().setSessionRestoreBlocked(false);
    }
}

void MainWindow::clearStoredAuth(bool reportErrors)
{
    AppSettings::instance().clearStoredAuthTokens();
    QString error;
    if (!m_backend->deleteStoredAuth(&error) && reportErrors && !error.isEmpty()) {
        const QString message = tr("Could not remove saved session: %1").arg(error);
        QTimer::singleShot(0, this, [this, message] {
            statusBar()->showMessage(message, 7000);
        });
    }
}

void MainWindow::updateAuthActions()
{
    if (m_signInAction)
        m_signInAction->setEnabled(!m_signedIn);
    if (m_signOutAction)
        m_signOutAction->setEnabled(m_signedIn);
}

void MainWindow::clearUserData()
{
    m_backend->invalidatePendingNavigation();
    m_playbackController->stop();
    m_playbackController->restorePosition(0, 0);
    m_restoredPositionMs = 0;
    if (m_queueSaveTimer)
        m_queueSaveTimer->stop();
    m_queue->clear();
    AppSettings::instance().clearPlaybackQueueState();
    m_library->clearUserData();

    m_favTrackIds.clear();
    m_favAlbumIds.clear();
    m_favArtistIds.clear();
    m_favTrackTotal = 0;
    m_favAlbumTotal = 0;
    m_favArtistTotal = 0;
    m_toolBar->setFavTrackIds({});
    m_queuePanel->setFavTrackIds({});
    m_contextView->setFavTrackIds({});
    m_contextView->clearTrack();
    if (m_lyricsDock) {
        m_lyricsDock->hide();
        m_lyricsDock->clear();
    }
    m_content->tracksList()->setFavTrackIds({});
    m_content->artistView()->setFavTrackIds({});
    m_content->artistView()->setPlayingTrackId(0);
    m_sidePanel->searchTab()->setFavTrackIds({});
    m_sidePanel->searchTab()->setFavAlbumIds({});
    m_sidePanel->searchTab()->clearResults();
    m_content->setFavAlbumIds({});
    m_content->setFavArtistIds({});

    m_showFavTracksOnLoad = false;
    m_showFavAlbumsOnLoad = false;
    m_showFavArtistsOnLoad = false;
    m_pendingRestoreTrackId = 0;
    m_pendingRestoreScroll = 0;
    m_navHistory.clear();
    m_forwardHistory.clear();
    m_currentNav = NavEntry{};
    updateNavigationActions();
    m_content->showWelcome();
}

void MainWindow::signOut()
{
    AppSettings::instance().setSessionRestoreBlocked(true);
    m_backend->invalidatePendingNavigation();
    clearStoredAuth(true);
    m_backend->logout();
    m_restoringSessionRefresh = false;
    m_restorePending = false;
    m_signedIn = false;
    updateAuthActions();

    AppSettings &settings = AppSettings::instance();
    settings.setDisplayName(QString());
    settings.setUserId(0);
    clearUserData();
    statusBar()->showMessage(tr("Signed out"), 3000);
    openLoginDialog();
}

// ---- slots ----

void MainWindow::resetLayout()
{
    const auto answer = QMessageBox::question(
        this,
        tr("Reset Layout"),
        tr("Reset window layout to defaults?\nThis will restore dock positions, visibility, and sizes."),
        QMessageBox::Yes | QMessageBox::Cancel,
        QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;

    AppSettings::instance().clearWindowLayout();
    m_dockSizes.clear();

    resize(defaultSize());
    if (!m_defaultWindowState.isEmpty())
        restoreState(m_defaultWindowState, kWindowStateVersion);

    saveWindowLayout();
    statusBar()->showMessage(tr("Layout reset"), 3000);
}

void MainWindow::showLoginDialog()
{
    openLoginDialog();
}

void MainWindow::openLoginDialog(const QString &message)
{
    if (m_loginDialogOpen)
        return;
    m_loginDialogOpen = true;

    auto *dlg = new LoginDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    if (!message.isEmpty())
        dlg->setError(message);

    connect(dlg, &LoginDialog::loginRequested,
            this, [this, dlg](const QString &email, const QString &password) {
        m_rememberLogin = dlg->remember();
        AppSettings::instance().setRememberLogin(m_rememberLogin);
        dlg->setBusy(true);
        m_backend->login(email, password);
    });
    connect(dlg, &QDialog::rejected, this, [this] {
        m_backend->cancelLogin();
    });
    connect(m_backend, &QobuzBackend::loginSuccess, dlg, [dlg](const QString &, const QString &, qint64, const QJsonObject &) {
        dlg->accept();
    });
    connect(m_backend, &QobuzBackend::loginError, dlg, [dlg](const QString &err) {
        dlg->setError(err);
    });

    dlg->exec();
    m_loginDialogOpen = false;
}

void MainWindow::showSettingsDialog()
{
    SettingsDialog dlg(this);
    dlg.exec();
    m_playbackController->reloadPlaybackOptions();
}

void MainWindow::onLoginSuccess(const QString &token, const QString &refreshToken, qint64 expiresAt, const QJsonObject &user)
{
    m_restoringSessionRefresh = false;
    m_restorePending = false;
    m_signedIn = true;
    updateAuthActions();

    AppSettings &settings = AppSettings::instance();
    settings.setSessionRestoreBlocked(false);
    if (m_rememberLogin) {
        persistStoredAuth(token, refreshToken, expiresAt);
    } else {
        clearStoredAuth(false);
        settings.setSessionRestoreBlocked(true);
    }

    const QString displayName = user["display_name"].toString();
    const QString email       = user["email"].toString();
    settings.setDisplayName(displayName);
    settings.setUserEmail(email);
    const qint64 userId = static_cast<qint64>(user["id"].toDouble());
    if (userId > 0)
        settings.setUserId(userId);
    statusBar()->showMessage(tr("Signed in as %1").arg(
        displayName.isEmpty() ? email : displayName));
    m_library->refresh();
    m_backend->getFavTracks(0, 500);
    m_backend->getFavAlbums(0, 100);
    m_backend->getFavArtists(0, 100);
    restoreQueueState();
}

void MainWindow::onLoginError(const QString &error)
{
    statusBar()->showMessage(tr("Login failed: %1").arg(error), 6000);
}

void MainWindow::onTrackChanged(const QJsonObject &track)
{
    m_restoredPositionMs = 0;
    // Update playing row highlight in the track lists
    const qint64 id = static_cast<qint64>(track["id"].toDouble());
    m_content->tracksList()->setPlayingTrackId(id);
    m_content->artistView()->setPlayingTrackId(id);

    // Update status bar with track name
    const QString title  = track["title"].toString();
    const QString artist = track["performer"].toObject()["name"].toString().isEmpty()
        ? track["album"].toObject()["artist"].toObject()["name"].toString()
        : track["performer"].toObject()["name"].toString();
    statusBar()->showMessage(
        artist.isEmpty() ? title : QStringLiteral("▶  %1 — %2").arg(artist, title));

#ifdef USE_DBUS
    QVariantMap metadata;
    metadata["mpris:trackid"] = QVariant::fromValue(QDBusObjectPath(QString("/org/qobuz/track/%1").arg(id)));
    metadata["mpris:length"] = QVariant::fromValue(qlonglong(track["duration"].toDouble() * 1000000LL));
    metadata["xesam:title"]  = title;

    QJsonObject album = track["album"].toObject();
    metadata["xesam:album"]  = album["title"].toString();

    if (!artist.isEmpty()) {
        metadata["xesam:artist"] = QStringList{artist};
    }

    if (album.contains("image") && album["image"].toObject().contains("large")) {
        metadata["mpris:artUrl"] = album["image"].toObject()["large"].toString();
    }

    m_mpris->player()->setMetadata(metadata);
#endif
}

void MainWindow::onFavTracksLoaded(const QJsonObject &result)
{
    const int offset = result["offset"].toInt(0);
    const QJsonArray allTrackIds = result["favorite_ids"].toArray();
    if (!allTrackIds.isEmpty()) {
        m_favTrackIds.clear();
        for (const QJsonValue &v : allTrackIds) {
            const qint64 id = v.isString()
                ? v.toString().toLongLong()
                : static_cast<qint64>(v.toDouble());
            if (id > 0) m_favTrackIds.insert(id);
        }
    } else {
        if (offset <= 0)
            m_favTrackIds.clear();
        const QJsonArray items = result["items"].toArray();
        for (const QJsonValue &v : items) {
            const qint64 id = static_cast<qint64>(v.toObject()["id"].toDouble());
            if (id > 0) m_favTrackIds.insert(id);
        }
    }
    m_content->tracksList()->setFavTrackIds(m_favTrackIds);
    m_content->artistView()->setFavTrackIds(m_favTrackIds);
    m_toolBar->setFavTrackIds(m_favTrackIds);
    m_queuePanel->setFavTrackIds(m_favTrackIds);
    m_contextView->setFavTrackIds(m_favTrackIds);
    m_sidePanel->searchTab()->setFavTrackIds(m_favTrackIds);
    m_favTrackTotal = result["total"].toInt(m_favTrackIds.size());
    m_library->setFavTrackCount(m_favTrackTotal);

    const bool explicitLoad = m_showFavTracksOnLoad;
    if (explicitLoad)
        m_showFavTracksOnLoad = false;
    if (explicitLoad
        || (m_currentNav.type == NavType::FavTracks && offset > 0)) {
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showFavTracks(result);
        restoreLibraryDockWidth(libraryWidth);
        if (explicitLoad) {
            const qint64 restoreTrackId = m_pendingRestoreTrackId;
            const int restoreScroll = m_pendingRestoreScroll;
            m_pendingRestoreTrackId = 0;
            m_pendingRestoreScroll = 0;
            if (restoreTrackId > 0 || restoreScroll > 0) {
                QTimer::singleShot(0, this, [this, restoreTrackId, restoreScroll] {
                    m_content->tracksList()->restoreViewState(restoreTrackId, restoreScroll);
                });
            }
            statusBar()->showMessage(
                tr("%1 favorite tracks").arg(m_favTrackTotal), 4000);
        }
    }
}

void MainWindow::onFavTracksFailed(const QString &error, int offset)
{
    if (m_showFavTracksOnLoad) {
        m_showFavTracksOnLoad = false;
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showFavTracksError(error);
        restoreLibraryDockWidth(libraryWidth);
        return;
    }
    if (m_currentNav.type != NavType::FavTracks)
        return;
    if (offset > 0) {
        m_content->onFavTracksLoadMoreFailed(error);
        statusBar()->showMessage(tr("Couldn't load more favorite tracks"), 5000);
    } else {
        m_content->showFavTracksError(error);
    }
}

void MainWindow::onFavAlbumsLoaded(const QJsonObject &result)
{
    const int offset = result["offset"].toInt(0);
    const QJsonArray allAlbumIds = result["favorite_ids"].toArray();
    if (!allAlbumIds.isEmpty()) {
        m_favAlbumIds.clear();
        for (const QJsonValue &v : allAlbumIds) {
            const QString id = v.isString()
                ? v.toString()
                : QString::number(static_cast<qint64>(v.toDouble()));
            if (!id.isEmpty())
                m_favAlbumIds.insert(id);
        }
    } else {
        if (offset <= 0)
            m_favAlbumIds.clear();
        const QJsonArray items = result["items"].toArray();
        for (const QJsonValue &v : items) {
            const QJsonObject album = v.toObject();
            QString id = album["id"].toString();
            if (id.isEmpty() && album["id"].isDouble())
                id = QString::number(static_cast<qint64>(album["id"].toDouble()));
            if (!id.isEmpty())
                m_favAlbumIds.insert(id);
        }
    }
    m_content->setFavAlbumIds(m_favAlbumIds);
    m_sidePanel->searchTab()->setFavAlbumIds(m_favAlbumIds);
    m_favAlbumTotal = result["total"].toInt(m_favAlbumIds.size());
    m_library->setFavAlbumCount(m_favAlbumTotal);

    const bool explicitLoad = m_showFavAlbumsOnLoad;
    if (explicitLoad)
        m_showFavAlbumsOnLoad = false;
    if (explicitLoad
        || (m_currentNav.type == NavType::FavAlbums && offset > 0)) {
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showFavAlbums(result);
        restoreLibraryDockWidth(libraryWidth);
        if (explicitLoad) {
            statusBar()->showMessage(
                tr("%1 favorite albums").arg(m_favAlbumTotal), 4000);
        }
    }
}

void MainWindow::onFavAlbumsFailed(const QString &error, int offset)
{
    if (m_showFavAlbumsOnLoad) {
        m_showFavAlbumsOnLoad = false;
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showFavAlbumsError(error);
        restoreLibraryDockWidth(libraryWidth);
        return;
    }
    if (m_currentNav.type != NavType::FavAlbums)
        return;
    if (offset > 0)
        m_content->setFavAlbumsLoadMoreError(error);
    else
        m_content->showFavAlbumsError(error);
}

void MainWindow::onFavArtistsLoaded(const QJsonObject &result)
{
    const int offset = result["offset"].toInt(0);
    const QJsonArray allArtistIds = result["favorite_ids"].toArray();
    if (!allArtistIds.isEmpty()) {
        m_favArtistIds.clear();
        for (const QJsonValue &v : allArtistIds) {
            const qint64 id = v.isString()
                ? v.toString().toLongLong()
                : static_cast<qint64>(v.toDouble());
            if (id > 0) m_favArtistIds.insert(id);
        }
    } else {
        if (offset <= 0)
            m_favArtistIds.clear();
        const QJsonArray items = result["items"].toArray();
        for (const QJsonValue &v : items) {
            const qint64 id = static_cast<qint64>(v.toObject()["id"].toDouble());
            if (id > 0) m_favArtistIds.insert(id);
        }
    }
    m_content->setFavArtistIds(m_favArtistIds);
    m_favArtistTotal = result["total"].toInt(m_favArtistIds.size());
    m_library->setFavArtistCount(m_favArtistTotal);

    const bool explicitLoad = m_showFavArtistsOnLoad;
    if (explicitLoad)
        m_showFavArtistsOnLoad = false;
    if (explicitLoad
        || (m_currentNav.type == NavType::FavArtists && offset > 0)) {
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showFavArtists(result);
        restoreLibraryDockWidth(libraryWidth);
        if (explicitLoad) {
            statusBar()->showMessage(
                tr("%1 favorite artists").arg(m_favArtistTotal), 4000);
        }
    }
}

void MainWindow::onFavArtistsFailed(const QString &error, int offset)
{
    if (m_showFavArtistsOnLoad) {
        m_showFavArtistsOnLoad = false;
        const int libraryWidth = currentLibraryDockWidth();
        m_content->showFavArtistsError(error);
        restoreLibraryDockWidth(libraryWidth);
        return;
    }
    if (m_currentNav.type != NavType::FavArtists)
        return;
    if (offset > 0)
        m_content->setFavArtistsLoadMoreError(error);
    else
        m_content->showFavArtistsError(error);
}

void MainWindow::onAlbumLoaded(const QJsonObject &album)
{
    const QString albumId = album["id"].toString();
    if (m_currentNav.type != NavType::Album || m_currentNav.id != albumId)
        return;

    const int libraryWidth = currentLibraryDockWidth();

    m_content->showAlbum(album);
    restoreLibraryDockWidth(libraryWidth);
    if (m_pendingRestoreTrackId > 0 || m_pendingRestoreScroll > 0) {
        const qint64 restoreTrackId = m_pendingRestoreTrackId;
        const int restoreScroll = m_pendingRestoreScroll;
        m_pendingRestoreTrackId = 0;
        m_pendingRestoreScroll = 0;
        QTimer::singleShot(0, this, [this, restoreTrackId, restoreScroll] {
            m_content->tracksList()->restoreViewState(restoreTrackId, restoreScroll);
        });
    }

    statusBar()->showMessage(
        tr("Album: %1").arg(album["title"].toString()), 4000);
}

void MainWindow::onArtistLoaded(const QJsonObject &artist)
{
    const qint64 artistId = static_cast<qint64>(artist["id"].toDouble());
    if (m_currentNav.type != NavType::Artist || m_currentNav.numericId != artistId)
        return;

    const int libraryWidth = currentLibraryDockWidth();

    m_content->showArtist(artist);
    restoreLibraryDockWidth(libraryWidth);

    const QString restoreFilter = m_pendingRestoreArtistFilter;
    const int restoreScroll = m_pendingRestoreArtistScroll;
    m_pendingRestoreArtistFilter.clear();
    m_pendingRestoreArtistScroll = 0;
    if (!restoreFilter.isEmpty() || restoreScroll > 0)
        m_content->artistView()->restoreViewState(restoreFilter, restoreScroll);

    // Fire release requests after the artist page is shown so setArtist()
    // cannot clear already-arrived pages.
    for (const char *type : {"album", "epSingle", "live", "compilation"})
        m_backend->getArtistReleases(artistId, QString::fromLatin1(type), 50, 0);
    const QJsonValue nameVal = artist["name"];
    const QString artistName = nameVal.isObject()
        ? nameVal.toObject()["display"].toString()
        : nameVal.toString();
    statusBar()->showMessage(
        tr("Artist: %1").arg(artistName), 4000);
}

void MainWindow::onPlaylistLoaded(const QJsonObject &playlist)
{
    const qint64 id = static_cast<qint64>(playlist["id"].toDouble());
    if (m_currentNav.type != NavType::Playlist || m_currentNav.numericId != id)
        return;

    const bool fullLoad = playlist["full_load"].toBool(false);
    if (fullLoad && m_content->tracksList()->takePlaybackFullLoad(id))
        return;
    const int trackOffset = playlist["tracks"].toObject()["offset"].toInt(0);
    if (!fullLoad && trackOffset > 0) {
        m_content->tracksList()->appendPlaylistPage(playlist);
        return;
    }

    const qint64 ownerId = static_cast<qint64>(playlist["owner"].toObject()["id"].toDouble());
    const qint64 myId = AppSettings::instance().userId();
    const bool isOwned = (myId > 0 && ownerId == myId);

    bool isFollowed = isOwned || m_userPlaylistIds.contains(id);
    if (!isFollowed) {
        if (playlist.contains("is_subscribed"))
            isFollowed = playlist["is_subscribed"].toBool();
        else if (playlist.contains("subscribed_at"))
            isFollowed = !playlist["subscribed_at"].isNull();
    }

    const int libraryWidth = currentLibraryDockWidth();

    m_content->showPlaylist(playlist, isFollowed, isOwned);
    restoreLibraryDockWidth(libraryWidth);
    if (m_pendingRestoreTrackId > 0 || m_pendingRestoreScroll > 0) {
        const qint64 restoreTrackId = m_pendingRestoreTrackId;
        const int restoreScroll = m_pendingRestoreScroll;
        m_pendingRestoreTrackId = 0;
        m_pendingRestoreScroll = 0;
        QTimer::singleShot(0, this, [this, restoreTrackId, restoreScroll] {
            m_content->tracksList()->restoreViewState(restoreTrackId, restoreScroll);
        });
    }

    statusBar()->showMessage(
        tr("Playlist: %1").arg(playlist["name"].toString()), 4000);
}

void MainWindow::onPlayTrackRequested(qint64 trackId)
{
    const quint64 startUid = m_queue->startEntryUid();
    if (startUid > 0) {
        const QJsonObject entry = m_queue->trackForEntry(startUid);
        if (static_cast<qint64>(entry["id"].toDouble()) == trackId) {
            m_playbackController->playEntry(startUid);
            return;
        }
    }
    // Fallback for legacy callers that did not set a context: if the requested
    // track is already queued, play that occurrence.
    for (const QueueEntry &entry : m_queue->upcomingEntries()) {
        if (static_cast<qint64>(entry.track["id"].toDouble()) == trackId) {
            m_playbackController->playEntry(entry.uid);
            return;
        }
    }
}

void MainWindow::onSearchAlbumSelected(const QString &albumId)
{
    navigateTo({NavType::Album, albumId, 0});
    m_backend->getAlbum(albumId);
    statusBar()->showMessage(tr("Loading album…"));
}

void MainWindow::onSearchArtistSelected(qint64 artistId)
{
    navigateTo({NavType::Artist, {}, artistId});
    m_backend->getArtist(artistId);
    statusBar()->showMessage(tr("Loading artist…"));
}

void MainWindow::onSearchToggled(bool visible)
{
    m_sidePanel->setVisible(visible);
}

void MainWindow::onPlaylistCreated(const QJsonObject &playlist)
{
    const QString name = playlist["name"].toString();
    statusBar()->showMessage(tr("Playlist '%1' created").arg(name), 4000);
    // Open the new playlist immediately
    const qint64 id = static_cast<qint64>(playlist["id"].toDouble());
    if (id > 0) {
        navigateTo({NavType::Playlist, {}, id});
        m_backend->getPlaylist(id);
    }
}

void MainWindow::onUserPlaylistsChanged(const QVector<QPair<qint64, QString>> &playlists)
{
    m_userPlaylists = playlists;
    m_content->tracksList()->setUserPlaylists(playlists);
    m_content->artistView()->setUserPlaylists(playlists);
    m_sidePanel->searchTab()->setUserPlaylists(playlists);
    m_toolBar->setUserPlaylists(playlists);
    m_queuePanel->setUserPlaylists(playlists);
}

void MainWindow::captureNavState(NavEntry &entry) const
{
    if (entry.type == NavType::Album
        || entry.type == NavType::Playlist
        || entry.type == NavType::FavTracks) {
        entry.selectedTrackId = m_content->tracksList()->selectedTrackId();
        entry.scrollPosition = m_content->tracksList()->verticalScrollPosition();
    } else if (entry.type == NavType::Artist) {
        entry.artistFilter = m_content->artistView()->currentFilter();
        entry.scrollPosition = m_content->artistView()->verticalScrollPosition();
    }
}

void MainWindow::navigateTo(NavEntry entry)
{
    // Any in-flight album/artist/playlist load is stale once we navigate.
    m_backend->invalidatePendingNavigation();
    m_content->cancelPendingDeepShuffle();

    const bool same = m_currentNav.type == entry.type
        && m_currentNav.id == entry.id
        && m_currentNav.numericId == entry.numericId;
    if (!same) {
        NavEntry previous = m_currentNav;
        captureNavState(previous);
        m_navHistory.append(previous);
        m_forwardHistory.clear();
        m_currentNav = entry;
    }
    m_pendingRestoreTrackId = 0;
    m_pendingRestoreScroll = 0;
    m_pendingRestoreArtistFilter.clear();
    m_pendingRestoreArtistScroll = 0;
    if (entry.type != NavType::FavTracks) m_showFavTracksOnLoad = false;
    if (entry.type != NavType::FavAlbums) m_showFavAlbumsOnLoad = false;
    if (entry.type != NavType::FavArtists) m_showFavArtistsOnLoad = false;
    updateNavigationActions();
    updateLibraryActiveItem();
}

void MainWindow::updateNavigationActions()
{
    if (!m_toolBar)
        return;
    m_toolBar->setBackEnabled(!m_navHistory.isEmpty());
    m_toolBar->setForwardEnabled(!m_forwardHistory.isEmpty());
}

void MainWindow::updateLibraryActiveItem()
{
    if (!m_library)
        return;
    using Active = List::Library::ActiveItem;
    switch (m_currentNav.type) {
    case NavType::FavTracks:
        m_library->setActiveItem(Active::FavTracks);
        break;
    case NavType::FavAlbums:
        m_library->setActiveItem(Active::FavAlbums);
        break;
    case NavType::FavArtists:
        m_library->setActiveItem(Active::FavArtists);
        break;
    case NavType::Playlist:
        m_library->setActiveItem(Active::Playlist, m_currentNav.numericId);
        break;
    case NavType::Genres:
        m_library->setActiveItem(Active::BrowseGenres);
        break;
    case NavType::Awards:
        m_library->setActiveItem(Active::BrowseAwards);
        break;
    case NavType::Playlists:
        m_library->setActiveItem(Active::BrowsePlaylists);
        break;
    default:
        m_library->setActiveItem(Active::None);
        break;
    }
}

void MainWindow::goBack()
{
    if (m_navHistory.isEmpty())
        return;
    NavEntry leaving = m_currentNav;
    captureNavState(leaving);
    m_forwardHistory.append(leaving);
    const NavEntry entry = m_navHistory.takeLast();
    m_backend->invalidatePendingNavigation();
    m_currentNav = entry;
    updateNavigationActions();
    updateLibraryActiveItem();
    restoreNav(entry);
}

void MainWindow::goForward()
{
    if (m_forwardHistory.isEmpty())
        return;
    NavEntry leaving = m_currentNav;
    captureNavState(leaving);
    m_navHistory.append(leaving);
    const NavEntry entry = m_forwardHistory.takeLast();
    m_backend->invalidatePendingNavigation();
    m_currentNav = entry;
    updateNavigationActions();
    updateLibraryActiveItem();
    restoreNav(entry);
}

void MainWindow::restoreNav(const NavEntry &entry)
{
    m_content->cancelPendingDeepShuffle();
    m_showFavTracksOnLoad = false;
    m_showFavAlbumsOnLoad = false;
    m_showFavArtistsOnLoad = false;
    m_pendingRestoreTrackId = entry.selectedTrackId;
    m_pendingRestoreScroll = entry.scrollPosition;
    m_pendingRestoreArtistFilter = entry.type == NavType::Artist
        ? entry.artistFilter : QString();
    m_pendingRestoreArtistScroll = entry.type == NavType::Artist
        ? entry.scrollPosition : 0;

    const int libraryWidth = currentLibraryDockWidth();
    switch (entry.type) {
    case NavType::Welcome:
        m_content->showWelcome();
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Ready"));
        break;
    case NavType::Album:
        m_backend->getAlbum(entry.id);
        statusBar()->showMessage(tr("Loading album…"));
        break;
    case NavType::Playlist:
        m_backend->getPlaylist(entry.numericId);
        statusBar()->showMessage(tr("Loading playlist…"));
        break;
    case NavType::Artist:
        m_backend->getArtist(entry.numericId);
        statusBar()->showMessage(tr("Loading artist…"));
        break;
    case NavType::FavTracks:
        m_showFavTracksOnLoad = true;
        m_content->showFavTracksLoading();
        m_backend->getFavTracks(0, 500);
        statusBar()->showMessage(tr("Loading favorite tracks…"));
        break;
    case NavType::FavAlbums:
        m_showFavAlbumsOnLoad = true;
        m_content->showFavAlbumsLoading();
        m_backend->getFavAlbums(0, 100);
        statusBar()->showMessage(tr("Loading favorite albums…"));
        break;
    case NavType::FavArtists:
        m_showFavArtistsOnLoad = true;
        m_content->showFavArtistsLoading();
        m_backend->getFavArtists(0, 100);
        statusBar()->showMessage(tr("Loading favorite artists…"));
        break;
    case NavType::Genres:
        m_content->showGenreBrowser();
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Browse Genres"));
        break;
    case NavType::Awards:
        m_content->showAwards(entry.id, entry.awardName, entry.awardPublication);
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(entry.awardName.isEmpty()
            ? tr("Awards") : tr("Award: %1").arg(entry.awardName));
        break;
    case NavType::Playlists:
        m_content->showPlaylistBrowser();
        restoreLibraryDockWidth(libraryWidth);
        statusBar()->showMessage(tr("Browse Playlists"));
        break;
    }
}

void MainWindow::setTrackFavorite(qint64 trackId, bool favorite)
{
    if (trackId <= 0)
        return;
    const bool wasFav = m_favTrackIds.contains(trackId);
    if (favorite) {
        m_backend->addFavTrack(trackId);
        if (!wasFav) {
            ++m_favTrackTotal;
            m_favTrackIds.insert(trackId);
        }
        m_toolBar->addFavTrackId(trackId);
        m_queuePanel->addFavTrackId(trackId);
        m_contextView->addFavTrackId(trackId);
        m_content->tracksList()->addFavTrackId(trackId);
        m_content->artistView()->addFavTrackId(trackId);
        statusBar()->showMessage(tr("Added track to favorites"), 3000);
    } else {
        m_backend->removeFavTrack(trackId);
        if (wasFav) {
            m_favTrackIds.remove(trackId);
            if (m_favTrackTotal > 0)
                --m_favTrackTotal;
        }
        m_toolBar->removeFavTrackId(trackId);
        m_queuePanel->removeFavTrackId(trackId);
        m_contextView->removeFavTrackId(trackId);
        m_content->tracksList()->removeFavTrackId(trackId);
        m_content->artistView()->removeFavTrackId(trackId);
        statusBar()->showMessage(tr("Removed track from favorites"), 3000);
    }
    m_sidePanel->searchTab()->setFavTrackIds(m_favTrackIds);
    m_library->setFavTrackCount(m_favTrackTotal);
}

void MainWindow::setAlbumFavorite(const QString &albumId, bool favorite)
{
    if (albumId.isEmpty())
        return;
    const bool wasFav = m_favAlbumIds.contains(albumId);
    if (favorite) {
        m_backend->addFavAlbum(albumId);
        if (!wasFav) {
            m_favAlbumIds.insert(albumId);
            ++m_favAlbumTotal;
        }
        statusBar()->showMessage(tr("Added album to favorites"), 3000);
    } else {
        m_backend->removeFavAlbum(albumId);
        if (wasFav) {
            m_favAlbumIds.remove(albumId);
            if (m_favAlbumTotal > 0)
                --m_favAlbumTotal;
        }
        statusBar()->showMessage(tr("Removed album from favorites"), 3000);
    }
    m_content->setFavAlbumIds(m_favAlbumIds);
    m_sidePanel->searchTab()->setFavAlbumIds(m_favAlbumIds);
    m_library->setFavAlbumCount(m_favAlbumTotal);
}

void MainWindow::onDownloadStarted(const QJsonObject &info)
{
    m_transfersPanel->onTransferStarted(info);
    if (!m_transfersPanel->isVisible())
        m_transfersPanel->show();
    const QString kind = info["kind"].toString();
    const QString label = info["label"].toString();
    const int totalTracks = info["total_tracks"].toInt();
    if (kind == QLatin1String("track")) {
        statusBar()->showMessage(tr("Downloading track: %1").arg(label));
        return;
    }
    statusBar()->showMessage(tr("Downloading %1 (%2 tracks)…").arg(label).arg(totalTracks));
}

void MainWindow::onDownloadProgress(const QJsonObject &info)
{
    m_transfersPanel->onTransferProgress(info);
    const QString kind = info["kind"].toString();
    const QString title = info["track_title"].toString();
    const int current = info["current"].toInt();
    const int totalTracks = info["total_tracks"].toInt();
    const qint64 totalBytes = static_cast<qint64>(info["total_bytes"].toDouble(-1));
    const qint64 downloadedBytes = static_cast<qint64>(info["downloaded_bytes"].toDouble());
    QString suffix;
    if (totalBytes > 0) {
        const int percent = static_cast<int>((100.0 * downloadedBytes) / totalBytes);
        suffix = tr(" (%1%)").arg(percent);
    }
    if (kind == QLatin1String("track")) {
        statusBar()->showMessage(tr("Downloading %1%2").arg(title, suffix));
        return;
    }
    statusBar()->showMessage(tr("Downloading %1/%2: %3%4").arg(current).arg(totalTracks).arg(title, suffix));
}

void MainWindow::onDownloadFinished(const QJsonObject &info)
{
    m_transfersPanel->onTransferFinished(info);
    const QString kind = info["kind"].toString();
    const QString path = info["path"].toString();
    const int failedTracks = info["failed_tracks"].toInt();
    if (kind == QLatin1String("track")) {
        statusBar()->showMessage(tr("Track downloaded to %1").arg(path), 6000);
        return;
    }
    if (failedTracks > 0) {
        statusBar()->showMessage(tr("Download finished with %1 failed tracks: %2").arg(failedTracks).arg(path), 8000);
        return;
    }
    statusBar()->showMessage(tr("Download finished: %1").arg(path), 6000);
}

void MainWindow::onDownloadFailed(const QJsonObject &info)
{
    m_transfersPanel->onTransferFailed(info);
    statusBar()->showMessage(tr("Download failed: %1").arg(info["error"].toString()), 8000);
}
