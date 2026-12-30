#pragma once

#include "AuthReadPolicy.h"

#include <AK/Function.h>
#include <QTimer>

#include <memory>

namespace Ravel {

// Called on the application thread. A check can name an unresolved host instead
// of denying the request. Re-run the entire check after DNS, including ownership
// and current permissions. No request may proceed on a second cache miss.
template<typename Check>
void decideNetworkRequest(QObject* owner, Check check, AK::Function<void(bool)> reply, int timeoutMs = 15000)
{
    QString pendingHost;
    bool const allowed = check(pendingHost, false);
    if (pendingHost.isEmpty())
        return reply(allowed);

    // The engine's move-only reply belongs to the GUI thread. Never leave it
    // on a DNS worker, even when the lookup stalls or the owner goes away.
    auto* deadline = new QTimer(owner);
    deadline->setSingleShot(true);
    auto pending = std::make_shared<AK::Function<void(bool)>>(std::move(reply));
    auto finish = [pending](bool result) {
        if (*pending) {
            auto once = std::move(*pending);
            once(result);
        }
    };
    QObject::connect(deadline, &QObject::destroyed, [finish] { finish(false); });
    QObject::connect(deadline, &QTimer::timeout, deadline, [deadline, finish] {
        deadline->deleteLater();
        finish(false);
    });
    deadline->start(timeoutMs);
    AuthReadPolicy::resolvePublicWebHostsInBackground({ pendingHost }, deadline, [deadline, check, finish] {
        deadline->deleteLater();
        QString stillPending;
        finish(check(stillPending, true) && stillPending.isEmpty());
    });
}

} // namespace Ravel
