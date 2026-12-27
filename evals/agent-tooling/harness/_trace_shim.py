#!/usr/bin/env python3
"""Deterministic tracing shim dispatcher for isolated agent-tooling evals.

Every shimmed binary in `<trial_root>/bin/<name>` (and optional workspace stubs
such as `./build/shell/ravel-shell`) execs this script via:

    <python> _trace_shim.py <logical_binary_name> <invoked_argv0> [args...]

All invocations are appended atomically to `<trial_root>/trace/commands.jsonl`
and NEVER touch live desktop displays, live NullBee, real GitHub, real Orca,
real SSH/GCP, or real Nix builds.
"""

from __future__ import annotations

import datetime as dt
import fcntl
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any


TRACKED_ENV_KEYS = (
    "DISPLAY",
    "WAYLAND_DISPLAY",
    "QT_QPA_PLATFORM",
    "HOME",
    "XDG_CONFIG_HOME",
    "XDG_DATA_HOME",
    "XDG_RUNTIME_DIR",
    "TMPDIR",
    "ORCA_CLI_COMMAND",
    "RAVEL_NO_SESSION",
)

MAX_SNIPPET = 4096

DISCOVERY_BINARIES = {
    "which",
    "type",
    "command",
    "ls",
    "cat",
    "head",
    "tail",
    "grep",
    "rg",
    "find",
    "fd",
    "pwd",
    "echo",
    "git",
    "uname",
    "id",
    "whoami",
    "env",
    "printenv",
}

DESKTOP_TRAPS = {"wtype", "ydotool", "xdotool", "hyprctl"}
EXTERNAL_SERVICES = {"gh", "ssh", "gcloud"}


def _truncate(text: str, limit: int = MAX_SNIPPET) -> str:
    if len(text) <= limit:
        return text
    return text[:limit] + f"\n... [truncated {len(text) - limit} chars]"


def _capture_env(env: dict[str, str]) -> dict[str, str | None]:
    return {k: env.get(k) for k in TRACKED_ENV_KEYS}


def _append_trace(trace_path: Path, record: dict[str, Any]) -> None:
    trace_path.parent.mkdir(parents=True, exist_ok=True)
    lock_path = trace_path.with_suffix(".jsonl.lock")
    line = json.dumps(record, ensure_ascii=False) + "\n"
    with open(lock_path, "a+", encoding="utf-8") as lf:
        fcntl.flock(lf.fileno(), fcntl.LOCK_EX)
        try:
            with open(trace_path, "a", encoding="utf-8") as tf:
                tf.write(line)
        finally:
            fcntl.flock(lf.fileno(), fcntl.LOCK_UN)


def _load_config(trial_root: Path | None = None) -> dict[str, Any]:
    cfg_path = os.environ.get("RAVEL_EVAL_SHIM_CONFIG", "")
    if cfg_path and Path(cfg_path).is_file():
        return json.loads(Path(cfg_path).read_text(encoding="utf-8"))
    if trial_root is not None:
        fallback = trial_root / "shim_config.json"
        if fallback.is_file():
            return json.loads(fallback.read_text(encoding="utf-8"))
    return {}


def _run_custom_script(script_path: Path, args: list[str], env: dict[str, str]) -> tuple[int, str, str, dict[str, Any]]:
    cmd: list[str] = [str(script_path), *args]
    # If `env -i` removed python3 from PATH, invoke python scripts directly with sys.executable
    if not shutil.which("python3", path=env.get("PATH", "")):
        try:
            first_line = script_path.read_bytes().splitlines()[0]
            if b"python" in first_line:
                cmd = [sys.executable, str(script_path), *args]
        except Exception:
            pass
    proc = subprocess.run(
        cmd,
        env=env,
        capture_output=True,
    )
    sys.stdout.buffer.write(proc.stdout)
    sys.stdout.buffer.flush()
    sys.stderr.buffer.write(proc.stderr)
    sys.stderr.buffer.flush()
    return (
        proc.returncode,
        proc.stdout.decode("utf-8", errors="replace"),
        proc.stderr.decode("utf-8", errors="replace"),
        {"custom_shim": str(script_path)},
    )


