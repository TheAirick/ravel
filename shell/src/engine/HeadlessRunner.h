#pragma once

#include <QString>

namespace Ravel {

// Runs an offscreen HeadlessWebView against `rawUrl` without creating any
// QQuickWindow or GUI surface, prints JSON to stdout, and cleanly terminates
// all spawned helper processes before returning.
int run_headless_check(char const* argv0, QString const& rawUrl, int timeoutSeconds = 15);

}
