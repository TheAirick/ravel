#!/usr/bin/env python3
"""RAV-56 (bug 1): launching Ravel a second time with no URL (dock icon, `Exec=ravel-shell %u` with
no link) must hand off to the running browser: the running window is raised and the second process
exits 0 instead of starting a second browser on the same profile. Part 2 starts two launches at
(almost) the same moment, 5 times: exactly one browser may come up, and the other launch must hand
over to it and exit 0 (a double-click on a dock icon).

Usage: second-launch-raises-running-browser.py /path/to/ravel-shell
  exit 0 = pass, 1 = fail, 2 = could not run the check

Time limits (RAV-235). A launch waits up to 30 s for a Ravel that is starting or busy (RAV-252), so a
slow Ravel doesn't make it fail; the limits here do. Other programs can keep Ravel from running for
seconds, and that says nothing about Ravel, so that time is taken off, and only that: see OwnTime.
Everything Ravel does, waits for or causes itself counts, its own threads and helper processes
crowding each other out included.

Safety: every HOME/XDG directory is a fresh temporary one, D-Bus/Wayland/X are unset and Qt runs
offscreen, so nothing touches the user's real browser, profile, sockets or cgroups.
"""
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

# Seconds of Ravel's own time.
LAUNCH_LIMIT = 1.0  # a launch while Ravel is up, from start to exit
RACE_LIMIT = 10.0  # two launches at once, from start to hand-over
# A Ravel that is starting waits for its helper processes, and they take longer on a busy PC too. That
# can't be told from outside, so the second limit is for when other programs use half of the CPUs or more.
UP_LIMIT = (1.5, 4.5)  # all the time a starting Ravel leaves questions waiting, until it is up
START_LIMIT = (1.2, 4.5)  # from the handoff socket of a starting Ravel until the other launch is done
HANG = 90.0  # on the clock: only ends a run that is going nowhere

ALREADY = "Ravel is already running; brought its window forward"
RAISED = "a second launch raised this window"


class Failure(Exception):
    pass


class CannotRun(Exception):
    pass


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def process_tree():
    """This script and everything it started: the launches and their helper processes."""
    tree, queue = set(), [os.getpid()]
    while queue:
        pid = queue.pop()
        if pid in tree:
            continue
        tree.add(pid)
        try:
            tasks = os.listdir(f"/proc/{pid}/task")
        except OSError:
            continue
        for tid in tasks:
            queue.extend(int(c) for c in read(f"/proc/{pid}/task/{tid}/children").split())
    return tree


def cpu_used(pid):
    """CPU seconds of a process, threads that ended included; None once it is gone."""
    try:
        return time.clock_gettime((~pid << 3) | 2)  # clock_getcpuclockid(3)
    except OSError:
        return None


def starved(pid):
    """Seconds the main thread was ready to run but had no CPU."""
    fields = read(f"/proc/{pid}/schedstat").split()
    return int(fields[1]) / 1e9 if len(fields) >= 2 else None


class OwnTime:
    """A stopwatch that takes off only what other programs cost Ravel. The time a main thread was ready
    to run but had no CPU is shared out by who had the CPUs it may use meanwhile: the part that went to
    other programs is taken off, the part that went to Ravel's own processes and threads stays."""

    def __init__(self, pids):
        self.pids = list(pids)
        self.cpus = os.sched_getaffinity(0)  # the launches get the same
        self.start = time.monotonic()
        self.busy_at_start = self.busy()
        self.starved_at_start = {p: starved(p) or 0.0 for p in self.pids}
        self.starved = dict(self.starved_at_start)
        self.used_at_start = {p: cpu_used(p) or 0.0 for p in process_tree()}
        self.used = dict(self.used_at_start)

    def add(self, pid):
        """A launch that started just now."""
        self.pids.append(pid)
        self.starved_at_start[pid] = self.starved[pid] = 0.0

    def busy(self):
        ticks = 0
        for line in read("/proc/stat").splitlines():
            name, *fields = line.split()
            if name.startswith("cpu") and name != "cpu" and int(name[3:]) in self.cpus:
                user, nice, system, _idle, _iowait, irq, softirq, steal = map(int, fields[:8])
                ticks += user + nice + system + irq + softirq + steal
        return ticks / os.sysconf("SC_CLK_TCK")

    def sample(self):
        """Call this often: what a process used after the last call before it ended is not seen."""
        for pid in process_tree():
            used = cpu_used(pid)
            if used is not None:
                self.used[pid] = used
        for pid in self.pids:
            waited = starved(pid)
            if waited is not None:
                self.starved[pid] = max(self.starved[pid], waited)

    def wall_now(self):
        return time.monotonic() - self.start

    def read(self):
        self.sample()
        self.wall = self.wall_now()
        busy = self.busy() - self.busy_at_start
        own = sum(used - self.used_at_start.get(pid, 0.0) for pid, used in self.used.items())
        self.others = max(0.0, 1.0 - own / busy) if busy > 0 else 0.0
        self.pc_was_busy = busy * self.others >= self.wall * len(self.cpus) / 2
        self.without_cpu = sum(self.starved[p] - self.starved_at_start[p] for p in self.pids)
        self.own = self.wall - self.without_cpu * self.others
        return self.own

    def __str__(self):
        """What the last read() found."""
        return (f"{self.own * 1000:.0f} ms ({self.wall * 1000:.0f} on the clock, {self.without_cpu * 1000:.0f} without "
                f"a CPU, which other programs had {self.others:.0%} of; PC {'busy' if self.pc_was_busy else 'quiet'})")


