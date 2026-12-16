#pragma once

#include <QString>

namespace Ravel {

// RAV-48: a copy of the engine's install prefix, made of symlinks, in which the renderer, media and
// video decoder helpers are ravel-helper-launcher (see shell/tools/ravel-helper-launcher.c). Ladybird
// is pointed at its libexec, so each of those helpers starts as the launcher, which waits until the
// shell has put it into its cgroup scope and then runs the real helper: all of the helper's memory is
// charged to its tab's scope from the first page.
//
// Lives in $XDG_RUNTIME_DIR/ravel/helpers-<shell pid>/ and is removed at exit (and, for shells that
// are gone, by the next shell). Returns the real libexec unchanged when the launcher is not installed,
// the real libexec is not a <prefix>/libexec directory, or anything fails.
//
// Ladybird gives its helpers only an allowlisted environment, so the launcher learns everything from
// that directory instead: real-libexec (a symlink to the real helpers) and wait-for-placement (present
// while the shell places new processes itself, at once).
// `runtimeBase` replaces $XDG_RUNTIME_DIR/ravel (the --verify-* sandboxes pass their own).
QString prepareHelperLauncherDir(QString const& realLibexec, QString const& runtimeBase = {});
void removeHelperLauncherDir();
// Whether this shell's helpers start through the launcher.
bool helperLauncherActive();
// Creates or removes wait-for-placement. Without it the launcher runs the helper right away.
void setHelperLauncherWaits(bool wait);

// Where the launcher is, or "" if it isn't installed: next to the shell (build tree) or in
// <prefix>/lib/ravel/ (installed; lib64 on some distributions).
QString helperLauncherPath();

}
