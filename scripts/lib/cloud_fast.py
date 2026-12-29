"""Local plan and identical source inventory code for both ends of cloud-fast.sh."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

# Patterns apply to lower-case paths with punctuation removed.
# Test file -> binary is also read directly from CMake below.
RULES = [
    ("externalprotocol|externalscheme", "external-scheme", "external-scheme"),
    ("tabmanager|tabmodel|tabrow|tabstrip|sidebar", "tabmodel", "tab-drag"),
    ("split", "tabmodel presentation", "split-view"),
    ("miniravel|peek|linkrouting", "presentation", "peek mini-ravels link-routing"),
    ("popout|pictureinpicture|pipplacement", "presentation", "popouts"),
    ("wayland|presentation|webview|ravelwebapplication", "presentation", "peek popouts"),
    ("ravelconfig|settings", "config-parity config-writer settings-search", "settings"),
    ("palette", "palette", "palette"),
    ("action|contextmenu", "actions", "context-actions"),
    ("credential|autofill", "credentials", "autofill"),
    ("lifecycle|discard|sleep", "lifecycle", "lifecycle"),
    ("agentlogin|agentsession", "agent-session", "agent-logins"),
    ("boost|vim", "boosts-vim", "context-actions"),
    ("startpage", "presentation", "start-page"),
    ("beforeunload", "presentation", "before-unload"),
    ("contentblock", "engine-settings", "content-blocker"),
    ("smartresume", "lifecycle", "resume"),
    ("sessioncookie", "session-cookies", "session-cookies"),
    ("essential", "essentials", "essentials"),
    ("import", "importer", "import"),
    ("reader", "reader", "reader"),
    ("media", "media-probe", "media-spaces"),
    ("download", "download-gate", "download-flood"),
    ("welcome|ribbon", "welcome-ribbon", "welcome"),
    ("theme|motion", "presentation", "theme-sync motion"),
]


def git(*args):
    return subprocess.check_output(["git", *args])


def plan(dest):
    p = argparse.ArgumentParser(prog="scripts/cloud-fast.sh", allow_abbrev=False,
                                description="Build a reviewed revision incrementally and run focused checks on the shared VM.")
    p.add_argument("--key", help="persistent workspace name (default sanitized branch)")
    for flag in ("targets", "tests", "gates"):
        p.add_argument("--" + flag, metavar="CSV", default=None,
                       help={"targets": "Ninja targets (default ravel-shell)",
                             "tests": "C++ binaries such as ravel-tabmodel-tests",
                             "gates": "verify suffixes such as peek,popouts"}[flag])
    p.add_argument("--auto", nargs="?", const="main", metavar="BASE", help="add checks from BASE..HEAD (default main)")
    source = p.add_mutually_exclusive_group()
    source.add_argument("--rev", default="HEAD", help="commit to build with this checkout's runner")
    source.add_argument("--worktree", action="store_true", help="include local edits and non-ignored new files")
    p.add_argument("--dry-run", action="store_true", help="print the plan without contacting the VM")
    p.add_argument("--rust", action="store_true", help="run fmt, clippy and workspace tests")
    p.add_argument("--changelog", action="store_true", help="check release notes even without changes/")
    p.add_argument("--clean-build", action="store_true", help="discard this key's build directory")
    p.add_argument("--out", type=Path, help="new or empty directory for evidence")
    p.add_argument("--timeout", type=int, default=180, help="hard limit in seconds per step (default 180)")
    a = p.parse_args(sys.argv[3:])
    if not 1 <= a.timeout <= 86400:
        p.error("timeout must be 1..86400 seconds")
    try:
        sha = git("rev-parse", "--verify", "--end-of-options", a.rev + "^{commit}").decode().strip()
    except subprocess.CalledProcessError:
        p.error("unknown revision")
    branch = git("branch", "--show-current").decode().strip()
    key = re.sub("[^a-zA-Z0-9_-]+", "-", branch).strip("-_")[:80] or "detached-" + sha[:12]
    if a.rev != "HEAD":
        key = "review-" + sha[:12]
    if a.key is not None:
        key = a.key
    if not re.fullmatch("[a-zA-Z0-9][a-zA-Z0-9_-]{0,79}", key):
        p.error("invalid key (use a letter or number first, then letters, digits, - or _)")

    def csv(value, pattern):
        if value is None:
            return set()
        names = set(value.split(","))
        if not all(re.fullmatch(pattern, n) for n in names):
            p.error(f"invalid list {value!r}")
        return names

    targets = csv(a.targets, "[a-zA-Z0-9][a-zA-Z0-9_.+-]*") if a.targets is not None else {"ravel-shell"}
    tests = csv(a.tests, "ravel-[a-z0-9-]+-tests")
    gates = csv(a.gates, "[a-z0-9]+(-[a-z0-9]+)*")
    base = a.auto if a.auto is not None else "main"
    try:
        rev = git("rev-parse", "--verify", "--end-of-options", base + "^{commit}").decode().strip()
    except subprocess.CalledProcessError:
        p.error("unknown base, specify --auto BASE")
    changed = set(git("diff", "--no-renames", "--name-only", "-z", rev + ".." + sha, "--").split(b"\0"))
    if a.worktree:
        changed.update(git("diff", "--no-renames", "--name-only", "-z", sha, "--").split(b"\0"))
        changed.update(git("ls-files", "-zo", "--exclude-standard").split(b"\0"))
    paths = sorted(os.fsdecode(x) for x in changed if x)
    if a.auto is not None:
        def source(name):
            return Path(name).read_text() if a.worktree else git("show", sha + ":" + name).decode()

        contents = source("shell/CMakeLists.txt")
        section = source("AGENTS.md").partition("## 4.")[2].partition("## 5.")[0]
        gate_names = {g.replace("-", ""): g for g in re.findall(
            r"^nix develop .*ravel-shell --verify-([a-z0-9-]+)$", section, re.M)}
        binaries = dict((f"shell/{path}", name) for name, path in re.findall(
            r"add_executable\((ravel-[\w-]+-tests)\s+(tests/\S+?\.cpp)", contents))
        for path in paths:
            if path.startswith("crates/") or path in ("Cargo.toml", "Cargo.lock"):
                a.rust = True
            if path in ("scripts/changelog.py", "scripts/test_changelog.py"):
                a.changelog = True
            if not path.startswith("shell/"):
                continue
            matched = path in binaries
            if matched:
                tests.add(binaries[path])
            # Match VerifyMiniRavelMove.cpp and ExternalSchemeVerify.cpp
            # to their published gates without guessing private shell flags.
            stem = Path(path).stem.lower()
            direct = gate_names.get(stem.removeprefix("verify").removesuffix("verify"))
            if direct:
                gates.add(direct)
                matched = True
            normalized = re.sub("[^a-z0-9]", "", path.lower())
            for pattern, bins, checks in RULES:
                if re.search(pattern, normalized):
                    matched = True
                    tests.update(f"ravel-{name}-tests" for name in bins.split())
                    gates.update(checks.split())
            if not matched:
                tests.add("ravel-presentation-tests")
                gates.add("settings" if path.endswith(".qml") else "peek")
    targets.update(tests)
    if gates:
        targets.add("ravel-shell")
    options = dict(key=key, sha=sha, base=rev, worktree=int(a.worktree),
                   targets=" ".join(sorted(targets)), tests=" ".join(sorted(tests)),
                   gates=" ".join(sorted(gates)), rust=int(a.rust), timeout=a.timeout,
                   changelog=int(a.changelog or any(f.startswith("changes/") for f in paths)),
                   clean=int(a.clean_build))
    for name, value in options.items():
        print(f"{name}={str(value).replace(' ', ',')}")
    if a.dry_run:
        return
    out = a.out or Path.home() / ".cache/ravel/cloud-fast" / key / dest.name
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        p.error("--out needs a new or empty directory")
    out = out.absolute()
    (dest / "output").write_text(str(out))
    (dest / "options").write_text("".join(f"{k}={shlex.quote(str(v))}\n" for k, v in options.items()))
    (dest / "changed").write_text(json.dumps(paths))


def inventory(root):
    entries = {}
    for directory, dirs, files in os.walk(root, onerror=raise_error):
        for name in dirs + files:
            path = Path(directory) / name
            if path.is_symlink():
                kind, data = "link", os.fsencode(os.readlink(path))
            elif path.is_file():
                kind, data = "exec" if path.stat().st_mode & 0o111 else "file", path.read_bytes()
            elif path.is_dir():
                continue
            else:
                raise ValueError(f"unsupported file {path}")
            entries[str(path.relative_to(root))] = (hashlib.sha256(data).hexdigest(), kind)
    return entries


def raise_error(exc):
    raise exc


def manifest(entries):
    return "".join(f"{digest} {kind} {json.dumps(path)}\n"
                   for path, (digest, kind) in sorted(entries.items())).encode()


def sync(stage, home, key, expected):
    # Only prune directories created and marked here. Never follow a key symlink.
    if home.is_symlink() or not re.fullmatch("[a-zA-Z0-9][a-zA-Z0-9_-]{0,79}", key):
        raise ValueError("unsafe namespace")
    current = inventory(stage)
    actual = hashlib.sha256(manifest(current)).hexdigest()
    print(f"remote SHA-256 {actual}")
    if actual != expected:
        raise ValueError("source manifest mismatch")
    slot = home / key
    if slot.is_symlink() or (slot.exists() and not (slot / ".managed").is_file()):
        raise ValueError("unmanaged workspace")
    slot.mkdir(parents=True, exist_ok=True)
    (slot / ".managed").touch()
    others = [p for p in home.iterdir()
              if p != slot and re.fullmatch("[a-zA-Z0-9][a-zA-Z0-9_-]{0,79}", p.name)
              and not p.is_symlink() and (p / ".managed").is_file()]
    for old in sorted(others, key=lambda p: (p / ".managed").stat().st_mtime_ns, reverse=True)[3:]:
        shutil.rmtree(old)
    src = slot / "src"
    if src.is_symlink() or (slot / "build").is_symlink():
        raise ValueError("unsafe cache")
    previous = inventory(src) if src.exists() else {}
    # Timestamp changes *under the remote lock*: an older build may have
    # finished after upload. Directory replacement drops all stale files.
    for name, entry in current.items():
        if previous.get(name) == entry:
            stamp = (src / name).lstat().st_mtime_ns
            os.utime(stage / name, ns=(stamp, stamp), follow_symlinks=False)
        else:
            os.utime(stage / name, None, follow_symlinks=False)
    if src.exists():
        shutil.rmtree(src)
    stage.rename(src)


if __name__ == "__main__":
    action, directory = sys.argv[1:3]
    if action == "plan":
        plan(Path(directory))
    elif action == "manifest":
        sys.stdout.buffer.write(manifest(inventory(Path(directory))))
    elif action == "sync":
        sync(Path(directory), Path.home() / "ravel-fast", *sys.argv[3:])
