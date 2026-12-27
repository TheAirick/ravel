#include "TabManager.h"

#include <algorithm>

int TabManager::closeFallbackIndex(int closedIndex, int remainingCount) const
{
    if (remainingCount == 0)
        return -1;
    return std::min(closedIndex, remainingCount);
}
