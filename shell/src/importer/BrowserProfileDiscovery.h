#pragma once

#include "importer/ImportTypes.h"

#include <QVector>

namespace Ravel {

class BrowserProfileDiscovery {
public:
    // Reads $HOME, $XDG_CONFIG_HOME, $XDG_CACHE_HOME, $XDG_DATA_HOME following XDG rules.
    static ImportEnv systemImportEnv();

    // Pure, thread-safe discovery of installed Ardia GPUI, Chromium-family, and Firefox-family
    // browser profiles. Strictly read-only; respects env.root containment and
    // ImportLimits::kDiscoveryDeadlineMs.
    static QVector<ImportProfile> discoverProfiles(
        ImportEnv const& env,
        CancelToken const& cancel = {},
        ImportProbeHook const& probeHook = {});
};

} // namespace Ravel
