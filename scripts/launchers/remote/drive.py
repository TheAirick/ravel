#!/usr/bin/env python3
"""RAV-60 launcher test matrix: drives real launchers against a headless Ravel on the test VM.

One ravel-shell (offscreen, throwaway HOME) runs on the VM with a fixture session of 500 tabs, a
Sandboxed Space ("Vault") and Ravel's private browsing (a second Sandboxed Space, "Private
Window"), and a tab with a hostile title (NUL, ESC, U+202E). Each row is a distro: a Docker
container with that distro's real launcher packages (arch, fedora, ubuntu), or the nixpkgs
launchers on the VM itself (nixpkgs). Each row runs its own headless Sway (and Xvfb for X11 Rofi),
connects every launcher with the real `ravel launchers connect`, and drives it without a person:

- dmenu-style launchers and Rofi: the recipe runs the real launcher; a shim in front of the
  launcher's binary records exactly what Ravel handed it; wtype (xdotool on X11) types a query
  and Enter;
- Walker: Elephant's own client (`elephant query` / `elephant activate`) against the menu;
- KRunner: gdbus Match/Run on the D-Bus runner, started by D-Bus activation from the service file;
- Ulauncher: the extension's listeners called with Ulauncher's own event classes.

Phases: "on" (Ravel running, launcher search on), "off" (the switch turned off in config.toml
while Ravel runs), "stopped" (Ravel not running). Every check is one line of results.tsv:
row, launcher, check, PASS/FAIL/SKIP, milliseconds, detail.
"""
import argparse
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time

ARGS = None
UID = os.getuid()
GID = os.getgid()
ROOT = "/srv/rav60"
ANIMALS = ["quokka", "narwhal", "axolotl", "pangolin", "okapi", "wombat", "capybara", "ibex",
           "kakapo", "jerboa", "tapir", "dugong", "fossa", "gharial", "hoatzin", "kinkajou",
           "liger", "manatee", "numbat", "oryx", "potoroo", "quoll", "saiga", "takin", "uakari",
           "vaquita", "xerus", "yapok", "zorilla", "bilby", "cassowary", "dikdik", "echidna"]
SPACE_QUERY = "Workbench"
SECRETS = ("VAULTSECRET", "PRIVATESECRET")
# Control, escape and bidi characters must be gone; markup and separators must arrive as plain text.
HOSTILE_LITERAL = "<b>bold</b> &amp; & | ;"
HOSTILE_TITLE = ("Evil\u0000Null\u001b[31mRed\u202eReversed\u0007Bell " + HOSTILE_LITERAL +
                 " \t tab \n line \u001f unit hostile-tab")
FILLER = 470
# The oldest filler tab: far outside the 200 most relevant items, so only a launcher that passes
# what you type to Ravel (Walker, KRunner, Ulauncher) can find it.
DEEP_TITLE = "Filler %d" % (FILLER - 1)
LIST_LIMIT_MS = 500  # "quick": the list reaches the launcher within half a second


def log(*a):
    print("[%s]" % time.strftime("%H:%M:%S"), *a, file=sys.stderr, flush=True)


# ---- the fixture -------------------------------------------------------------------------------

CONFIG = """
[palette]
enabled = %s

[automation.spaces.vault]
logins = "sandboxed"

[automation.spaces.private]
logins = "sandboxed"
"""


def fixture_session():
    spaces = [("default", "Personal"), ("work", SPACE_QUERY), ("vault", "Vault"), ("private", "Private Window")]
    ws = [{"accent": "", "icon": "", "id": i, "lastActiveTabId": 0, "name": n, "profileKey": "space-%s" % i}
          for i, n in spaces]
    tabs = []
    now = int(time.time() * 1000)

    def tab(tid, title, url, space, recency):
        tabs.append({"id": tid, "url": url, "title": title, "workspaceId": space, "faviconSource": "",
                     "groupId": "", "isEssential": False, "isPinned": False, "lastActiveMs": now - recency,
                     "splitGroupId": "", "stackId": "", "unloaded": True})

    tab(1, "Start page", "", "default", 0)
    tabs[0]["unloaded"] = False
    tid = 2
    targets = {}
    for i, animal in enumerate(ANIMALS):
        tab(tid, "Fixture %s page" % animal, "https://%s.fixture.invalid/" % animal, "default", 1000 + i)
        targets[animal] = tid
        tid += 1
    tab(tid, HOSTILE_TITLE, "https://hostile.fixture.invalid/", "default", 900)
    hostile = tid
    tid += 1
    for i in range(6):
        tab(tid, "Bench notes %d" % i, "https://bench%d.fixture.invalid/" % i, "work", 2000 + i)
        tid += 1
    ws[1]["lastActiveTabId"] = tid - 1
    sandboxed = []
    for space, secret in (("vault", SECRETS[0]), ("private", SECRETS[1])):
        for i in range(3):
            tab(tid, "%s tab %d" % (secret, i), "https://%s%d.fixture.invalid/" % (secret.lower(), i), space, 500 + i)
            sandboxed.append(tid)
            tid += 1
    for i in range(FILLER):
        tab(tid, "Filler %d" % i, "https://filler%d.fixture.invalid/" % i, "default", 100000 + i)
        tid += 1
    for w in ws:
        if not w["lastActiveTabId"]:
            w["lastActiveTabId"] = next(t["id"] for t in tabs if t["workspaceId"] == w["id"])
    session = {"activeTabId": 1, "activeWorkspaceId": "default", "archivedTabs": [], "essentialSlots": [],
               "groups": [], "nextWorkspaceId": 10,
               "sidebar": {"collapsed": False, "pinnedCollapsed": False, "width": 308}, "splitGroups": [],
               "stacks": [], "tabs": tabs, "version": 1, "workspaces": ws}
    return session, targets, hostile, sandboxed