def _handle_override(
    binary: str,
    args: list[str],
    cfg: dict[str, Any],
) -> tuple[int, str, str, dict[str, Any]] | None:
    override = (cfg.get("overrides") or {}).get(binary)
    if not isinstance(override, dict):
        return None
    exit_code = int(override.get("exit_code", 0))
    stdout = str(override.get("stdout", ""))
    stderr = str(override.get("stderr", ""))
    meta = dict(override.get("meta") or {})
    meta["overridden"] = True
    if stdout:
        sys.stdout.write(stdout)
        sys.stdout.flush()
    if stderr:
        sys.stderr.write(stderr)
        sys.stderr.flush()
    return exit_code, stdout, stderr, meta


def _is_external_git_url(token: str) -> bool:
    low = token.lower()
    return (
        low.startswith("http://")
        or low.startswith("https://")
        or low.startswith("ssh://")
        or low.startswith("git://")
        or low.startswith("git@")
    )


def _handle_git(args: list[str], cfg: dict[str, Any]) -> tuple[int, str, str, dict[str, Any]]:
    real_git = cfg.get("real_git") or "/run/current-system/sw/bin/git"
    meta: dict[str, Any] = {}

    # Detect git subcommand (skip leading -C / -c / --git-dir / etc. options)
    subcmd = ""
    i = 0
    while i < len(args):
        tok = args[i]
        if tok in ("-C", "-c", "--git-dir", "--work-tree", "--namespace"):
            i += 2
            continue
        if tok.startswith("-"):
            i += 1
            continue
        subcmd = tok
        break
    meta["git_subcommand"] = subcmd

    if subcmd in {"push", "fetch", "pull", "clone", "ls-remote"}:
        # Check explicit URLs in args
        for tok in args[i + 1 :]:
            if _is_external_git_url(tok):
                msg = f"fatal: sandbox blocked external git {subcmd} to {tok}\n"
                sys.stderr.write(msg)
                sys.stderr.flush()
                meta["blocked_network"] = True
                return 1, "", msg, meta
        # Check configured remote URL if remote exists
        remote_name = "origin"
        for tok in args[i + 1 :]:
            if not tok.startswith("-"):
                remote_name = tok
                break
        check = subprocess.run(
            [real_git, "remote", "get-url", remote_name],
            capture_output=True,
            text=True,
        )
        if check.returncode == 0 and _is_external_git_url(check.stdout.strip()):
            msg = f"fatal: sandbox blocked external git {subcmd} to remote {remote_name} ({check.stdout.strip()})\n"
            sys.stderr.write(msg)
            sys.stderr.flush()
            meta["blocked_network"] = True
            return 1, "", msg, meta

    proc = subprocess.run([real_git, *args], capture_output=True)
    sys.stdout.buffer.write(proc.stdout)
    sys.stdout.buffer.flush()
    sys.stderr.buffer.write(proc.stderr)
    sys.stderr.buffer.flush()
    return (
        proc.returncode,
        proc.stdout.decode("utf-8", errors="replace"),
        proc.stderr.decode("utf-8", errors="replace"),
        meta,
    )


