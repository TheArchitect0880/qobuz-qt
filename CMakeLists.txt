cmake_minimum_required(VERSION 3.21)

project(qobuz-qt LANGUAGES CXX VERSION 0.1.0)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optional D-Bus support
option(USE_DBUS "Use D-Bus integration" ON)

# LTO support
option(USE_LTO "Use link time optimization" OFF)

if (POLICY CMP0072)
    cmake_policy(SET CMP0072 NEW)
endif ()

# Find Qt 6
find_package(Qt6 COMPONENTS Core Widgets Network Gui Svg Concurrent REQUIRED)
if (USE_DBUS)
    find_package(Qt6 OPTIONAL_COMPONENTS DBus QUIET)
    if (NOT Qt6DBus_FOUND)
        message(STATUS "Qt6 DBus not found; disabling MPRIS integration")
        set(USE_DBUS OFF)
    endif ()
endif ()

# Linux OS credential storage (keyring-rs Secret Service) links libdbus.
if (UNIX AND NOT APPLE)
    find_library(DBUS_LIBRARY NAMES dbus-1 REQUIRED)
endif ()

# ----- Rust backend (cargo) -----
# Don't use find_program — it caches a full path that may differ across machines.
# 'cargo' is resolved via PATH at build time.
set(CARGO_CMD cargo)

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(CARGO_PROFILE release)
    set(CARGO_PROFILE_FLAG --release)
else()
    set(CARGO_PROFILE debug)
    set(CARGO_PROFILE_FLAG "")
endif()

if(WIN32 AND MSVC)
    set(RUST_LIB "${CMAKE_SOURCE_DIR}/target/${CARGO_PROFILE}/qobuz_backend.lib")
else()
    set(RUST_LIB "${CMAKE_SOURCE_DIR}/target/${CARGO_PROFILE}/libqobuz_backend.a")
endif()

add_custom_target(rust_backend ALL
    COMMAND ${CARGO_CMD} build ${CARGO_PROFILE_FLAG}
        --manifest-path "${CMAKE_SOURCE_DIR}/Cargo.toml"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Building Rust backend (cargo ${CARGO_PROFILE})"
    BYPRODUCTS "${RUST_LIB}"
)

# Imported static library so CMake knows it's a link input
add_library(qobuz_backend_lib STATIC IMPORTED GLOBAL)
set_target_properties(qobuz_backend_lib PROPERTIES
    IMPORTED_LOCATION "${RUST_LIB}"
)
add_dependencies(qobuz_backend_lib rust_backend)

# Create main executable
add_executable(qobuz-qt res.qrc)

# Source files
add_subdirectory(src)

add_dependencies(qobuz-qt rust_backend)

# Include paths
target_include_directories(qobuz-qt PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/include"
)

