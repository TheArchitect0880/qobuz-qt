#include "util/album.hpp"
#include "util/quality.hpp"

#include <QJsonObject>
#include <cstdio>

namespace
{
int failures = 0;

void check(bool condition, const char *message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

void checkEqual(const QString &actual, const QString &expected, const char *message)
{
    if (actual == expected)
        return;
    std::fprintf(stderr, "FAIL: %s (expected '%s', got '%s')\n",
                 message, expected.toUtf8().constData(),
                 actual.toUtf8().constData());
    ++failures;
}
}

int main()
{
    const QJsonObject track{
        {"title", "Song"},
        {"maximum_bit_depth", 24},
        {"maximum_sampling_rate", 96.0},
        {"album", QJsonObject{
            {"maximum_bit_depth", 24},
            {"maximum_sampling_rate", 96.0},
        }},
    };

    // An MP3 stream must not inherit the album's 24-bit / 96 kHz maximum.
    checkEqual(
        PlaybackQuality::label(track, QJsonObject{
            {"format_id", 5},
            {"mime_type", "audio/mpeg"},
            {"sampling_rate", 44100},
        }),
        QStringLiteral("MP3 · 320 kbps"),
        "MP3 stream quality is shown instead of catalog maximum");

    checkEqual(
        PlaybackQuality::label(track, QJsonObject{
            {"format_id", 6},
            {"mime_type", "audio/flac"},
            {"sampling_rate", 44100},
            {"bit_depth", 16},
        }),
        QStringLiteral("16-bit / 44.1 kHz"),
        "CD stream quality uses actual bit depth and sample rate");

    // Qobuz file/url may report Hz while catalog metadata uses kHz.
    checkEqual(
        PlaybackQuality::label(track, QJsonObject{
            {"format_id", 7},
            {"mime_type", "audio/flac"},
            {"sampling_rate", 96000},
            {"bit_depth", 24},
        }),
        QStringLiteral("24-bit / 96 kHz"),
        "Hz sample rates are normalized to kHz");

    checkEqual(
        PlaybackQuality::label(track, QJsonObject{
            {"format_id", 27},
            {"sampling_rate", 192000},
            {"bit_depth", 24},
        }),
        QStringLiteral("24-bit / 192 kHz"),
        "Ultra Hi-Res stream reports its actual rate");

    // Legacy/fallback metadata still works when no stream details are present.
    checkEqual(
        PlaybackQuality::label(track),
        QStringLiteral("24-bit / 96 kHz"),
        "catalog maximum is used only when stream metadata is absent");

    checkEqual(
        AlbumInfo::albumIdFromUrl(
            QStringLiteral("https://open.qobuz.com/album/abc123?utm_source=copy")),
        QStringLiteral("abc123"),
        "Qobuz album links are recognized with query parameters");
    checkEqual(
        AlbumInfo::albumIdFromUrl(
            QStringLiteral("open.qobuz.com/album/xyz%2F789/")),
        QString(),
        "encoded slash is rejected in album IDs");
    checkEqual(
        AlbumInfo::albumIdFromUrl(QStringLiteral("just some search text")),
        QString(),
        "normal search text is not treated as an album link");

    if (failures > 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("playback_quality_test: all checks passed\n");
    return 0;
}
