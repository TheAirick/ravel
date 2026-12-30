#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QString>

namespace Ravel {

class RavelWebViewItem;
class TabManager;

namespace PopupLimits {

constexpr int windowMs = 5000;
constexpr int defaultAwake = 32;

bool admit(QList<qint64>& times, qint64 now);
int awakeLimit(QString const& configPath);
bool hasRoom(TabManager const& manager, int limit, int staged);

// Shared by all new-window callbacks bound to the same tab manager.
struct Budget {
    bool allowPopup(int id, RavelWebViewItem* view);

    QPointer<TabManager> owner;
    QHash<int, QList<qint64>> openings;
    QElapsedTimer clock;
    qint64 lastToast { -windowMs };
    int limit { defaultAwake };
    int staged { 0 };
};

}
}
