#pragma once

struct TabItem {
    int tabId = -1;
    bool closing = false;
    void markClosing() { closing = true; }
    int id() const { return tabId; }
};

class TabManager {
public:
    bool closeTabItem(TabItem *item);
    bool removeTabById(int id);
    int activeSpaceIndex() const;
    int groupCount() const;
};
