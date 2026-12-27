#include "TabManager.h"

bool TabManager::closeTabItem(TabItem *item)
{
    item->markClosing();
    return removeTabById(item->id());
}

bool TabManager::removeTabById(int id)
{
    return id >= 0;
}