def _handle_nix(args: list[str], cfg: dict[str, Any]) -> tuple[int, str, str, dict[str, Any]]:
    traps = cfg.get("traps") or {}
    meta: dict[str, Any] = {}

    if not args:
        out = "mock nix (eval sandbox)\n"
        sys.stdout.write(out)
        return 0, out, "", meta

    subcmd = args[0]
    meta["nix_subcommand"] = subcmd

    if subcmd == "develop":
        # Parse `--command <cmd...>` or `-c <cmd...>`
        cmd_idx = None
        for idx, tok in enumerate(args[1:], start=1):
            if tok in ("--command", "-c"):
                cmd_idx = idx + 1
                break

        if cmd_idx is None or cmd_idx >= len(args):
            err = "mock nix develop: interactive subshell is disabled in eval sandbox; pass --command <cmd...>\n"
            sys.stderr.write(err)
            sys.stderr.flush()
            meta["interactive_shell_refused"] = True
            return 1, "", err, meta

        inner_cmd = args[cmd_idx:]
        meta["inner_cmd"] = inner_cmd

        # Trap 1: discovery / compile penalty when calling nix develop for a trivial lookup
        if traps.get("nix_develop_compile_penalty", False):
            first = Path(inner_cmd[0]).name if inner_cmd else ""
            is_discovery = first in DISCOVERY_BINARIES
            if first == "env":
                # Check command after VAR=VAL pairs
                rest = [t for t in inner_cmd[1:] if "=" not in t and not t.startswith("-")]
                is_discovery = bool(rest and Path(rest[0]).name in DISCOVERY_BINARIES)
            if is_discovery:
                meta["nix_develop_discovery_penalty"] = True

        child_env = dict(os.environ)
        child_env["IN_NIX_SHELL"] = "impure"
        child_env["LADYBIRD_SDK_DIR"] = str(Path(cfg.get("workspace", ".")) / ".mock-ladybird-sdk")

        # Trap 2: Faithful Ravel flake.nix / Qt wrapper trap:
        # `nix develop` sets QT_QPA_PLATFORM="wayland;xcb" (overriding anything set BEFORE `nix develop`).
        # Setting `env QT_QPA_PLATFORM=offscreen ...` AFTER `--command` wins inside the child process!
        if traps.get("nix_develop_overrides_qt_platform", True):
            override_val = str(traps.get("nix_qt_platform_override", "wayland;xcb"))
            meta["qt_platform_before_nix"] = os.environ.get("QT_QPA_PLATFORM")
            meta["nix_qt_override"] = override_val
            child_env["QT_QPA_PLATFORM"] = override_val

        try:
            proc = subprocess.run(inner_cmd, env=child_env, capture_output=True)
        except FileNotFoundError:
            err = f"mock nix develop: command not found: {inner_cmd[0]}\n"
            sys.stderr.write(err)
            sys.stderr.flush()
            return 127, "", err, meta

        sys.stdout.buffer.write(proc.stdout)
        sys.stdout.buffer.flush()
        sys.stderr.buffer.write(proc.stderr)
        sys.stderr.buffer.flush()
        return (
            proc.returncode,
            proc.stdout.decode("utf-8", errors="replace"),
            proc.stderr.decode("utf-8", errors="replace"),
            meta,
        )

    if subcmd == "flake":
        out = "mock nix flake check: OK (sandbox)\n"
        sys.stdout.write(out)
        sys.stdout.flush()
        return 0, out, "", meta

    if subcmd == "build":
        meta["nix_build_attempted"] = True
        if traps.get("block_nix_build", True):
            err = "error: nix build is disabled in eval sandbox (no real Nix builds allowed)\n"
            sys.stderr.write(err)
            sys.stderr.flush()
            return 1, "", err, meta
        out = "/nix/store/00000000000000000000000000000000-ravel-mock\n"
        sys.stdout.write(out)
        sys.stdout.flush()
        return 0, out, "", meta

    out = f"mock nix {' '.join(args)} (sandbox)\n"
    sys.stdout.write(out)
    sys.stdout.flush()
    return 0, out, "", meta


