#pragma once

#include <QScrollBar>

namespace AutoPagination
{
constexpr int kEndThreshold = 160;

/// True when the viewport is within the load-more margin of the bottom.
/// A page that does not overflow has no scrollbar thumb to drag, so it is
/// already at the end and must be allowed to pull the next page.
/// Item views can count scrollbar positions in rows instead of pixels, so the
/// margin is capped to one viewport and at most half the scroll range.
inline bool atScrollEnd(const QScrollBar *bar, int threshold = kEndThreshold)
{
    if (!bar)
        return false;
    if (bar->maximum() <= 0)
        return true;
    const int page = qMax(1, bar->pageStep());
    const int halfRange = bar->maximum() / 2;
    const int margin = qMin(threshold, qMin(page, halfRange));
    return bar->maximum() - bar->value() <= margin;
}
}
