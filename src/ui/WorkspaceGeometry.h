#pragma once

#include <QRect>
#include <QVector>
#include <algorithm>

inline QPoint floatingPanelPosition(const QRect& frame, const QVector<QRect>& screens,
                                    const QRect& preferredScreen) {
    const QRect title(frame.topLeft(), QSize(frame.width(), std::min(frame.height(), 32)));
    if (std::ranges::any_of(screens, [&](const QRect& screen) {
            const auto visible = screen.intersected(title);
            return visible.width() >= std::min(120, title.width())
                && visible.height() >= std::min(20, title.height());
        }) || preferredScreen.isEmpty())
        return frame.topLeft();

    return preferredScreen.center() - QPoint(frame.width() / 2, frame.height() / 2);
}