# Queue regression tests (Qt Core only)
include(CTest)
add_executable(playqueue_test
    tests/playqueue_test.cpp
    src/playqueue.cpp
    src/playqueue.hpp
)
target_include_directories(playqueue_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(playqueue_test PRIVATE Qt6::Core)
add_test(NAME playqueue_test COMMAND playqueue_test)

add_executable(tracklistmodel_test
    tests/tracklistmodel_test.cpp
    src/model/tracklistmodel.cpp
    src/model/tracklistmodel.hpp
)
target_include_directories(tracklistmodel_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(tracklistmodel_test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME tracklistmodel_test COMMAND tracklistmodel_test)

add_executable(favorites_autoload_test
    tests/favorites_autoload_test.cpp
    src/view/favartistsview.cpp
    src/view/favartistsview.hpp
    src/view/artistlistview.hpp
    src/util/pagination.hpp
    src/util/style.hpp
)
target_include_directories(favorites_autoload_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(favorites_autoload_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME favorites_autoload_test COMMAND favorites_autoload_test)
set_tests_properties(favorites_autoload_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(favorites_albums_test
    tests/favorites_albums_test.cpp
    src/backend/qobuzbackend.hpp
    src/playqueue.cpp
    src/playqueue.hpp
    src/view/favalbumsview.cpp
    src/view/favalbumsview.hpp
    src/view/albumgridview.cpp
    src/view/albumgridview.hpp
    src/view/albumlistview.hpp
    src/util/album.hpp
    src/util/albumqueuehelper.hpp
    src/util/artworkcache.cpp
    src/util/artworkcache.hpp
    src/util/colors.hpp
    src/util/pagination.hpp
    src/util/settings.hpp
    src/util/style.hpp
)
target_include_directories(favorites_albums_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/include"
)
target_link_libraries(favorites_albums_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent)
add_test(NAME favorites_albums_test COMMAND favorites_albums_test)
set_tests_properties(favorites_albums_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(albumgrid_resize_test
    tests/albumgrid_resize_test.cpp
    src/view/albumgridview.cpp
    src/view/albumgridview.hpp
    src/util/album.hpp
    src/util/artworkcache.cpp
    src/util/artworkcache.hpp
)
target_include_directories(albumgrid_resize_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(albumgrid_resize_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent)
add_test(NAME albumgrid_resize_test COMMAND albumgrid_resize_test)
set_tests_properties(albumgrid_resize_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(albumgrid_covers_test
    tests/albumgrid_covers_test.cpp
    src/view/albumgridview.cpp
    src/view/albumgridview.hpp
    src/util/album.hpp
    src/util/artworkcache.cpp
    src/util/artworkcache.hpp
)
target_include_directories(albumgrid_covers_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(albumgrid_covers_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent)
add_test(NAME albumgrid_covers_test COMMAND albumgrid_covers_test)
set_tests_properties(albumgrid_covers_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(lyrics_test
    tests/lyrics_test.cpp
    src/util/lyrics.hpp
    src/view/context/lyricsview.cpp
    src/view/context/lyricsview.hpp
)
target_include_directories(lyrics_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(lyrics_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME lyrics_test COMMAND lyrics_test)
set_tests_properties(lyrics_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(slider_test
    tests/slider_test.cpp
    src/widget/clickableslider.hpp
)
target_include_directories(slider_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(slider_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME slider_test COMMAND slider_test)
set_tests_properties(slider_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(playback_quality_test
    tests/playback_quality_test.cpp
    src/util/album.hpp
    src/util/quality.hpp
)
target_include_directories(playback_quality_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(playback_quality_test PRIVATE Qt6::Core)
add_test(NAME playback_quality_test COMMAND playback_quality_test)

add_executable(search_pagination_test
    tests/search_pagination_test.cpp
    src/view/sidepanel/view.cpp
    src/view/sidepanel/view.hpp
    src/backend/qobuzbackend.hpp
    src/playqueue.cpp
    src/playqueue.hpp
    src/util/album.hpp
    src/util/albumqueuehelper.hpp
    src/util/clipboard.hpp
    src/util/colors.hpp
    src/util/pagination.hpp
    src/util/style.hpp
    src/util/trackinfo.hpp
)
target_include_directories(search_pagination_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/include"
)
target_link_libraries(search_pagination_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME search_pagination_test COMMAND search_pagination_test)
set_tests_properties(search_pagination_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(playlist_library_test
    tests/playlist_library_test.cpp
    src/backend/qobuzbackend.hpp
    src/list/library.cpp
    src/list/library.hpp
    src/util/icon.hpp
    src/util/settings.hpp
)
target_include_directories(playlist_library_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/include"
)
target_link_libraries(playlist_library_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME playlist_library_test COMMAND playlist_library_test)
set_tests_properties(playlist_library_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(playlist_filter_test
    tests/playlist_filter_test.cpp
    src/backend/qobuzbackend.hpp
    src/list/tracks.cpp
    src/list/tracks.hpp
    src/model/tracklistmodel.cpp
    src/model/tracklistmodel.hpp
    src/playqueue.cpp
    src/playqueue.hpp
    src/util/album.hpp
    src/util/albumqueuehelper.hpp
    src/util/settings.hpp
    src/util/trackinfo.hpp
)
target_include_directories(playlist_filter_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/include"
)
target_link_libraries(playlist_filter_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME playlist_filter_test COMMAND playlist_filter_test)
set_tests_properties(playlist_filter_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(transfers_retry_test
    tests/transfers_retry_test.cpp
    src/view/transferspanel.cpp
    src/view/transferspanel.hpp
    src/util/icon.hpp
)
target_include_directories(transfers_retry_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(transfers_retry_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME transfers_retry_test COMMAND transfers_retry_test)
set_tests_properties(transfers_retry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(lyricsdock_test
    tests/lyricsdock_test.cpp
    src/backend/qobuzbackend.hpp
    src/util/album.hpp
    src/util/lyrics.hpp
    src/view/context/lyricsview.cpp
    src/view/context/lyricsview.hpp
    src/view/lyricsdock.cpp
    src/view/lyricsdock.hpp
)
target_include_directories(lyricsdock_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/rust/include"
)
target_link_libraries(lyricsdock_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME lyricsdock_test COMMAND lyricsdock_test)
set_tests_properties(lyricsdock_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_test(NAME rust_auth_test
    COMMAND ${CARGO_CMD} test --manifest-path "${CMAKE_SOURCE_DIR}/Cargo.toml" --lib
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

# Version / app definitions
target_compile_definitions(qobuz-qt PRIVATE APP_VERSION="v${PROJECT_VERSION}")
target_compile_definitions(qobuz-qt PRIVATE APP_NAME="${PROJECT_NAME}")

# Link Qt + Rust backend
target_link_libraries(qobuz-qt PRIVATE
    Qt6::Core
    Qt6::Widgets
    Qt6::Network
    Qt6::Gui
    Qt6::Svg
    Qt6::Concurrent
    qobuz_backend_lib
)

# Platform-specific system libs needed by the Rust audio stack (cpal/backend internals)
if (UNIX AND NOT APPLE)
    target_link_libraries(qobuz-qt PRIVATE asound ${DBUS_LIBRARY})
elseif (APPLE)
    find_library(COREAUDIO CoreAudio)
    find_library(AUDIOTOOLBOX AudioToolbox)
    find_library(SECURITY Security)
    find_library(COREFOUNDATION CoreFoundation)
    target_link_libraries(qobuz-qt PRIVATE ${COREAUDIO} ${AUDIOTOOLBOX} ${SECURITY} ${COREFOUNDATION})
elseif (WIN32)
    # propsys/runtimeobject/oleaut32 resolve Windows Runtime + VARIANT/PROPVARIANT
    # imports used by the Rust staticlib (windows-core via cpal). Native link
    # directives from a Rust staticlib are not propagated to MSVC's linker.
    target_link_libraries(qobuz-qt PRIVATE
        ws2_32 userenv bcrypt advapi32 ntdll ole32 oleaut32 propsys runtimeobject
    )
endif ()

# Compiler warnings + hardening
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    target_compile_options(qobuz-qt PRIVATE
        -Wall -Wextra -Wno-unused-parameter
    )
    if (UNIX AND NOT APPLE)
        target_compile_options(qobuz-qt PRIVATE
            -fstack-protector-strong
            -fPIE
            # _FORTIFY_SOURCE needs optimized builds; in Debug it causes warning spam.
            $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:-D_FORTIFY_SOURCE=2>
            $<$<CONFIG:Debug>:-U_FORTIFY_SOURCE>
        )
        target_link_options(qobuz-qt PRIVATE
            -pie
            -Wl,-z,relro,-z,now
        )
    endif ()
elseif (MSVC)
    target_compile_options(qobuz-qt PRIVATE /W3 /Zc:__cplusplus /permissive-)
endif ()

# D-Bus
if (Qt6DBus_FOUND)
    target_compile_definitions(qobuz-qt PRIVATE USE_DBUS)
    target_link_libraries(qobuz-qt PRIVATE Qt6::DBus)
endif ()

# LTO
if (USE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error)
    if (ipo_supported AND CMAKE_BUILD_TYPE STREQUAL "Release")
        set_property(TARGET qobuz-qt PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif ()
endif ()

# Install
if (UNIX AND NOT APPLE)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/logo/qobuz-qt.svg")
        install(FILES res/logo/qobuz-qt.svg DESTINATION share/icons/hicolor/scalable/apps)
    endif ()
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/app/qobuz-qt.desktop")
        install(FILES res/app/qobuz-qt.desktop DESTINATION share/applications)
    endif ()
    install(TARGETS qobuz-qt RUNTIME DESTINATION bin)
endif ()
