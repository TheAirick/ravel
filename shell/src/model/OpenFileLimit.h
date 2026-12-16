#pragma once

#include <QtGlobal>

namespace Ravel::OpenFileLimit {

// RAV-56: every tab costs the shell file descriptors (IPC sockets, shared-memory buffers, pipes
// to its renderer, image decoder and request server). systemd starts user services and desktop
// sessions with a soft RLIMIT_NOFILE of 1024 and a hard limit of 512K, expecting programs that
// need more to raise the soft limit themselves. Ravel did not, and ran out at about 25 tabs.

struct RaiseResult {
    quint64 softBefore { 0 };
    quint64 softAfter { 0 };
    quint64 hard { 0 }; // 0 = unlimited
    bool changed { false };
    int error { 0 }; // errno of a failed setrlimit, else 0
};

// Raises the soft limit to the hard limit (an unlimited hard limit is capped at
// /proc/sys/fs/nr_open). Child processes started afterwards inherit it. The engine never
// uses select(), so descriptors above 1023 are safe.
RaiseResult raiseSoftToHard();

quint64 softLimit();
// Descriptors this process has open now (entries in /proc/self/fd), or -1.
int openCount();

// A few descriptors held back (open on /dev/null) so the session can still be saved when the
// process has run out: a save that cannot open its file releases them and tries once more.
// arm() is called at startup and again after every save; it holds kReserve descriptors at most.
inline constexpr int kReserve = 3;
void armReserve();
// Closes the held descriptors; true when there were any.
bool releaseReserve();
int reserveHeld();

}
