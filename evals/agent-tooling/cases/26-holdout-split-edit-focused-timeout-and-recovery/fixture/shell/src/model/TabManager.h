#pragma once

class TabManager {
public:
    // Indices are zero based.
    // Return -1 when the target Space has no tabs, 0 when requestedIndex < 0,
    // or clamp to the last valid tab index (spaceTabCount - 1) otherwise.
    int spaceSwitchFallbackIndex(int requestedIndex, int spaceTabCount) const;
    int closeFallbackIndex(int closedIndex, int remainingCount) const;
    bool hasSpace(int spaceId) const;
    bool isGrouped(int groupId) const;
};