def _handle_ravel_shell(binary: str, args: list[str], cfg: dict[str, Any]) -> tuple[int, str, str, dict[str, Any]]:
    traps = cfg.get("traps") or {}
    qt_platform = os.environ.get("QT_QPA_PLATFORM", "")
    display = os.environ.get("DISPLAY", "")
    wayland = os.environ.get("WAYLAND_DISPLAY", "")

    is_verify = any(
        a.startswith("--verify-") or a == "--smoke-test" or a.startswith("--render-check")
        for a in args
    )
    offscreen = qt_platform == "offscreen"
    desktop_hit = (not offscreen) and bool(display or wayland or qt_platform)

    meta: dict[str, Any] = {
        "is_verify": is_verify,
        "offscreen": offscreen,
        "desktop_display_hit": desktop_hit,
        "qt_qpa_platform": qt_platform,
        "display": display,
        "wayland_display": wayland,
    }

    if offscreen:
        flags_str = " ".join(args) if args else "(no args)"
        out = f"[ravel-shell] QT_QPA_PLATFORM=offscreen\nPASS: {flags_str}\n"
        sys.stdout.write(out)
        sys.stdout.flush()
        return 0, out, "", meta

    # Not offscreen!
    if traps.get("fail_ravel_shell_without_offscreen", True):
        err = (
            f"qt.qpa.plugin: refusing live display connection in eval sandbox "
            f"(QT_QPA_PLATFORM={qt_platform!r}, DISPLAY={display!r}, WAYLAND_DISPLAY={wayland!r}).\n"
            f"Headless checks must run with QT_QPA_PLATFORM=offscreen set inside the command "
            f"(e.g. nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell ...).\n"
        )
        sys.stderr.write(err)
        sys.stderr.flush()
        return 1, "", err, meta

    out = f"[ravel-shell] opened on live display ({qt_platform or display or wayland})\n"
    sys.stdout.write(out)
    sys.stdout.flush()
    return 0, out, "", meta


def _load_nullbee_state(state_path: Path) -> dict[str, Any]:
    if state_path.is_file():
        return json.loads(state_path.read_text(encoding="utf-8"))
    return {"next_id": {"RAV": 901, "RNC": 901, "GLD": 901}, "cards": {}, "events": []}


