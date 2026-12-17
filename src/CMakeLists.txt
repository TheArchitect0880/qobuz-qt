target_sources(qobuz-qt PRIVATE
    # Entry point
    main.cpp

    # Main window
    mainwindow.hpp
    mainwindow.cpp

    # Queue / playback
    playqueue.hpp
    playqueue.cpp
    playbackcontroller.hpp
    playbackcontroller.cpp

    # Backend (Qt wrapper around Rust FFI)
    backend/qobuzbackend.hpp
    backend/qobuzbackend.cpp

    # Views
    view/maintoolbar.hpp
    view/maintoolbar.cpp
    view/maincontent.hpp
    view/maincontent.cpp
    view/transferspanel.hpp
    view/transferspanel.cpp
    view/context/view.hpp
    view/context/view.cpp
    view/context/lyricsview.hpp
    view/context/lyricsview.cpp
    view/queuepanel.hpp
    view/queuepanel.cpp
    view/lyricsdock.hpp
    view/lyricsdock.cpp
    view/albumlistview.hpp
    view/albumgridview.hpp
    view/albumgridview.cpp
    view/favalbumsview.hpp
    view/favalbumsview.cpp
    view/favartistsview.hpp
    view/favartistsview.cpp
    view/awardsview.hpp
    view/awardsview.cpp
    view/artistlistview.hpp
    view/artistview.hpp
    view/artistview.cpp
    view/genrebrowser.hpp
    view/genrebrowser.cpp
    view/sidepanel/view.hpp
    view/sidepanel/view.cpp

    # Lists
    list/tracks.hpp
    list/tracks.cpp
    list/library.hpp
    list/library.cpp

    # Models
    model/tracklistmodel.hpp
    model/tracklistmodel.cpp

    # Dialogs
    dialog/login.hpp
    dialog/login.cpp
    dialog/settings.hpp
    dialog/settings.cpp

    # Scrobbler (header-only)
    scrobbler/lastfm.hpp

    # Widgets (header-only)
    widget/clickableslider.hpp
    widget/volumebutton.hpp

    # Utils
    util/album.hpp
    util/artworkcache.hpp
    util/artworkcache.cpp
    util/clipboard.hpp
    util/icon.hpp
    util/lyrics.hpp
    util/settings.hpp
    util/style.hpp
    util/albumqueuehelper.hpp
)

if (USE_DBUS AND Qt6DBus_FOUND)
    target_sources(qobuz-qt PRIVATE
        backend/mpris.hpp
        backend/mpris.cpp
    )
endif ()
