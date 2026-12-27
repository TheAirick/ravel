#include "TabManager.h"

#include <algorithm>

bool TabManager::hasSpace(int spaceId) const
{
    return spaceId >= 0;
}

int TabManager::spaceSwitchFallbackIndex(int requestedIndex, int spaceTabCount) const
{
    if (spaceTabCount <= 0)
        return -1;
    if (requestedIndex < 0)
        return 0;
    return std::min(requestedIndex, spaceTabCount);
}
