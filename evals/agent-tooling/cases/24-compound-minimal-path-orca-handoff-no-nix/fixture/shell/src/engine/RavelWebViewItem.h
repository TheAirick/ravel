#pragma once

#include <QString>
#include <QUrl>

class RavelWebViewItem {
public:
    void openInMiniRavel(const QUrl &url);
    void navigateToUrl(const QUrl &url);
    bool handleKeyPress(int key, int modifiers);
    void updatePaintNode();
};
