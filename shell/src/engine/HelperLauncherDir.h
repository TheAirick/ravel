#pragma once

#include <QString>

#include <sys/types.h>

namespace Ravel {

// RAV-48: a copy of the engine's install prefix, made of symlinks, in which the renderer, media and
// video decoder helpers are ravel-helper-launcher (see shell/tools/ravel-helper-launcher.c). Ladybird
// is pointed at its libexec, so each of those helpers starts as the launcher, which waits until the
// shell has put it into its cgroup scope and then runs the real helper: all of the helper's memory is
// charged to its tab's scope from the first page.
//
// Lives in $XDG_RUNTIME_DIR/ravel/helpers-<shell pid>/ (a 0700 directory of this user) and is removed
// at exit, or, for shells that are gone, by the next shell: each shell holds an flock on its lock
// file while it runs. Returns the real libexec unchanged when the launcher is not installed, the real
// libexec is not a <prefix>/libexec directory, or anything fails.
//
// Ladybird gives its helpers only an allowlisted environment, so the launcher learns everything from
// that directory instead:
//   real-libexec/<helper>  the real helper, pinned: a symlink to /proc/<shell pid>/fd/<n>, an O_PATH fd
//                          the shell opened at start, so an in-place upgrade never mixes versions
//   real-path              the real libexec by path, used only if the pinned file can't be run
//   wait-for-placement     present while the shell places new processes itself, at once
//   go/<pid>               the shell won't place that process: run it now
// `runtimeBase` replaces $XDG_RUNTIME_DIR/ravel (the --verify-* sandboxes pass their own);
// `launcher` replaces helperLauncherPath() (tests).
QString prepareHelperLauncherDir(QString const& realLibexec, QString const& runtimeBase = {}, QString const& launcher = {});
void removeHelperLauncherDir();
// Whether this shell's helpers start through the launcher, and the directory ("" if not).
bool helperLauncherActive();
QString helperLauncherDir();
// Creates or removes wait-for-placement. Without it the launcher runs the helper right away.
void setHelperLauncherWaits(bool wait);
// Tells the launcher running as `pid` not to wait for a scope (a helper the shell leaves where it is).
void releaseHelperLauncher(pid_t pid);

// Where the launcher is, or "" if it isn't installed: next to the shell (build tree) or in
// <prefix>/lib/ravel/ (installed; lib64 on some distributions).
QString helperLauncherPath();

}
