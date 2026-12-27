#pragma once

class TabManager {
public:
    // Indices are zero based. The tab has already been removed.
    // Select its successor, or the previous tab at the end, or -1 if empty.
    int closeFallbackIndex(int closedIndex, int remainingCount) const;
    bool hasSpace(int spaceId) const;
    bool isGrouped(int groupId) const;
};