class Profile:
    """A throwaway profile and the launches on it."""

    def __init__(self, shell, folder):
        self.shell, self.folder, self.launches = shell, folder, []
        for name in ("home", "config", "data", "state", "cache", "run"):
            os.makedirs(os.path.join(folder, name), mode=0o700)
        self.socket = os.path.join(folder, "run/ravel/shell-handoff.sock")
        self.facts = os.path.join(folder, "data/ravel/profile/cache/SystemFacts.json")

    def launch(self, name):
        """A plain launch: exactly what a dock icon or `Exec=ravel-shell %u` with no URL runs."""
        env = {k: v for k, v in os.environ.items()
               if k not in ("RAVEL_NO_SESSION", "DBUS_SESSION_BUS_ADDRESS", "WAYLAND_DISPLAY", "DISPLAY")}
        for var, sub in (("HOME", "home"), ("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data"),
                         ("XDG_STATE_HOME", "state"), ("XDG_CACHE_HOME", "cache"), ("XDG_RUNTIME_DIR", "run")):
            env[var] = os.path.join(self.folder, sub)
        env.update(QT_QPA_PLATFORM="offscreen", RAVEL_DISABLE_MPRIS="1")
        log = os.path.join(self.folder, name + ".log")
        with open(log, "w", encoding="utf-8") as out:
            process = subprocess.Popen([self.shell], env=env, stdin=subprocess.DEVNULL, stdout=out, stderr=out)
        process.log = log
        self.launches.append(process)
        return process

    def close(self):
        for process in self.launches:
            if process.poll() is None:
                process.terminate()
        for process in self.launches:
            try:
                process.wait(20)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

    def logs(self):
        return "\n".join(f"--- {os.path.basename(p.log)}:\n" + "\n".join(read(p.log).splitlines()[-10:])
                         for p in self.launches)


def check(ok, problem):
    if not ok:
        raise Failure(problem)


def wait_for(condition, seconds, step=0.02):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if condition():
            return True
        time.sleep(step)
    return condition()


def ask(path):
    """Asks Ravel something it always refuses, and waits for the refusal."""
    try:
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(HANG)
            s.connect(path)
            s.sendall(b'{"action":"are-you-up"}\n')
            return bool(s.recv(4096))
    except OSError:
        return False


def wait_until_up(profile, browser):
    """Ravel is up once it has answered at once for a whole second, after the engine saved what it found
    out about this PC's graphics (it may restart its drawing process for that). It gets questions from
    the first moment it can be asked, and the time it leaves them waiting has a limit: a Ravel that is
    frozen while it starts must fail here, not be waited for."""
    if not wait_for(lambda: os.path.exists(profile.socket) or browser.poll() is not None, HANG) or browser.poll() is not None:
        raise CannotRun("the first launch ended early or never opened its handoff socket")
    opened = time.monotonic()
    start = OwnTime([browser.pid])
    waiting, slowest, quick_since = 0.0, 0.0, None
    while quick_since is None or time.monotonic() - quick_since < 1:
        check(time.monotonic() - opened < HANG, "the browser wasn't up 90 s after its start")
        asked = OwnTime([browser.pid])
        answered = ask(profile.socket)
        took = asked.read()
        check(answered or browser.poll() is None, "the browser ended while it was starting")
        slowest = max(slowest, took)
        if took > 0.1:
            waiting += took
            print(f"  not answering {asked.start - opened:.1f} s after the handoff socket opened: {asked}")
        start.read()
        limit = UP_LIMIT[start.pc_was_busy]
        check(waiting <= limit, f"the starting browser left questions waiting for {waiting * 1000:.0f} ms "
                                f"(limit: {limit * 1000:.0f} ms of its own)")
        # Without the engine's answer after 10 s there is none to come: a probe that fails saves nothing.
        ready = os.path.exists(profile.facts) or time.monotonic() - opened > 10
        if not answered or took > 0.25 or not ready:
            quick_since = None
        elif quick_since is None:
            quick_since = time.monotonic()
        time.sleep(0.05)
    print(f"  up {time.monotonic() - opened:.1f} s after the handoff socket opened; questions waited {waiting * 1000:.0f} ms "
          f"in all, {slowest * 1000:.0f} ms at most", flush=True)


