#pragma once

#include <QStringView>

namespace Ravel {

// Single source of truth for whether a resolved effectiveMotionMode ("full" | "reduced" | "off")
// asks the web engine and compositor to reduce motion (and jump discrete wheel steps).
inline bool motion_mode_reduces_motion(QStringView effective_motion_mode)
{
    return effective_motion_mode != u"full";
}

// Single source of truth for whether smooth scrolling is effectively enabled, combining
// [scrolling].smooth with the resolved effectiveMotionMode.
inline bool effective_smooth_scrolling(bool smooth_setting, QStringView effective_motion_mode)
{
    return smooth_setting && !motion_mode_reduces_motion(effective_motion_mode);
}

}
