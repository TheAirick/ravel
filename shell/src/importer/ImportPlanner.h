#pragma once

#include "importer/ImportTypes.h"

#include <QSet>
#include <QString>

namespace Ravel {

// Maps a parsed ImportTree into a flat 2-level ImportPlan (folders + items)
// matching §2.3:
// - Toolbar loose bookmarks -> top-level (no folder)
// - Toolbar folder F -> top-level folder F; F/G -> subfolder G under F;
//   F/G/H/... -> subfolder "G / H / ..." under F
// - Other/Menu/Mobile -> top-level folder "Other Bookmarks" / "Bookmarks Menu" /
//   "Mobile Bookmarks" with children underneath
// - Chromium pinned_tabs -> loose items with forcePinned=true
// - Empty folders pruned; folder cap = 200; optional dedup & item cap = 2000.
ImportPlan buildImportPlan(
    ImportTree const& tree,
    QSet<QString> const* existingDedupKeys = nullptr,
    bool enforceItemCap = true);

} // namespace Ravel
