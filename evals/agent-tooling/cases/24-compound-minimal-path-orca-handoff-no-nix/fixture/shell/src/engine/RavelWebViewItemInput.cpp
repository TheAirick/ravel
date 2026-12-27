#include "RavelWebViewItem.h"

bool RavelWebViewItem::handleKeyPress(int key, int modifiers)
{
    Q_UNUSED(modifiers);
    return key != 0;
}