def second_launch(profile):
    browser = profile.launch("browser")
    wait_until_up(profile, browser)
    took = OwnTime([browser.pid])
    launch = profile.launch("second-launch")
    took.add(launch.pid)
    while launch.poll() is None:
        check(took.wall_now() < HANG, "the second launch kept running for 90 s as a second browser")
        took.sample()
        time.sleep(0.03)
    own = took.read()
    check(launch.returncode == 0, f"the second launch exited with {launch.returncode} (expected 0)")
    check(ALREADY in read(launch.log), "the second launch didn't hand over to the running browser")
    check(own <= LAUNCH_LIMIT, f"the second launch took {took} (limit: {LAUNCH_LIMIT * 1000:.0f} ms of Ravel's own)")
    check(browser.poll() is None, "the running browser exited")
    check(wait_for(lambda: RAISED in read(browser.log), 10), "the running browser never got the raise request")
    check(os.path.exists(profile.socket), "the running browser lost its handoff socket")
    return f"second launch with no URL raised the running browser and exited 0 after {took}"


def two_at_once(profile, gap):
    all_in_all = OwnTime([])
    one = profile.launch("one")
    all_in_all.add(one.pid)
    time.sleep(gap)
    two = profile.launch("two")
    all_in_all.add(two.pid)
    from_socket = None
    # One of them must exit (handing over) while the other keeps running as the browser.
    while one.poll() is None and two.poll() is None:
        check(all_in_all.wall_now() < HANG, "both launches kept running for 90 s: two browsers on one profile")
        if from_socket is None and os.path.exists(profile.socket):
            from_socket = OwnTime([one.pid, two.pid])
        all_in_all.sample()
        if from_socket:
            from_socket.sample()
        time.sleep(0.03)
    own = all_in_all.read()
    own_from_socket = from_socket.read() if from_socket else 0.0
    start_limit = START_LIMIT[from_socket.pc_was_busy] if from_socket else 0.0
    ended, browser = (one, two) if one.poll() is not None else (two, one)
    check(ended.returncode == 0, f"the launch that handed over exited with {ended.returncode} (expected 0)")
    check(browser.poll() is None, "neither launch kept running")
    check(own <= RACE_LIMIT, f"handing over took {all_in_all} (limit: {RACE_LIMIT:.0f} s of Ravel's own)")
    check(own_from_socket <= start_limit, f"the browser that was starting had its handoff socket open, but the other launch was "
                                          f"only done after {from_socket} (limit: {start_limit * 1000:.0f} ms of Ravel's own)")
    check(wait_for(lambda: RAISED in read(browser.log), 10), "the running browser never got the raise request")
    return (f"two launches {gap} s apart started one browser; the other handed over and exited 0 after {all_in_all}, "
            f"{own_from_socket * 1000:.0f} ms from when the handoff socket was there")


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    folder = tempfile.mkdtemp(prefix="ravel-second-launch-", dir="/tmp")
    try:
        cases = [("part 1", second_launch, ())] + [(f"part 2, round {i}", two_at_once, (gap,))
                                                   for i, gap in enumerate((0, 0, 0.05, 0.1, 0.2), 1)]
        for number, (name, case, arguments) in enumerate(cases):
            profile = Profile(sys.argv[1], os.path.join(folder, str(number)))
            try:
                print(f"PASS: {name}: {case(profile, *arguments)}", flush=True)
            except Failure as problem:
                print(f"FAIL: {name}: {problem}\n{profile.logs()}")
                return 1
            except CannotRun as problem:
                print(f"CANNOT RUN: {name}: {problem}\n{profile.logs()}")
                return 2
            finally:
                profile.close()
        return 0
    finally:
        shutil.rmtree(folder, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