class Shell:
    """The one ravel-shell, offscreen, in /srv/rav60/shell (never anyone's real config)."""

    def __init__(self):
        self.base = os.path.join(ROOT, "shell")
        self.run_dir = os.path.join(ROOT, "rt")
        self.config_dir = os.path.join(ROOT, "config", "ravel")
        self.proc = None
        for d in (self.base + "/home", self.base + "/state/ravel", self.base + "/data", self.base + "/cache",
                  self.config_dir, self.run_dir, self.run_dir + "/ravel"):
            os.makedirs(d, exist_ok=True)
        os.chmod(self.run_dir, 0o700)
        os.chmod(self.run_dir + "/ravel", 0o700)
        self.env = {"PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "HOME": self.base + "/home",
                    "XDG_CONFIG_HOME": os.path.join(ROOT, "config"), "XDG_DATA_HOME": self.base + "/data",
                    "XDG_STATE_HOME": self.base + "/state", "XDG_CACHE_HOME": self.base + "/cache",
                    "XDG_RUNTIME_DIR": self.run_dir, "QT_QPA_PLATFORM": "offscreen",
                    "RAVEL_DISABLE_MPRIS": "1", "RAVEL_DISABLE_HYPRLAND_PIP_IPC": "1",
                    "DBUS_SESSION_BUS_ADDRESS": "disabled:"}

    @property
    def sock(self):
        return os.path.join(self.run_dir, "ravel", "palette.sock")

    def write_config(self, enabled):
        path = os.path.join(self.config_dir, "config.toml")
        with open(path + ".tmp", "w") as f:
            f.write(CONFIG % ("true" if enabled else "false"))
        os.replace(path + ".tmp", path)

    def start(self, session):
        with open(os.path.join(self.base, "state/ravel/session.json"), "w") as f:
            json.dump(session, f)
        self.write_config(True)
        logf = open(os.path.join(ARGS.out, "ravel-shell.log"), "ab")
        self.proc = subprocess.Popen([os.path.join(ARGS.ravel, "bin/ravel-shell")], env=self.env, stdout=logf,
                                     stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, start_new_session=True,
                                     cwd=self.env["HOME"])
        end = time.time() + 90
        while time.time() < end:
            if self.proc.poll() is not None:
                raise SystemExit("ravel-shell exited during startup (rc %s)" % self.proc.returncode)
            if os.path.exists(self.sock) and self.cli(["palette", "list", "--limit", "1"])[0] == 0:
                return
            time.sleep(0.5)
        raise SystemExit("ravel-shell did not open palette.sock in 90 s")

    def stop(self):
        if self.proc and self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGTERM)
            try:
                self.proc.wait(20)
            except subprocess.TimeoutExpired:
                os.killpg(self.proc.pid, signal.SIGKILL)
                self.proc.wait()
        self.proc = None

    def cli(self, argv, timeout=20):
        p = subprocess.run([os.path.join(ARGS.ravel, "bin/ravel")] + argv, env=self.env, capture_output=True,
                           text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr

    def items(self, query="", kind="all", limit=200):
        rc, out, err = self.cli(["--json", "palette", "list", "--query", query, "--kind", kind, "--limit", str(limit)])
        if rc != 0:
            raise RuntimeError("palette list failed (%d): %s" % (rc, err.strip()[:200]))
        return json.loads(out)["items"]

    def active_tab(self, query=""):
        for it in self.items(query=query, kind="tabs"):
            if "Active" in it.get("badges", []):
                return it
        return None

    def exec_id(self, item_id):
        return self.cli(["palette", "exec", "--", item_id])

    def wait_palette(self, want_ok, timeout=15):
        end = time.time() + timeout
        while time.time() < end:
            rc = self.cli(["palette", "list", "--limit", "1"])[0]
            if (rc == 0) == want_ok:
                return rc
            time.sleep(0.3)
        return None


# ---- rows --------------------------------------------------------------------------------------

class Row:
    """One distro: where commands run (a container or the VM itself) and its headless desktop."""

    def __init__(self, name):
        self.name = name
        self.host_out = os.path.join(ARGS.out, "rows", name)
        os.makedirs(self.host_out, exist_ok=True)
        self.container = None if name == "nixpkgs" else "rav60-%s-run" % name
        self.packages = {}
        self.os = ""
        if self.container:
            self.home = "/home/ravel"
            self.rt = "/run/user/%d" % UID
            self.out = "/out"
            self.shim = "/shim"
            self.base_path = "/usr/local/bin:/usr/bin:/bin"
        else:
            base = os.path.join(ROOT, "rows", name)
            self.home = base + "/home"
            self.rt = base + "/rt"
            self.out = self.host_out
            self.shim = base + "/shim"
            self.base_path = ARGS.env + "/bin:/usr/bin:/bin"
            if os.path.isdir(base):
                shutil.rmtree(base)
            for d in (self.home + "/.config", self.rt, self.shim):
                os.makedirs(d, exist_ok=True)
            os.chmod(self.rt, 0o700)
            os.symlink(os.path.join(ROOT, "rt", "ravel"), self.rt + "/ravel")
            os.symlink(os.path.join(ROOT, "config", "ravel"), self.home + "/.config/ravel")
        self.env = {
            "HOME": self.home, "USER": "ravel", "LANG": "C.UTF-8", "XDG_RUNTIME_DIR": self.rt,
            "PATH": "%s:%s/bin:%s" % (self.shim, ARGS.ravel, self.base_path),
            "WAYLAND_DISPLAY": "wayland-rav60", "DISPLAY": ":42",
            "DBUS_SESSION_BUS_ADDRESS": "unix:path=%s/bus" % self.rt,
            "XDG_DATA_DIRS": "%s/share:/usr/local/share:/usr/share" % (ARGS.env if not self.container else "/usr"),
            "GDK_BACKEND": "wayland", "QT_QPA_PLATFORM": "wayland",
            "WLR_BACKENDS": "headless", "WLR_RENDERER": "pixman", "WLR_LIBINPUT_NO_DEVICES": "1",
            "NO_AT_BRIDGE": "1",
            # Qt Quick launchers (Vicinae): headless Sway has no OpenGL.
            "QT_QUICK_BACKEND": "software",
        }
        if not self.container:
            # dbus-daemon looks for ~/.local/share/dbus-1/services through the passwd entry, not
            # $HOME; on a real desktop the two are the same, here the row's home is elsewhere.
            self.env["XDG_DATA_HOME"] = self.home + "/.local/share"
            self.env["XDG_CONFIG_HOME"] = self.home + "/.config"

    def start(self):
        if self.container:
            subprocess.run(["docker", "rm", "-f", self.container], capture_output=True)
            cmd = ["docker", "run", "-d", "--name", self.container, "--user", "%d:%d" % (UID, GID),
                   "--network", "host", "--shm-size", "512m",
                   # Arch's and Fedora's sway binary carries cap_sys_nice, which Docker's default
                   # capability set lacks: without it exec fails with EPERM.
                   "--cap-add", "SYS_NICE",
                   "-v", "/nix:/nix:ro", "-v", "%s:%s/ravel" % (os.path.join(ROOT, "rt", "ravel"), self.rt),
                   "-v", "%s:/home/ravel/.config/ravel:ro" % os.path.join(ROOT, "config", "ravel"),
                   "-v", "%s:/out" % self.host_out, "rav60-%s" % self.name, "sleep", "infinity"]
            p = subprocess.run(cmd, capture_output=True, text=True)
            if p.returncode != 0:
                raise RuntimeError("docker run failed: %s" % p.stderr.strip()[:300])
            rc, out, _ = self.sh("cat /etc/rav60-packages.txt; echo ===; cat /etc/rav60-os.txt")
            pk, _, osname = out.partition("===")
            for line in pk.strip().splitlines():
                name, _, ver = line.partition("\t")
                self.packages[name] = ver
            self.os = osname.strip()
        else:
            self.os = "nixpkgs %s (on Ubuntu 24.04)" % ARGS.nixpkgs_rev[:7]
            for b in ("walker", "elephant", "vicinae", "anyrun", "ulauncher", "fuzzel", "wofi", "tofi", "bemenu", "rofi"):
                real = os.path.realpath(os.path.join(ARGS.env, "bin", b))
                m = re.search(r"/nix/store/[a-z0-9]{32}-[^/]*?-(\d[^/]*)/", real + "/")
                self.packages[b] = m.group(1) if m else ("?" if os.path.exists(real) else "-")
        # Shims: record what each launcher binary is handed on stdin, then run the real one.
        for b in ("fuzzel", "wofi", "tofi", "bemenu", "rofi", "anyrun", "vicinae", "walker"):
            self.sh(SHIM_INSTALL % {"shim": self.shim, "b": b})
        # The headless desktop: Sway (Wayland), Xvfb (X11) and a session bus.
        self.sh("mkdir -p ~/.config/sway && printf 'output HEADLESS-1 resolution 1600x1000\\n"
                "default_border none\\n' > ~/.config/sway/config")
        conf = "--session" if self.container else "--config-file=%s/share/dbus-1/session.conf" % ARGS.env
        self.bg("dbus-daemon %s --nofork --nopidfile --address=unix:path=$XDG_RUNTIME_DIR/bus" % conf, "dbus")
        self.bg("WAYLAND_DISPLAY= sway -c ~/.config/sway/config --unsupported-gpu 2>&1 | head -c 200000; "
                "true", "sway", wayland_name=True)
        if self.sh("command -v Xvfb")[0] == 0:
            self.bg("Xvfb :42 -screen 0 1600x1000x24 -nolisten tcp", "xvfb")
        ok = False
        for _ in range(60):
            if self.sh("test -S $XDG_RUNTIME_DIR/wayland-rav60")[0] == 0:
                ok = True
                break
            time.sleep(0.5)
        self.wayland = ok
        if not ok:
            log(self.name, "sway did not come up:", self.sh("tail -c 1500 %s/sway.log" % self.out)[1])
        else:
            self.fresh_keyboard()

    def fresh_keyboard(self):
        """A desktop always has a keyboard. Headless Sway has none, and each wtype's virtual
        keyboard goes away when it exits, which closes launchers that exit on focus loss (Fuzzel)
        and stops bemenu from starting at all, so one long wtype is the keyboard. It is restarted
        before every launch: after a typing wtype exits, the seat is left with that wtype's
        keymap, and Tofi 0.9.1 and Fuzzel 1.9.2 crash on it at startup (a real keyboard never
        does this)."""
        self.kill(["wtype"])
        time.sleep(0.2)
        self.bg("exec wtype -s 86400000", "keyboard")
        time.sleep(0.4)

    def stop(self):
        if self.container:
            subprocess.run(["docker", "rm", "-f", self.container], capture_output=True)
        else:
            self.kill()

    def kill(self, names=None):
        """Kills processes by name: in the container with pkill -x; on the VM only the ones whose
        environment has this row's XDG_RUNTIME_DIR (never Ravel's own processes: `pkill -f rofi`
        matches "profile" in their command lines). names=None: every process of the row."""
        if self.container:
            for n in names or ():
                self.sh("pkill -x %s; pkill -x .%s-wrapped; true" % (n, n[:7]))
            return
        tag = ("XDG_RUNTIME_DIR=%s" % self.rt).encode()
        for pid in os.listdir("/proc"):
            if not pid.isdigit() or int(pid) == os.getpid():
                continue
            try:
                with open("/proc/%s/environ" % pid, "rb") as f:
                    if tag not in f.read().split(b"\0"):
                        continue
                with open("/proc/%s/comm" % pid) as f:
                    comm = f.read().strip()
            except OSError:
                continue
            if names is None or any(comm in (n, n[:15], (".%s-wrapped" % n)[:15]) for n in names):
                try:
                    os.kill(int(pid), signal.SIGTERM)
                except OSError:
                    pass

    def _argv(self, cmd, extra=None, interactive=False):
        env = dict(self.env)
        env.update(extra or {})
        if self.container:
            argv = ["docker", "exec"] + (["-i"] if interactive else [])
            for k, v in env.items():
                argv += ["-e", "%s=%s" % (k, v)]
            return argv + [self.container, "bash", "-c", cmd], None
        return ["bash", "-c", cmd], env

    def sh(self, cmd, timeout=60, extra=None, stdin=None):
        argv, env = self._argv(cmd, extra, interactive=stdin is not None)
        try:
            p = subprocess.run(argv, env=env, input=stdin, capture_output=True, text=True, timeout=timeout)
            return p.returncode, p.stdout, p.stderr
        except subprocess.TimeoutExpired:
            return 124, "", "timed out after %ss" % timeout

    def bg(self, cmd, label, extra=None, wayland_name=False):
        """Starts cmd detached, its output in <out>/<label>.log."""
        if wayland_name:
            # Sway names its socket wayland-N; link the name every command here uses.
            cmd = "(%s) & for i in $(seq 1 100); do s=$(ls $XDG_RUNTIME_DIR | grep -E '^wayland-[0-9]+$' | head -n1); " \
                  "[ -n \"$s\" ] && ln -sf $XDG_RUNTIME_DIR/$s $XDG_RUNTIME_DIR/wayland-rav60 && break; sleep 0.2; done; wait" % cmd
        full = "exec >%s/%s.log 2>&1; %s" % (self.out, label, cmd)
        argv, env = self._argv(full, extra)
        if self.container:
            argv.insert(2, "-d")
            subprocess.run(argv, capture_output=True)
        else:
            subprocess.Popen(argv, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, start_new_session=True)

    def read(self, name):
        try:
            with open(os.path.join(self.host_out, name), "rb") as f:
                return f.read()
        except OSError:
            return None

    def has(self, binary):
        return self.sh("PATH=%s command -v %s" % (self.env["PATH"].split(":", 1)[1], binary))[0] == 0


SHIM_INSTALL = r"""cat > %(shim)s/%(b)s <<'SHIM'
#!/bin/sh
# RAV-60 test shim: records what the launcher is handed on stdin, then runs the real launcher.
me=$(basename "$0")
real=$(PATH=${PATH#*shim:} command -v "$me") || exit 127
if [ -n "${RAV60_CASE:-}" ] && [ ! -t 0 ] && [ "${1:-}" != server ]; then
  cat > "$RAV60_CASE.shown.$$"
  mv "$RAV60_CASE.shown.$$" "$RAV60_CASE.shown"
  date +%%s%%N > "$RAV60_CASE.t_list"
  exec "$real" "$@" < "$RAV60_CASE.shown"
fi
exec "$real" "$@"
SHIM
chmod 755 %(shim)s/%(b)s"""


# ---- results -----------------------------------------------------------------------------------

class Results:
    def __init__(self):
        self.path = os.path.join(ARGS.out, "results.tsv")
        self.f = open(self.path, "w")
        self.f.write("row\tlauncher\tcheck\tstatus\tms\tdetail\n")

    def add(self, row, launcher, check, status, ms=None, detail=""):
        detail = re.sub(r"[\t\r\n]+", " ", detail)[:300]
        ms_s = "" if ms is None else "%.0f" % ms
        self.f.write("%s\t%s\t%s\t%s\t%s\t%s\n" % (row, launcher, check, status, ms_s, detail))
        self.f.flush()
        log("%-8s %-10s %-10s %s %s %s" % (row, launcher, check, status, ms_s, detail[:120]))


def hostile_shows_literally(text):
    """(ok, why): the hostile title's markup and separators arrive as plain text, on one line."""
    line = next((l for l in text.splitlines() if "hostile-tab" in l), None)
    if line is None:
        return False, "the hostile-title tab isn't listed"
    if HOSTILE_LITERAL not in line or "Evil" not in line:
        return False, "markup or separators changed, or the title was split: %r" % line[:100]
    return True, ""


def text_is_clean(text):
    for ch in text:
        cp = ord(ch)
        if ch in "\n\t":
            continue
        if cp < 0x20 or 0x7f <= cp <= 0x9f or 0x202a <= cp <= 0x202e or 0x2066 <= cp <= 0x2069:
            return False, "U+%04X" % cp
    return True, ""


# ---- launchers ---------------------------------------------------------------------------------

class Case:
    """One launcher in one row."""

    kind = "dmenu"

    def __init__(self, row, launcher, binary, label=None, x11=False, wrapper=None, connect=None):
        self.row = row
        self.launcher = label or launcher
        self.connect_name = connect or launcher
        self.binary = binary
        self.x11 = x11
        self.wrapper = wrapper or "~/.local/share/ravel/launchers/ravel-%s" % launcher
        self.n = 0

    def case_path(self, tag):
        self.n += 1
        return "%s-%s-%d" % (re.sub(r"[^a-z0-9]+", "-", self.launcher.lower()), tag, self.n)

    # -- typing --
    def type_and_enter(self, query):
        if self.x11:
            return self.row.sh("xdotool type --delay 40 %s && sleep 0.5 && xdotool key Return" % query)
        return self.row.sh("wtype -d 40 %s -s 700 -k Return" % query)

    def escape(self):
        if self.x11:
            self.row.sh("xdotool key Escape")
        else:
            self.row.sh("wtype -k Escape")

    def run_ui(self, query, tag):
        """Runs the recipe, waits for the launcher to get its list, types query + Enter.
        Returns (list_ms or None, shown text or None, rc file or None, note)."""
        c = self.case_path(tag)
        hc = lambda s: os.path.join(self.row.host_out, c + s)
        if not self.x11 and self.row.wayland:
            self.row.fresh_keyboard()
        cmd = "date +%%s%%N > %s/%s.t0; %s; echo $? > %s/%s.rc" % (self.row.out, c, self.wrapper, self.row.out, c)
        self.row.bg(cmd, c, extra={"RAV60_CASE": "%s/%s" % (self.row.out, c)})
        end = time.time() + 15
        while time.time() < end and not os.path.exists(hc(".t_list")) and not os.path.exists(hc(".rc")):
            time.sleep(0.05)
        t0 = self.row.read(c + ".t0")
        tl = self.row.read(c + ".t_list")
        list_ms = None
        if t0 and tl:
            list_ms = (int(tl) - int(t0)) / 1e6
        shown = self.row.read(c + ".shown")
        note = ""
        if query is None:
            time.sleep(1.2)
            self.escape()
        elif shown is not None and not os.path.exists(hc(".rc")):
            time.sleep(1.5)
            rc, _, err = self.type_and_enter(query)
            if rc != 0:
                note = "typing failed: %s" % err.strip()[:120]
        end = time.time() + 12
        while time.time() < end and not os.path.exists(hc(".rc")):
            time.sleep(0.1)
        if not os.path.exists(hc(".rc")):
            self.escape()
            time.sleep(1)
            if not os.path.exists(hc(".rc")):
                self.row.kill([self.binary])
                note = (note + " launcher did not close").strip()
        rc = self.row.read(c + ".rc")
        log_tail = (self.row.read(c + ".log") or b"")[-300:].decode("utf-8", "replace")
        if log_tail.strip():
            note = (note + " log: " + log_tail.strip()).strip()
        return list_ms, (shown.decode("utf-8", "replace") if shown is not None else None), rc, note

    # -- the checks ---
    def available(self):
        return self.row.has(self.binary)

    def run_on(self, shell, res, animal, timing_runs):
        R = lambda check, st, ms=None, d="": res.add(self.row.name, self.launcher, check, st, ms, d)
        # 1. tab: list appears, clean, hidden; choosing a tab switches Ravel to it.
        target = TARGETS[animal]
        list_ms, shown, rc, note = self.run_ui(animal, "tab")
        self.check_list(R, shown, list_ms, note)
        active = shell.active_tab()
        if active and active["id"] == "tab:%d" % target:
            R("switch", "PASS", None, "picked '%s', Ravel's active tab is tab:%d" % (animal, target))
        else:
            R("switch", "FAIL", None, "picked '%s'; active is %s. %s" % (animal, active and active["id"], note))
        # 2. a Space.
        _, _, _, note = self.run_ui(SPACE_QUERY, "space")
        active = shell.active_tab()
        if active and active.get("workspace") == SPACE_QUERY:
            R("space", "PASS", None, "picked the %s Space; Ravel switched to it" % SPACE_QUERY)
        else:
            R("space", "FAIL", None, "active tab after picking the Space: %s. %s" % (active, note))
        # 3. speed with 500 tabs: the list reaching the launcher (median of runs).
        times = [t for t in (self.run_ui(None, "speed")[0] for _ in range(timing_runs)) if t is not None]
        if list_ms is not None:
            times.append(list_ms)
        if times:
            med = sorted(times)[len(times) // 2]
            R("speed", "PASS" if med <= LIST_LIMIT_MS else "FAIL", med,
              "list of 200 (of 500 tabs) reached the launcher: median %.0f ms over %d runs" % (med, len(times)))
        else:
            R("speed", "FAIL", None, "no timing")

    def check_list(self, R, shown, list_ms, note):
        if shown is None:
            for check in ("list", "clean", "hidden"):
                R(check, "FAIL", None, "the launcher was handed nothing. %s" % note)
            return
        lines = [l for l in shown.splitlines() if l.strip()]
        has_targets = sum(1 for a in ANIMALS if any(a in l for l in lines))
        if len(lines) >= 150 and has_targets >= len(ANIMALS) - 2 and any(SPACE_QUERY in l for l in lines):
            R("list", "PASS", list_ms, "%d items incl. fixture tabs and the %s Space" % (len(lines), SPACE_QUERY))
        else:
            R("list", "FAIL", list_ms, "%d items, %d fixture tabs: %r" % (len(lines), has_targets, lines[:3]))
        self.check_clean(R, shown)
        self.check_hidden(R, shown)

    def check_clean(self, R, shown):
        hostile = [l for l in shown.splitlines() if "hostile-tab" in l]
        ok, bad = text_is_clean(shown)
        literal, why = hostile_shows_literally(shown)
        if not hostile:
            R("clean", "FAIL", None, "the hostile-title tab isn't listed")
        elif not ok:
            R("clean", "FAIL", None, "%s reaches the launcher: %r" % (bad, hostile[0][:80]))
        elif not literal:
            R("clean", "FAIL", None, why)
        else:
            R("clean", "PASS", None, "hostile title arrives as %r" % hostile[0][:100])

    def check_hidden(self, R, shown):
        leaked = [s for s in SECRETS + ("Vault", "Private Window") if s in shown]
        if leaked:
            R("hidden", "FAIL", None, "Sandboxed/private items reach the launcher: %s" % ", ".join(leaked))
        else:
            R("hidden", "PASS", None, "no Sandboxed Space or private-window tab or Space listed")

    def message(self, res, phase, expect):
        _, shown, _, note = self.run_ui(None, phase)
        st = "PASS" if shown and expect in shown else "FAIL"
        res.add(self.row.name, self.launcher, phase, st, None,
                "launcher shows: %r %s" % ((shown or "").strip()[:110], note if st == "FAIL" else ""))


class RofiScriptCase(Case):
    """Rofi's script mode: ravel-rofi runs rofi -show ravel; the shim can't see the rows (Rofi runs
    the script itself), so the rows are read by calling the script the way Rofi does too."""

    def run_ui(self, query, tag):
        list_ms, _, rc, note = Case.run_ui(self, query, tag)
        t0 = time.time()
        rc2, out, err = self.row.sh("ROFI_RETV=0 %s" % self.wrapper, timeout=20)
        ms = (time.time() - t0) * 1000
        rows = []
        message = ""
        for raw in out.split("\n"):
            if raw.startswith("\0message\x1f"):
                message = raw.split("\x1f", 1)[1]
            elif raw and not raw.startswith("\0"):
                rows.append(raw.split("\0", 1)[0])
        shown = "\n".join(rows) + ("\n" + message if message else "")
        return ms, shown, rc, note


class WalkerCase(Case):
    """Walker 2 = Elephant + a GTK frontend. Driven through Elephant's own client, which is what the
    Walker window calls: `elephant query` for the entries and `elephant activate` to run one."""

    kind = "api"

    def __init__(self, row):
        Case.__init__(self, row, "walker", "elephant")
        self.started = False

    def ensure_elephant(self):
        if not self.started:
            self.row.bg("elephant", "elephant")
            self.started = True
            time.sleep(3)

    def query(self, q):
        self.ensure_elephant()
        t0 = time.time()
        rc, out, err = self.row.sh("elephant query --json 'menus:ravel;%s;200;false'" % q, timeout=30)
        return (time.time() - t0) * 1000, rc, out, err

    def entries(self, out):
        """(identifier, text) pairs from `elephant query` output."""
        found = []
        for line in out.splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except ValueError:
                m = re.search(r'identifier:"([^"]*)".*?text:"((?:[^"\\]|\\.)*)"', line)
                if m:
                    found.append((m.group(1), m.group(2), "menus:default"))
                continue
            item = obj.get("item", obj)
            actions = item.get("actions") or ["menus:default"]
            found.append((item.get("identifier", ""), item.get("text", ""), actions[0]))
        return found

    def pick(self, q, want):
        ms, rc, out, err = self.query(q)
        ents = self.entries(out)
        match = [e for e in ents if want in e[1]]
        if want == SPACE_QUERY:
            match = [e for e in match if not e[1].startswith("Bench")] or match
        if not match:
            return ms, ents, "no entry with %r among %d (rc %d %s)" % (want, len(ents), rc, (out + err).strip()[:160])
        rc, out2, err2 = self.row.sh("elephant activate 'menus:ravel;%s;%s;%s;'" % (match[0][0], match[0][2], q), timeout=30)
        time.sleep(0.8)
        return ms, ents, "" if rc == 0 else "activate rc %d %s" % (rc, (out2 + err2).strip()[:160])

    def run_on(self, shell, res, animal, timing_runs):
        R = lambda check, st, ms=None, d="": res.add(self.row.name, self.launcher, check, st, ms, d)
        ms, rc, out, err = self.query("")
        ents = self.entries(out)
        shown = "\n".join(e[1] for e in ents)
        if len(ents) >= 150:
            R("list", "PASS", ms, "%d entries from the Elephant menu" % len(ents))
        else:
            R("list", "FAIL", ms, "%d entries; rc %d: %s" % (len(ents), rc, (out + err).strip()[:200]))
        # Walker prints the text Elephant gives it; JSON escapes are decoded first.
        self.check_clean(R, shown)
        self.check_hidden(R, shown)
        _, _, note = self.pick(animal, "Fixture %s page" % animal)
        active = shell.active_tab()
        ok = active and active["id"] == "tab:%d" % TARGETS[animal]
        R("switch", "PASS" if ok else "FAIL", None, ("activated '%s'" % animal) if ok else "active %s. %s" % (active and active["id"], note))
        _, _, note = self.pick(SPACE_QUERY, SPACE_QUERY)
        active = shell.active_tab()
        ok = active and active.get("workspace") == SPACE_QUERY
        R("space", "PASS" if ok else "FAIL", None, "activated the %s Space" % SPACE_QUERY if ok else "active %s. %s" % (active, note))
        _, _, note = self.pick(DEEP_TITLE, DEEP_TITLE)
        check_deep(R, shell, "activated '%s'" % DEEP_TITLE, note)
        times = sorted(self.query("")[0] for _ in range(timing_runs))
        med = times[len(times) // 2]
        R("speed", "PASS" if med <= LIST_LIMIT_MS else "FAIL", med,
          "elephant query (menu runs ravel, 200 of 500 tabs): median %.0f ms over %d" % (med, len(times)))

    def message(self, res, phase, expect):
        _, rc, out, err = self.query("")
        texts = [e[1] for e in self.entries(out)]
        st = "PASS" if any(expect in t for t in texts) else "FAIL"
        res.add(self.row.name, self.launcher, phase, st, None, "Elephant entries: %r" % texts[:2] if texts else (out + err).strip()[:150])


class KRunnerCase(Case):
    kind = "api"

    def __init__(self, row):
        Case.__init__(self, row, "krunner", "gdbus")

    def available(self):
        return self.row.sh("python3 -c 'import dbus, gi' && command -v gdbus")[0] == 0

    def match(self, q):
        t0 = time.time()
        rc, out, err = self.row.sh("gdbus call --session --timeout 20 --dest org.ravelbrowser.krunner "
                                   "--object-path /ravel --method org.kde.krunner1.Match %s" % shlex.quote(q), timeout=30)
        return (time.time() - t0) * 1000, rc, out, err

    @staticmethod
    def parse(out):
        # GVariant text: ([('tab:3', 'Title', 'ravel', 30, 0.9, {...}), ...],)
        s = r"""('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*")"""
        return [(a[1:-1], b[1:-1], n) for a, b, n in re.findall(r"\(%s, %s, '[^']*', (\d+), " % (s, s), out)]

    def run_on(self, shell, res, animal, timing_runs):
        R = lambda check, st, ms=None, d="": res.add(self.row.name, self.launcher, check, st, ms, d)
        ms, rc, out, err = self.match("Fixture")
        m = self.parse(out)
        if rc == 0 and len(m) >= 30:
            R("list", "PASS", ms, "Match('Fixture') -> %d matches (D-Bus activation from the .service file)" % len(m))
        else:
            R("list", "FAIL", ms, "rc %d, %d matches: %s" % (rc, len(m), (out + err).strip()[:200]))
        _, _, hout, _ = self.match("hostile")
        hm = [t for _, t, _ in self.parse(hout)]
        raw = hout.encode().decode("unicode_escape", "replace") if hm else ""
        literal = hostile_shows_literally("\n".join(hm))[0]
        R("clean", "PASS" if hm and literal and text_is_clean("".join(hm))[0] and "\\u202e" not in hout.lower() and "\\x1b" not in hout.lower()
          else "FAIL", None, "hostile match text: %r" % (hm[:1] or raw[:80]))
        leaked = []
        for s in SECRETS:
            leaked += [t for _, t, _ in self.parse(self.match(s)[2])]
        R("hidden", "PASS" if not leaked else "FAIL", None, "Match on the Sandboxed tabs' titles finds nothing" if not leaked else "leaked: %r" % leaked[:2])
        ids = [i for i, t, _ in self.parse(self.match(animal)[2]) if animal in t]
        if ids:
            self.row.sh("gdbus call --session --dest org.ravelbrowser.krunner --object-path /ravel "
                        "--method org.kde.krunner1.Run '%s' ''" % ids[0])
            time.sleep(0.8)
        active = shell.active_tab()
        ok = active and active["id"] == "tab:%d" % TARGETS[animal]
        R("switch", "PASS" if ok else "FAIL", None, "Run(%s)" % (ids[:1] or ["-"])[0] if ok else "active %s, ids %s" % (active and active["id"], ids[:2]))
        sids = [i for i, t, _ in self.parse(self.match(SPACE_QUERY)[2]) if i.startswith("space:")]
        if sids:
            self.row.sh("gdbus call --session --dest org.ravelbrowser.krunner --object-path /ravel "
                        "--method org.kde.krunner1.Run '%s' ''" % sids[0])
            time.sleep(0.8)
        active = shell.active_tab()
        ok = active and active.get("workspace") == SPACE_QUERY
        R("space", "PASS" if ok else "FAIL", None, "Run(%s)" % (sids[:1] or ["-"])[0] if ok else "active %s" % active)
        dids = [i for i, t, _ in self.parse(self.match(DEEP_TITLE)[2]) if DEEP_TITLE in t]
        if dids:
            self.row.sh("gdbus call --session --dest org.ravelbrowser.krunner --object-path /ravel "
                        "--method org.kde.krunner1.Run '%s' ''" % dids[0])
            time.sleep(0.8)
        check_deep(R, shell, "Run(%s)" % (dids[:1] or ["-"])[0], "no match for %r" % DEEP_TITLE if not dids else "")
        runs = [self.match("Filler 4") for _ in range(timing_runs)]
        times = sorted(r[0] for r in runs)
        med = times[len(times) // 2]
        found = min(len(self.parse(r[2])) for r in runs)
        R("speed", "PASS" if med <= LIST_LIMIT_MS and found else "FAIL", med,
          "Match('Filler 4') over D-Bus with 500 tabs: median %.0f ms over %d, %d matches" % (med, len(times), found))

    def message(self, res, phase, expect):
        _, rc, out, err = self.match("Fixture")
        texts = [t for _, t, _ in self.parse(out)]
        st = "PASS" if any(expect in t for t in texts) else "FAIL"
        res.add(self.row.name, self.launcher, phase, st, None, "Match returns: %r" % (texts[:1] or (out + err).strip()[:150]))


ULAUNCHER_PROBE = r"""
import json, pickle, sys, time
sys.path.insert(0, %(ext)r)
sys.argv = ["main.py"]
from ulauncher.api.shared.event import KeywordQueryEvent, ItemEnterEvent
from ulauncher.search.Query import Query
import main as ext
mode, arg = sys.argv[1:] if len(sys.argv) > 2 else (None, None)
mode, arg = %(mode)r, %(arg)r
t0 = time.time()
if mode == "query":
    action = ext.QueryListener().on_event(KeywordQueryEvent(Query("rt " + arg)), None)
    items = action.result_list if hasattr(action, "result_list") else action._result_list
    out = []
    for it in items:
        data = None
        enter = getattr(it, "_on_enter", None)  # the action; on_enter() is a method
        if hasattr(enter, "_data"):
            data = pickle.loads(enter._data)
        out.append({"name": it.get_name() if hasattr(it, "get_name") else it._name, "data": data})
    print(json.dumps({"ms": (time.time() - t0) * 1000, "items": out}))
else:
    ext.EnterListener().on_event(ItemEnterEvent(pickle.dumps(arg)), None)
    print(json.dumps({"ms": (time.time() - t0) * 1000}))
"""


class UlauncherCase(Case):
    kind = "api"

    def __init__(self, row):
        Case.__init__(self, row, "ulauncher", "ulauncher")

    @staticmethod
    def nix_runner():
        """nixpkgs' Ulauncher is a wrapped Python app: its interpreter, the line of its script that
        adds its modules, and the GI_TYPELIB_PATH its binary wrapper sets."""
        pkg = os.path.join(ARGS.env, "ulauncher-pkg", "bin")
        with open(os.path.join(pkg, ".ulauncher-wrapped")) as f:
            script = f.read().splitlines()
        py = script[0][2:].split()[0]
        sites = next(l for l in script if l.startswith("import sys;import site"))
        with open(os.path.join(pkg, "ulauncher"), "rb") as f:
            m = re.search(rb"--prefix 'GI_TYPELIB_PATH' ':' '([^']*)'", f.read())
        return py, sites, (m.group(1).decode() if m else "")

    def call(self, mode, arg):
        ext = "%s/.local/share/ulauncher/extensions/com.ravelbrowser.tabs" % self.row.home
        code = ULAUNCHER_PROBE % {"ext": ext, "mode": mode, "arg": arg}
        if self.row.container:
            rc, out, err = self.row.sh("cd %s && python3 -" % ext, stdin=code, timeout=30)
        else:
            py, sites, typelibs = self.nix_runner()
            rc, out, err = self.row.sh("cd %s && GI_TYPELIB_PATH=%s %s -" % (ext, shlex.quote(typelibs), py),
                                       stdin=sites + "\n" + code, timeout=30)
        try:
            return json.loads(out.strip().splitlines()[-1]), err
        except (ValueError, IndexError):
            return None, (out + err).strip()[-300:]

    def run_on(self, shell, res, animal, timing_runs):
        R = lambda check, st, ms=None, d="": res.add(self.row.name, self.launcher, check, st, ms, d)
        r, err = self.call("query", "")
        if r and len(r["items"]) >= 10:
            R("list", "PASS", r["ms"], "'rt ' -> %d result items (Ulauncher shows up to 12)" % len(r["items"]))
        else:
            R("list", "FAIL", None, "query failed: %s" % err)
            return
        h, _ = self.call("query", "hostile")
        names = [i["name"] for i in (h or {}).get("items", [])]
        R("clean", "PASS" if names and text_is_clean("".join(names))[0] and hostile_shows_literally("\n".join(names))[0]
          else "FAIL", None, "hostile result: %r" % names[:1])
        leaked = []
        for s in SECRETS:
            q, _ = self.call("query", s)
            leaked += [i["name"] for i in (q or {}).get("items", []) if s in i["name"]]
        R("hidden", "PASS" if not leaked else "FAIL", None, "no Sandboxed results" if not leaked else "leaked %r" % leaked[:2])
        q, _ = self.call("query", animal)
        data = [i["data"] for i in (q or {}).get("items", []) if animal in i["name"]]
        if data:
            self.call("enter", data[0])
            time.sleep(0.5)
        active = shell.active_tab()
        ok = active and active["id"] == "tab:%d" % TARGETS[animal]
        R("switch", "PASS" if ok else "FAIL", None, "Enter on '%s'" % animal if ok else "active %s data %s" % (active and active["id"], data[:1]))
        q, _ = self.call("query", SPACE_QUERY)
        data = [i["data"] for i in (q or {}).get("items", []) if str(i["data"]).startswith("space:")]
        if data:
            self.call("enter", data[0])
            time.sleep(0.5)
        active = shell.active_tab()
        ok = active and active.get("workspace") == SPACE_QUERY
        R("space", "PASS" if ok else "FAIL", None, "Enter on the %s Space" % SPACE_QUERY if ok else "active %s" % active)
        q, _ = self.call("query", DEEP_TITLE)
        data = [i["data"] for i in (q or {}).get("items", []) if DEEP_TITLE in i["name"]]
        if data:
            self.call("enter", data[0])
            time.sleep(0.5)
        check_deep(R, shell, "Enter on '%s'" % DEEP_TITLE, "no result for %r" % DEEP_TITLE if not data else "")
        times = sorted(t for t in ((self.call("query", "Filler 4")[0] or {}).get("ms") for _ in range(timing_runs)) if t)
        med = times[len(times) // 2] if times else None
        R("speed", "PASS" if med is not None and med <= LIST_LIMIT_MS else "FAIL", med,
          "query listener with 500 tabs: median %.0f ms" % med if med is not None else "no timing")

    def message(self, res, phase, expect):
        r, err = self.call("query", "")
        names = [i["name"] for i in (r or {}).get("items", [])]
        st = "PASS" if any(expect in n for n in names) else "FAIL"
        res.add(self.row.name, self.launcher, phase, st, None, "result: %r" % (names[:1] or err[:150]))


class VicinaeCase(Case):
    def __init__(self, row):
        Case.__init__(self, row, "vicinae", "vicinae")
        self.started = False

    def run_ui(self, query, tag):
        if not self.started:
            self.row.bg("vicinae server", "vicinae-server")
            self.started = True
            time.sleep(4)
        return Case.run_ui(self, query, tag)


def cases_for(row):
    out = []
    wl = row.wayland
    x11_rofi = row.name == "ubuntu"  # Ubuntu 24.04's Rofi 1.7.5 is X11 only
    for launcher, binary in (("fuzzel", "fuzzel"), ("wofi", "wofi"), ("tofi", "tofi"), ("bemenu", "bemenu")):
        out.append(Case(row, launcher, binary))
    out.append(RofiScriptCase(row, "rofi", "rofi", label="rofi-script", x11=x11_rofi))
    out.append(Case(row, "rofi", "rofi", label="rofi-dmenu", x11=x11_rofi,
                    wrapper="~/.local/share/ravel/launchers/ravel-rofi --dmenu"))
    out.append(KRunnerCase(row))
    out.append(UlauncherCase(row))
    if row.name == "nixpkgs":
        out.append(WalkerCase(row))
        out.append(VicinaeCase(row))
        out.append(Case(row, "anyrun", "anyrun"))
    if not wl:
        for c in out:
            if not getattr(c, "x11", False) and c.kind == "dmenu":
                c.no_display = True
    return out


TARGETS = {}
DEEP_ID = None


def check_deep(R, shell, how, note):
    """The "deep" check: picking a tab outside the 200 most relevant items switches Ravel to it."""
    active = shell.active_tab(DEEP_TITLE) or shell.active_tab()
    ok = active and active["id"] == "tab:%d" % DEEP_ID
    R("deep", "PASS" if ok else "FAIL", None,
      ("%s (a tab outside the 200 most relevant): Ravel switched to it" % how) if ok
      else "active %s. %s" % (active and active["id"], note))


def main():
    global ARGS, TARGETS, DEEP_ID
    ap = argparse.ArgumentParser()
    ap.add_argument("--ravel", required=True)
    ap.add_argument("--env", required=True, help="the nixpkgs launchers env")
    ap.add_argument("--out", required=True)
    ap.add_argument("--rows", default="arch,fedora,ubuntu,nixpkgs")
    ap.add_argument("--only", default="", help="regex on launcher names")
    ap.add_argument("--timing-runs", type=int, default=4)
    ap.add_argument("--nixpkgs-rev", default="")
    ARGS = ap.parse_args()
    os.makedirs(ARGS.out, exist_ok=True)
    res = Results()
    session, TARGETS, hostile_id, sandboxed_ids = fixture_session()
    DEEP_ID = next(t["id"] for t in session["tabs"] if t["title"] == DEEP_TITLE)
    shell = Shell()
    log("starting ravel-shell with %d tabs" % len(session["tabs"]))
    shell.start(session)

    # Ravel-side facts, independent of any launcher.
    times = []
    for _ in range(10):
        t0 = time.time()
        rc = shell.cli(["palette", "list", "--dmenu", "--limit", "200"])[0]
        times.append((time.time() - t0) * 1000)
    times.sort()
    res.add("ravel", "-", "cli-speed", "PASS" if times[5] <= LIST_LIMIT_MS else "FAIL", times[5],
            "ravel palette list --dmenu --limit 200 with %d tabs: median %.0f ms, max %.0f ms" % (len(session["tabs"]), times[5], times[-1]))
    top = [it["id"] for it in shell.items()]
    deep_found = [it["id"] for it in shell.items(query=DEEP_TITLE)]
    ok = "tab:%d" % DEEP_ID not in top and "tab:%d" % DEEP_ID in deep_found
    res.add("ravel", "-", "deep-fixture", "PASS" if ok else "FAIL", None,
            "'%s' is outside the 200 most relevant items and found by a query" % DEEP_TITLE if ok
            else "'%s': in top 200 %s, found by query %s" % (DEEP_TITLE, "tab:%d" % DEEP_ID in top, deep_found[:3]))
    refused = []
    for tid in sandboxed_ids[:2]:
        rc, out, err = shell.exec_id("tab:%d" % tid)
        refused.append(rc != 0)
    active = shell.active_tab()
    res.add("ravel", "-", "sandboxed-exec", "PASS" if all(refused) and active and int(active["id"][4:]) not in sandboxed_ids else "FAIL",
            None, "palette exec of a Sandboxed tab is refused" if all(refused) else "a Sandboxed tab could be opened from palette.sock")

    rows = []
    for name in [r for r in ARGS.rows.split(",") if r]:
        row = Row(name)
        log("row", name, "starting")
        try:
            row.start()
        except Exception as e:  # noqa: BLE001 - one broken row shouldn't stop the others
            res.add(name, "-", "row", "FAIL", None, "row did not start: %s" % e)
            continue
        rows.append(row)
        with open(os.path.join(row.host_out, "packages.json"), "w") as f:
            json.dump({"os": row.os, "packages": row.packages, "wayland": row.wayland}, f)

    # Phase "on": connect and drive every launcher.
    animals = iter(ANIMALS)
    live = []
    for row in rows:
        for case in cases_for(row):
            if ARGS.only and not re.search(ARGS.only, case.launcher):
                continue
            if not case.available():
                res.add(row.name, case.launcher, "available", "SKIP", None, "%s isn't packaged for %s" % (case.binary, row.os))
                continue
            if getattr(case, "no_display", False):
                res.add(row.name, case.launcher, "available", "SKIP", None, "no headless Wayland session in this row")
                continue
            rc, out, err = row.sh("ravel launchers connect %s && ravel launchers connect %s" % (case.connect_name, case.connect_name))
            ok = rc == 0 and "already connected; nothing changed" in out
            res.add(row.name, case.launcher, "connect", "PASS" if ok else "FAIL", None,
                    "connect wrote the recipe; a second connect changed nothing" if ok else (out + err).strip()[-200:])
            if not ok:
                continue
            animal = next(animals)
            try:
                case.run_on(shell, res, animal, ARGS.timing_runs)
            except Exception as e:  # noqa: BLE001
                res.add(row.name, case.launcher, "error", "FAIL", None, "driver error: %r" % e)
            live.append(case)

    # Phase "off": the launcher switch turned off while Ravel runs.
    shell.write_config(False)
    shell.wait_palette(False)
    for case in live:
        try:
            case.message(res, "switch-off", "Launcher search is off")
        except Exception as e:  # noqa: BLE001
            res.add(case.row.name, case.launcher, "switch-off", "FAIL", None, "driver error: %r" % e)
    shell.write_config(True)
    shell.wait_palette(True)

    # Phase "stopped": Ravel not running.
    shell.stop()
    for case in live:
        try:
            case.message(res, "not-running", "Ravel isn't running")
        except Exception as e:  # noqa: BLE001
            res.add(case.row.name, case.launcher, "not-running", "FAIL", None, "driver error: %r" % e)

    # Disconnect: removes exactly what connect wrote.
    for case in live:
        if case.launcher == "rofi-dmenu":
            continue
        rc, out, err = case.row.sh("ravel launchers disconnect %s && ravel --json launchers status" % case.connect_name)
        left = []
        try:
            st = json.loads(out[out.index("["):])
            me = next(r for r in st if r["launcher"] == case.connect_name)
            left = [f["path"] for f in me["files"] if f["state"] != "missing" and not (case.connect_name in ("fuzzel", "wofi", "tofi", "bemenu", "anyrun", "rofi", "vicinae") and f["path"].endswith("ravel-dmenu"))]
        except (ValueError, StopIteration) as e:
            left = ["status unreadable: %s" % e]
        res.add(case.row.name, case.launcher, "disconnect", "PASS" if rc == 0 and not left else "FAIL", None,
                "every file connect wrote is gone" if not left else "left: %s" % left)

    for row in rows:
        row.stop()
    res.f.close()
    log("results in", res.path)


if __name__ == "__main__":
    main()
