#pragma once

class QQmlApplicationEngine;

namespace Ravel {

// RAV-62: --verify-media-spaces. Offscreen checks for the sidebar media player across Spaces: the
// funnel's tip lands on its Space's dot (±1 px at every density) and stops 7 px above it at rest, its
// fillets have the card's radius, a pause shorter than the hold never retracts it, it shows only for
// the front card playing media from another Space (never paused, current-Space, Essential or upper
// cards), the Space chip shows per §4.2, the strip changes at rest only by its media colour, and that
// colour never lands on a Sandboxed or Automation Space's dot. Review screenshots (dark and light) go
// to $RAVEL_MEDIA_SPACES_SHOT_DIR (default /tmp/ravel-verify-media-spaces).
void runMediaSpacesVerify(QQmlApplicationEngine& engine);

}
