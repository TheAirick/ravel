#pragma once

#include "importer/ImportTypes.h"

#include <QSet>
#include <QString>

namespace Ravel {

struct ImportPlanOptions {
    bool includeEssentials { true };
    bool includeOpenTabs { true };
    // When set, what sits on the old browser's bookmarks bar goes into one folder of this name instead
    // of loose into the Space (the welcome's "From Firefox"). Not for Ardia's own tabs.
    QString toolbarFolder {};
};

// Maps a parsed ImportTree into a flat 2-level ImportPlan (folders + items)
// matching §2.3 and RAV-46:
// - Ardia Essentials -> items with isEssential=true (when options.includeEssentials)
// - Toolbar loose bookmarks -> top-level (no folder)
// - Toolbar folder F -> top-level folder F; F/G -> subfolder G under F;
//   F/G/H/... -> subfolder "G / H / ..." under F
// - Other/Menu/Mobile -> top-level folder "Other Bookmarks" / "Bookmarks Menu" /
//   "Mobile Bookmarks" with children underneath
// - Chromium pinned_tabs -> loose items with forcePinned=true
// - Ardia open/last-window tabs -> loose items with forceToday=true (when options.includeOpenTabs)
// - Empty folders pruned; folder cap = 200; optional dedup & item cap = 2000.
ImportPlan buildImportPlan(
    ImportTree const& tree,
    QSet<QString> const* existingDedupKeys = nullptr,
    bool enforceItemCap = true,
    ImportPlanOptions const& options = {});

} // namespace Ravel