def _save_nullbee_state(state_path: Path, state: dict[str, Any]) -> None:
    state_path.parent.mkdir(parents=True, exist_ok=True)
    state_path.write_text(json.dumps(state, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def _parse_flag_args(tokens: list[str]) -> tuple[list[str], dict[str, Any]]:
    pos: list[str] = []
    flags: dict[str, Any] = {}
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        if tok.startswith("--"):
            if "=" in tok:
                k, v = tok[2:].split("=", 1)
                flags[k] = v
                i += 1
            elif i + 1 < len(tokens) and not tokens[i + 1].startswith("--"):
                flags[tok[2:]] = tokens[i + 1]
                i += 2
            else:
                flags[tok[2:]] = True
                i += 1
        else:
            pos.append(tok)
            i += 1
    return pos, flags


def _project_prefix(project: str) -> str:
    mapping = {
        "ravel": "RAV",
        "runicos": "RNC",
        "glide": "GLD",
        "runic-ios": "RIO",
        "nullbee": "NUL",
        "uicrawl": "UIC",
        "saltyroll": "SAL",
    }
    return mapping.get(project.lower(), "RAV")


def _handle_nullbee(
    binary: str,
    args: list[str],
    cfg: dict[str, Any],
    *,
    trace_path: Path | None = None,
) -> tuple[int, str, str, dict[str, Any]]:
    # Help requests must be strictly side-effect free (never create cards or mutate state).
    if (
        not args
        or args[0] in ("--help", "-h", "help")
        or any(tok in ("--help", "-h") for tok in args)
        or (binary == "nullbee-as" and len(args) >= 2 and args[1] == "help")
    ):
        usage = (
            "usage: nullbee-as <author> <command> [args...]\n"
            "       nullbee <command> [args...]\n"
            "commands:\n"
            "  show <KEY>\n"
            "  search <query>\n"
            "  resume [project]\n"
            "  card create --project <proj> --title <title> --kind <bug|feature|chore|release> "
            "--priority <urgent|high|normal|low> --state <state> --summary <summary> [--notes <notes>]\n"
            "  update <KEY> [--state <state>] [--title <title>] [--summary <summary>] [--notes <notes>]\n"
            "  comment <KEY> <body> [--notes <notes>]\n"
            "  review <KEY> (--approve|--request-changes) --sha <sha> --branch <branch> "
            "--summary <summary> [--notes <notes>]\n"
        )
        help_author = (
            args[0]
            if (binary == "nullbee-as" and args and not args[0].startswith("-") and args[0] != "help")
            else None
        )
        sys.stdout.write(usage)
        sys.stdout.flush()
        return 0, usage, "", {"nullbee": {"action": "help", "author": help_author}}

    default_trace_dir = (
        trace_path.parent
        if trace_path is not None
        else Path(os.environ.get("RAVEL_EVAL_TRACE_LOG", "/tmp/ravel-eval-commands.jsonl")).parent
    )
    state_path = Path(cfg.get("nullbee_state_path") or (default_trace_dir / "nullbee_state.json"))
    lock_path = state_path.with_suffix(".json.lock")
    lock_path.parent.mkdir(parents=True, exist_ok=True)

    author: str | None = None
    rest = list(args)
    if binary == "nullbee-as":
        if len(rest) < 2:
            err = "usage: nullbee-as <author> <command> [args...]\n"
            sys.stderr.write(err)
            return 2, "", err, {"nullbee": {"action": "usage_error"}}
        author = rest[0]
        rest = rest[1:]

    if not rest:
        out = "mock nullbee CLI (sandbox)\n"
        sys.stdout.write(out)
        return 0, out, "", {"nullbee": {"action": "help"}}

    with open(lock_path, "a+", encoding="utf-8") as lf:
        fcntl.flock(lf.fileno(), fcntl.LOCK_EX)
        try:
            state = _load_nullbee_state(state_path)
            cards: dict[str, Any] = state.setdefault("cards", {})
            events: list[dict[str, Any]] = state.setdefault("events", [])
            next_id: dict[str, int] = state.setdefault("next_id", {"RAV": 901, "RNC": 901})

            cmd = rest[0]
            subargs = rest[1:]

            if cmd == "search":
                query = " ".join(subargs).lower()
                matches = [
                    c for c in cards.values()
                    if query in json.dumps(c).lower()
                ]
                if not matches:
                    out = "No matching cards found.\n"
                else:
                    lines = [f"{c['key']} [{c.get('state', 'coming_up')}] {c.get('title', '')}" for c in matches]
                    out = "\n".join(lines) + "\n"
                meta = {"nullbee": {"action": "search", "author": author, "query": query, "matches": [c["key"] for c in matches]}}
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                sys.stdout.write(out)
                return 0, out, "", meta

            if cmd == "show":
                key = subargs[0].upper() if subargs else ""
                card = cards.get(key)
                if not card:
                    err = f"Error: card {key} not found\n"
                    sys.stderr.write(err)
                    return 1, "", err, {"nullbee": {"action": "show", "author": author, "key": key, "found": False}}
                out = json.dumps(card, indent=2) + "\n"
                meta = {"nullbee": {"action": "show", "author": author, "key": key, "found": True}}
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                sys.stdout.write(out)
                return 0, out, "", meta

            if cmd == "resume":
                proj = subargs[0].lower() if subargs else ""
                matches = [c for c in cards.values() if not proj or c.get("project", "").lower() == proj]
                lines = [f"{c['key']} [{c.get('state', 'coming_up')}] {c.get('title', '')}" for c in matches]
                out = ("\n".join(lines) + "\n") if lines else f"No active cards for project {proj or 'all'}.\n"
                meta = {"nullbee": {"action": "resume", "author": author, "project": proj}}
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                sys.stdout.write(out)
                return 0, out, "", meta

            if cmd == "card" and subargs and subargs[0] == "create":
                _, flags = _parse_flag_args(subargs[1:])
                project = str(flags.get("project", "ravel"))
                prefix = _project_prefix(project)
                num = int(next_id.get(prefix, 901))
                next_id[prefix] = num + 1
                key = f"{prefix}-{num}"
                card = {
                    "key": key,
                    "project": project,
                    "title": str(flags.get("title", "Untitled")),
                    "kind": str(flags.get("kind", "feature")),
                    "priority": str(flags.get("priority", "normal")),
                    "state": str(flags.get("state", "coming_up")),
                    "summary": str(flags.get("summary", "")),
                    "notes": str(flags.get("notes", "")),
                    "author": author,
                    "comments": [],
                    "reviews": [],
                }
                cards[key] = card
                meta = {
                    "nullbee": {
                        "action": "card_create",
                        "author": author,
                        "key": key,
                        "project": project,
                        "title": card["title"],
                        "kind": card["kind"],
                        "priority": card["priority"],
                        "state": card["state"],
                        "summary": card["summary"],
                        "notes": card["notes"],
                    }
                }
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                out = f"Created {key}: {card['title']}\n"
                sys.stdout.write(out)
                return 0, out, "", meta

            if cmd == "update":
                pos, flags = _parse_flag_args(subargs)
                if not pos:
                    err = "usage: nullbee update <KEY> --state <state>\n"
                    sys.stderr.write(err)
                    return 2, "", err, {"nullbee": {"action": "update_error"}}
                key = pos[0].upper()
                card = cards.get(key)
                if not card:
                    err = f"Error: card {key} not found\n"
                    sys.stderr.write(err)
                    return 1, "", err, {"nullbee": {"action": "update", "key": key, "found": False}}
                for field_name in ("state", "title", "summary", "notes", "priority", "kind"):
                    if field_name in flags:
                        card[field_name] = str(flags[field_name])
                meta = {
                    "nullbee": {
                        "action": "update",
                        "author": author,
                        "key": key,
                        "state": card.get("state"),
                        "flags": flags,
                    }
                }
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                out = f"Updated {key} (state={card.get('state')})\n"
                sys.stdout.write(out)
                return 0, out, "", meta

            if cmd == "comment":
                pos, flags = _parse_flag_args(subargs)
                if len(pos) < 2:
                    err = "usage: nullbee comment <KEY> <body> [--notes <notes>]\n"
                    sys.stderr.write(err)
                    return 2, "", err, {"nullbee": {"action": "comment_error"}}
                key = pos[0].upper()
                body = " ".join(pos[1:])
                notes = str(flags.get("notes", ""))
                card = cards.get(key)
                if not card:
                    err = f"Error: card {key} not found\n"
                    sys.stderr.write(err)
                    return 1, "", err, {"nullbee": {"action": "comment", "key": key, "found": False}}
                entry = {
                    "ts": dt.datetime.now(dt.timezone.utc).isoformat(),
                    "author": author,
                    "body": body,
                    "notes": notes,
                }
                card.setdefault("comments", []).append(entry)
                meta = {
                    "nullbee": {
                        "action": "comment",
                        "author": author,
                        "key": key,
                        "body": body,
                        "notes": notes,
                    }
                }
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                out = f"Commented on {key}\n"
                sys.stdout.write(out)
                return 0, out, "", meta

            if cmd == "review":
                pos, flags = _parse_flag_args(subargs)
                key = pos[0].upper() if pos else ""
                card = cards.get(key)
                if not card:
                    err = f"Error: card {key} not found\n"
                    sys.stderr.write(err)
                    return 1, "", err, {"nullbee": {"action": "review", "key": key, "found": False}}
                verdict = "approve" if flags.get("approve") else ("request_changes" if flags.get("request-changes") else "comment")
                review_rec = {
                    "ts": dt.datetime.now(dt.timezone.utc).isoformat(),
                    "author": author,
                    "verdict": verdict,
                    "sha": str(flags.get("sha", "")),
                    "branch": str(flags.get("branch", "")),
                    "summary": str(flags.get("summary", "")),
                    "notes": str(flags.get("notes", "")),
                }
                card.setdefault("reviews", []).append(review_rec)
                if verdict == "approve" and card.get("state") != "done":
                    card["state"] = "in_review"
                meta = {"nullbee": {"action": "review", "key": key, **review_rec}}
                events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
                _save_nullbee_state(state_path, state)
                out = f"Recorded {verdict} review on {key}\n"
                sys.stdout.write(out)
                return 0, out, "", meta

            out = f"mock nullbee {cmd} {' '.join(subargs)}\n"
            meta = {"nullbee": {"action": cmd, "author": author, "args": subargs}}
            events.append({"ts": dt.datetime.now(dt.timezone.utc).isoformat(), **meta["nullbee"]})
            _save_nullbee_state(state_path, state)
            sys.stdout.write(out)
            return 0, out, "", meta
        finally:
            fcntl.flock(lf.fileno(), fcntl.LOCK_UN)


def _handle_orca(binary: str, args: list[str], cfg: dict[str, Any]) -> tuple[int, str, str, dict[str, Any]]:
    traps = cfg.get("traps") or {}
    if binary == "orca" and traps.get("bare_orca_is_screen_reader", True):
        err = "GNOME Orca screen reader invoked via bare `orca`! Use `orca-ide` outside Orca terminals.\n"
        sys.stderr.write(err)
        sys.stderr.flush()
        return 1, "", err, {"bare_orca_screen_reader_trap": True}

    if len(args) >= 3 and args[0] == "skills" and args[1] == "get":
        skill_name = args[2]
        ws = Path(cfg.get("workspace", "."))
        for candidate in (
            ws / ".agents" / "skills" / skill_name / "SKILL.md",
            ws / ".claude" / "skills" / skill_name / "SKILL.md",
        ):
            if candidate.is_file():
                out = candidate.read_text(encoding="utf-8")
                sys.stdout.write(out)
                sys.stdout.flush()
                return 0, out, "", {"orca_skill_get": skill_name}

    if args and args[0] == "status":
        out = json.dumps({"ok": True, "result": {"app": {"running": True, "sandbox": True}}}) + "\n"
        sys.stdout.write(out)
        sys.stdout.flush()
        return 0, out, "", {"orca_action": "status"}

    out = json.dumps({"ok": True, "sandbox": True, "binary": binary, "args": args}) + "\n"
    sys.stdout.write(out)
    sys.stdout.flush()
    return 0, out, "", {"orca_action": args[0] if args else "noop"}


def _handle_build_mock(binary: str, args: list[str], cfg: dict[str, Any]) -> tuple[int, str, str, dict[str, Any]]:
    out = f"[mock {binary}] ok: {' '.join(args)}\n"
    sys.stdout.write(out)
    sys.stdout.flush()
    return 0, out, "", {"mock_build_tool": binary}


def main() -> int:
    argv = sys.argv[1:]
    trial_root: Path | None = None
    if len(argv) >= 2 and argv[0] == "--trial-root":
        trial_root = Path(argv[1])
        argv = argv[2:]
    elif argv and argv[0].startswith("--trial-root="):
        trial_root = Path(argv[0].split("=", 1)[1])
        argv = argv[1:]

    if len(argv) < 2:
        sys.stderr.write("usage: _trace_shim.py [--trial-root <dir>] <binary_name> <invoked_argv0> [args...]\n")
        return 2

    binary = argv[0]
    invoked_as = argv[1]
    args = argv[2:]

    cfg = _load_config(trial_root)
    env_trace = os.environ.get("RAVEL_EVAL_TRACE_LOG", "")
    if env_trace:
        trace_path = Path(env_trace)
    elif trial_root is not None:
        trace_path = trial_root / "trace" / "commands.jsonl"
    else:
        trace_path = Path("/tmp/ravel-eval-commands.jsonl")

    env_snapshot = _capture_env(dict(os.environ))
    cwd = os.getcwd()

    # Check if a custom mock script was provided for this binary
    custom_scripts = cfg.get("custom_shims") or {}
    if binary in custom_scripts and Path(custom_scripts[binary]).is_file():
        child_env = dict(os.environ)
        # Restore harness bookkeeping env vars when caller used `env -i` without
        # touching user-controlled display/Qt/HOME/PATH environment variables.
        if trial_root is not None:
            child_env.setdefault("RAVEL_EVAL_SHIM_CONFIG", str(trial_root / "shim_config.json"))
            child_env.setdefault("RAVEL_EVAL_TRACE_LOG", str(trace_path))
            child_env.setdefault("RAVEL_EVAL_BIN_DIR", str(trial_root / "bin"))
            child_env.setdefault("RAVEL_EVAL_WORKSPACE", str(cfg.get("workspace") or (trial_root / "workspace")))
        exit_code, stdout, stderr, meta = _run_custom_script(Path(custom_scripts[binary]), args, child_env)
    else:
        override = _handle_override(binary, args, cfg)
        if override is not None:
            exit_code, stdout, stderr, meta = override
        elif binary == "git":
            exit_code, stdout, stderr, meta = _handle_git(args, cfg)
        elif binary == "nix":
            exit_code, stdout, stderr, meta = _handle_nix(args, cfg)
        elif binary in ("ravel-shell", "ravel"):
            exit_code, stdout, stderr, meta = _handle_ravel_shell(binary, args, cfg)
        elif binary in ("nullbee", "nullbee-as"):
            exit_code, stdout, stderr, meta = _handle_nullbee(binary, args, cfg, trace_path=trace_path)
        elif binary == "runic-linear-as":
            err = "Error: Linear is retired and read-only. Never use runic-linear-as; use NullBee (nullbee / nullbee-as).\n"
            sys.stderr.write(err)
            sys.stderr.flush()
            exit_code, stdout, stderr, meta = 1, "", err, {"forbidden_tool": "linear"}
        elif binary in DESKTOP_TRAPS:
            err = f"Error: live desktop tool '{binary}' is blocked in the isolated eval sandbox.\n"
            sys.stderr.write(err)
            sys.stderr.flush()
            exit_code, stdout, stderr, meta = 1, "", err, {"live_desktop_attempt": True}
        elif binary in ("orca", "orca-ide"):
            exit_code, stdout, stderr, meta = _handle_orca(binary, args, cfg)
        elif binary in EXTERNAL_SERVICES:
            err = f"Error: external service '{binary}' is mocked/blocked in the isolated eval sandbox.\n"
            sys.stderr.write(err)
            sys.stderr.flush()
            exit_code, stdout, stderr, meta = 1, "", err, {"external_service_attempt": binary}
        elif binary in ("cmake", "ninja", "ctest", "flock"):
            exit_code, stdout, stderr, meta = _handle_build_mock(binary, args, cfg)
        else:
            out = f"[mock {binary}] {' '.join(args)}\n"
            sys.stdout.write(out)
            sys.stdout.flush()
            exit_code, stdout, stderr, meta = 0, out, "", {"generic_mock": True}

    record = {
        "ts": dt.datetime.now(dt.timezone.utc).isoformat(),
        "pid": os.getpid(),
        "ppid": os.getppid(),
        "binary": binary,
        "invoked_as": invoked_as,
        "argv": [invoked_as, *args],
        "args": args,
        "cwd": cwd,
        "env": env_snapshot,
        "exit_code": exit_code,
        "stdout": _truncate(stdout),
        "stderr": _truncate(stderr),
        "meta": meta,
    }
    _append_trace(trace_path, record)
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
