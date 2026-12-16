#pragma once

class QQmlApplicationEngine;

namespace Ravel {

// RAV-48 step 4: --verify-sleep-ui. Headless checks for the Sleep menus (tab, folder, Essentials,
// Today), the hover card's memory meter in every state, Settings → Performance (rows add up to the
// Total), the sampler's visibility gate, and the hover card's GUI-thread cost per frame. Review
// screenshots go to $RAVEL_SLEEP_UI_SHOT_DIR (default /tmp/ravel-verify-sleep-ui).
void runSleepUiVerify(QQmlApplicationEngine& engine);

}
