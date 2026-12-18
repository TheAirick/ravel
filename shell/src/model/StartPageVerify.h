#pragma once

class QQmlApplicationEngine;

namespace Ravel {

// RAV-67: --verify-start-page. End-to-end headless gate for the awake-MRU next-tab rule,
// QML StartPage overlay, draft row lifecycle, all Start Page Settings modes, Peek/Split-draft/
// Automation/Private/Ctrl+Shift+T/multi-window/Zero-Chrome edge cases, plus offscreen screenshot
// capture to $RAVEL_START_PAGE_SHOT_DIR when set.
void runStartPageVerify(QQmlApplicationEngine& engine);

}
