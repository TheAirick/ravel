#pragma once

#include <QString>

namespace Ravel {

// RAV-258: a link from another app was given up on because the Ravel on this profile didn't answer. The
// terminal message nobody sees isn't enough, so the desktop shows one too, through the standard
// notification service every desktop has its own version of.
struct StuckRavelNotice {
    QString title;
    QString text; // names the site at most, never the full address

    // `link` is what the other app passed on: an address or, rarely, words to search for.
    static StuckRavelNotice forLink(QString const& link);

    // Waits a few seconds at most. False when this desktop shows no notifications.
    bool show() const;
};

}
