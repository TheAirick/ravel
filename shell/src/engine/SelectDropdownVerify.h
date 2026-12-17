#pragma once

#include <QList>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// --verify-select: drop-down <select> boxes on web pages, end to end in the real shell (offscreen):
// a click on a select opens Ravel's SelectPopup where the select is, choosing an option sets the
// value and fires input and change, Escape (the popup's own key or the window's Escape shortcut)
// and an outside click close it without a change, the keyboard moves through and chooses options,
// a closed select still answers its keys, and the page's other selects keep working afterwards.
// Covers a plain select, one in a form with `required` and a custom validity message, a styled
// one (appearance: none), option groups, a long list, one at the bottom-right edge, one in an
// iframe, one on a scrolled and zoomed page, an <input list>, a tab switch and Split View.
//
// Runs once at the window's scale, then again in a child shell at QT_SCALE_FACTOR=1.33 (HiDPI
// fractional scaling); the child's checks are named "1.33x …". Saves light and dark screenshots
// of the open popup to $RAVEL_SELECT_SHOT_DIR when set. Exits the app with the result.
void runSelectDropdownVerify(QQmlApplicationEngine& engine, QList<QQmlError> const& qmlWarnings);

}
