#pragma once

#include "album.hpp"

#include <QClipboard>
#include <QGuiApplication>

namespace Clipboard
{
inline void copyAlbumUrl(const QString &albumId)
{
    const QString url = AlbumInfo::webUrl(albumId);
    if (url.isEmpty())
        return;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(url);
}
}
