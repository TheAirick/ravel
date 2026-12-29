#pragma once

#include <QRect>

namespace Ravel {

struct PipOptions {
    bool externallyDocked { false };
    bool noFocus { false };
    QRect rect; // Invalid when the caller leaves placement to the desktop.

    bool operator==(PipOptions const&) const = default;
};

}
