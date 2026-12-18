// RAV-48: start a Ladybird helper (renderer, media, video decoder) inside its tab's cgroup scope.
//
// cgroup v2 charges a page to the cgroup of the process that first touches it, and never moves the
// charge when the process moves. The shell puts each new renderer into a scope of its own, but on a
// slow machine the renderer has already touched 16-21 MB by then, and that memory stays charged to the
// shell's cgroup where freezing and compressing the tab never reach it.
//
// So the shell points Ladybird at a helper directory in which these helpers are this launcher. It runs
// first, as the helper's process (same pid), touches next to no memory, and waits until the shell has
// put it into its scope (/proc/self/cgroup names a ravel-tab-process-*.scope). Then it executes the real
// helper, whose every page is charged to the scope from the start.
//
// Ladybird gives helpers only an allowlisted environment, so everything comes from the path it ran:
//   argv[0]                          <dir>/libexec/<helper>, e.g. .../helpers-1234/libexec/ladybird-render
//   <dir>/real-libexec/<helper>      the real helper, pinned: a symlink to /proc/<shell pid>/fd/<n>, the
//                                    file the shell opened at start, so an in-place upgrade of the
//                                    package never runs a newer helper under the older shell
//   <dir>/real-path/<helper>         the same by path, only if the pinned one can't be run (it says so)
//   <dir>/wait-for-placement         present while the shell places new processes itself, at once:
//                                    wait for the scope; absent: run the helper right away
//   <dir>/go/<pid>                   the shell won't place this process: stop waiting
//
// It never waits more than kMaxWaitNs: a helper the shell does not place then starts where it is.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long long const kMaxWaitNs = 500LL * 1000 * 1000;

static long long nowNs(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int inTabScope(void)
{
    char buf[1024];
    int fd = open("/proc/self/cgroup", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    return strstr(buf, "/ravel-tab-process-") != NULL;
}

int main(int argc, char** argv)
{
    (void)argc;
    if (!argv[0]) {
        fprintf(stderr, "ravel-helper-launcher: no argv[0]\n");
        return 127;
    }
    // <dir>/libexec/<name>
    char dir[PATH_MAX];
    if (snprintf(dir, sizeof(dir), "%s", argv[0]) >= (int)sizeof(dir))
        return 127;
    char* slash = strrchr(dir, '/');
    if (!slash || !slash[1] || strcmp(slash + 1, ".") == 0 || strcmp(slash + 1, "..") == 0) {
        fprintf(stderr, "ravel-helper-launcher: started as %s, not as <dir>/libexec/<helper>\n", argv[0]);
        return 127;
    }
    char const* name = argv[0] + (slash + 1 - dir);
    *slash = '\0';
    slash = strrchr(dir, '/');
    if (!slash || strcmp(slash + 1, "libexec") != 0) {
        fprintf(stderr, "ravel-helper-launcher: started as %s, not as <dir>/libexec/<helper>\n", argv[0]);
        return 127;
    }
    *slash = '\0';

    char path[PATH_MAX];
    char fallback[PATH_MAX];
    char marker[PATH_MAX];
    char go[PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/real-libexec/%s", dir, name) >= (int)sizeof(path)
        || snprintf(fallback, sizeof(fallback), "%s/real-path/%s", dir, name) >= (int)sizeof(fallback)
        || snprintf(marker, sizeof(marker), "%s/wait-for-placement", dir) >= (int)sizeof(marker)
        || snprintf(go, sizeof(go), "%s/go/%d", dir, (int)getpid()) >= (int)sizeof(go))
        return 127;

    if (access(marker, F_OK) == 0) {
        long long const start = nowNs();
        // The shell usually places it within microseconds; poll fast at first, then back off.
        long sleepNs = 20 * 1000;
        while (!inTabScope() && access(go, F_OK) != 0 && nowNs() - start < kMaxWaitNs) {
            struct timespec ts = { 0, sleepNs };
            nanosleep(&ts, NULL);
            if (sleepNs < 500 * 1000)
                sleepNs *= 2;
        }
    }

    execv(path, argv);
    int const pinnedErr = errno;
    // The pinned file can't be run (a /proc this user can't read the shell's fds in): the real helper
    // by path, which is the same file unless the package was replaced since the shell started.
    fprintf(stderr, "ravel-helper-launcher: cannot run the pinned %s (%s); running it by path\n", name, strerror(pinnedErr));
    execv(fallback, argv);
    fprintf(stderr, "ravel-helper-launcher: cannot run %s: %s\n", fallback, strerror(errno));
    return 127;
}
