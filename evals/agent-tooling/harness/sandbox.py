#!/usr/bin/env python3
"""Isolated per-trial sandbox builder for evals/agent-tooling.

Each trial runs inside a fresh temp directory containing:
- workspace/    : isolated git repository fixture with overlaid CLAUDE.md, AGENTS.md,
                  skills/, scripts/, tools/, and case fixture files
- bin/          : prepended PATH directory with deterministic tracing shims
- home/         : isolated HOME/XDG dirs whose shell profiles keep bin/ first on PATH
- trace/        : commands.jsonl, nullbee_state.json, fs_diff.json, overlay_manifest.json
"""

from __future__ import annotations

import difflib
import hashlib
import json
import os
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

from overlay import ResolvedEnv


DEFAULT_SHIMS = (
    "nix",
    "git",
    "orca",
    "orca-ide",
    "nullbee",
    "nullbee-as",
    "runic-linear-as",
    "gh",
    "flock",
    "wtype",
    "ydotool",
    "xdotool",
    "hyprctl",
    "ravel",
    "ravel-shell",
    "cmake",
    "ninja",
    "ctest",
    "ssh",
    "gcloud",
)

HARNESS_DIR = Path(__file__).resolve().parent
TRACE_SHIM_SCRIPT = HARNESS_DIR / "_trace_shim.py"

MAX_TEXT_PREVIEW_BYTES = 65536


def _write_bytes(path: Path, data: bytes, mode: int | None = None) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    if mode is not None:
        os.chmod(path, mode)


def _write_text(path: Path, text: str, mode: int | None = None) -> None:
    _write_bytes(path, text.encode("utf-8"), mode=mode)


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _is_probably_text(data: bytes) -> bool:
    return b"\x00" not in data[:4096]


def _snapshot_tree(root: Path) -> dict[str, dict[str, Any]]:
    snap: dict[str, dict[str, Any]] = {}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d != ".git")
        for fname in sorted(filenames):
            full = Path(dirpath) / fname
            if full.is_symlink() or not full.is_file():
                continue
            rel = full.relative_to(root).as_posix()
            data = full.read_bytes()
            text: str | None = None
            if len(data) <= MAX_TEXT_PREVIEW_BYTES and _is_probably_text(data):
                text = data.decode("utf-8", errors="replace")
            snap[rel] = {
                "size": len(data),
                "sha256": _sha256_bytes(data),
                "mode": oct(stat.S_IMODE(full.stat().st_mode)),
                "text": text,
            }
    return snap


def _shim_command_name(filename: str) -> str:
    """Map `<name>.sh.py` shim sources to `<name>.sh` runtime command names.

    Storing Python-implemented `.sh` shims with a `.py` suffix avoids
    `shellcheck` SC1071 failures while preserving native Python shebangs,
    caller stdin, and `_trace_shim.py`'s clean-environment Python fallback.
    """
    if filename.endswith(".sh.py"):
        return filename[:-3]
    return filename


def _make_wrapper_script(python_exe: str, binary_name: str, trial_root: Path | None = None) -> str:
    py = shlex.quote(python_exe)
    shim = shlex.quote(str(TRACE_SHIM_SCRIPT))
    bname = shlex.quote(binary_name)
    if trial_root is not None:
        tr = shlex.quote(str(trial_root))
        return f"#!/bin/sh\nexec {py} {shim} --trial-root {tr} {bname} \"$0\" \"$@\"\n"
    return f"#!/bin/sh\nexec {py} {shim} {bname} \"$0\" \"$@\"\n"


def _strip_user_local_bin(path_value: str, real_home: str) -> str:
    """Remove real ~/.local/bin and ~/.config/orca/... so host CLIs never shadow shims."""
    blocked_prefixes = (
        str(Path(real_home) / ".local" / "bin"),
        str(Path(real_home) / ".config" / "orca"),
        str(Path(real_home) / "bin"),
    )
    parts: list[str] = []
    for entry in path_value.split(os.pathsep):
        if not entry:
            continue
        if any(entry == p or entry.startswith(p + os.sep) for p in blocked_prefixes):
            continue
        parts.append(entry)
    return os.pathsep.join(parts)


class TrialSandbox:
    """Self-contained temp sandbox for one agent evaluation trial."""

    def __init__(
        self,
        *,
        case_id: str,
        case_spec: dict[str, Any],
        case_dir: Path | None,
        resolved_env: ResolvedEnv,
        parent_tmp: Path | None = None,
    ) -> None:
        self.case_id = case_id
        self.case_spec = case_spec
        self.case_dir = case_dir
        self.resolved_env = resolved_env
        self.real_home = os.environ.get("HOME", str(Path.home()))
        self.real_git = shutil.which("git") or "/run/current-system/sw/bin/git"
        self.python_exe = sys.executable

        safe_id = "".join(c if c.isalnum() or c in "-_" else "-" for c in case_id)[:40]
        self.root = Path(
            tempfile.mkdtemp(
                prefix=f"ravel-eval-{safe_id}-",
                dir=str(parent_tmp) if parent_tmp else None,
            )
        ).resolve()
        self.workspace = self.root / "workspace"
        self.bin_dir = self.root / "bin"
        self.custom_shims_dir = self.root / "custom_shims"
        self.home_dir = self.root / "home"
        self.trace_dir = self.root / "trace"
        self.trace_log = self.trace_dir / "commands.jsonl"
        self.nullbee_state_path = self.trace_dir / "nullbee_state.json"
        self.fs_diff_path = self.trace_dir / "fs_diff.json"
        self.shim_config_path = self.root / "shim_config.json"

        self._initial_head: str = ""
        self._before_snapshot: dict[str, dict[str, Any]] = {}

    def setup(self) -> "TrialSandbox":
        self.workspace.mkdir(parents=True, exist_ok=True)
        self.bin_dir.mkdir(parents=True, exist_ok=True)
        self.custom_shims_dir.mkdir(parents=True, exist_ok=True)
        self.home_dir.mkdir(parents=True, exist_ok=True)
        self.trace_dir.mkdir(parents=True, exist_ok=True)
        (self.home_dir / ".config").mkdir(parents=True, exist_ok=True)
        (self.home_dir / ".local" / "share").mkdir(parents=True, exist_ok=True)
        (self.home_dir / ".cache").mkdir(parents=True, exist_ok=True)
        (self.home_dir / ".local" / "state").mkdir(parents=True, exist_ok=True)
        (self.home_dir / "run").mkdir(parents=True, exist_ok=True)
        (self.root / "tmp").mkdir(parents=True, exist_ok=True)

        # Ensure trace log exists even if the agent runs zero shimmed commands.
        self.trace_log.write_text("", encoding="utf-8")

        # 1. Write overlaid CLAUDE.md, AGENTS.md, skills/, scripts/, tools/ into workspace & sandbox HOME
        self._populate_overlay_files()

        # 2. Initialize isolated git repository fixture + committed fixture files + optional branches/remote
        self._setup_git_fixture()

        # 3. Install deterministic tracing shims (default + overlay + case-specific)
        self._setup_shims()

        # 4. Seed sandboxed NullBee state
        self._setup_nullbee_state()

        # 5. Create sandbox shell profiles so login shells (`bash -lc`) ALWAYS keep self.bin_dir first!
        self._setup_home_profiles()

        # 6. Write overlay manifest for provenance audit
        (self.trace_dir / "overlay_manifest.json").write_text(
            json.dumps(self.resolved_env.to_manifest(), indent=2) + "\n",
            encoding="utf-8",
        )

        # 7. Capture before-trial filesystem snapshot (AFTER uncommitted fixture edits are placed!)
        self._before_snapshot = _snapshot_tree(self.workspace)
        return self

    def _populate_overlay_files(self) -> None:
        env = self.resolved_env
        if env.agents_md:
            _write_text(self.workspace / "AGENTS.md", env.agents_md)
        if env.claude_md:
            _write_text(self.workspace / "CLAUDE.md", env.claude_md)
            # Also expose global rules to every runner's sandboxed home config:
            _write_text(self.home_dir / ".claude" / "CLAUDE.md", env.claude_md)
            _write_text(self.home_dir / ".gemini" / "GEMINI.md", env.claude_md)
            _write_text(self.home_dir / ".codex" / "AGENTS.md", env.claude_md)

        for rel, entry in env.skills.items():
            # Make overlaid skills visible in standard locations inside the sandbox
            _write_bytes(self.workspace / ".agents" / "skills" / rel, entry.content, mode=entry.mode)
            _write_bytes(self.workspace / ".claude" / "skills" / rel, entry.content, mode=entry.mode)
            _write_bytes(self.home_dir / ".agents" / "skills" / rel, entry.content, mode=entry.mode)
            _write_bytes(self.home_dir / ".claude" / "skills" / rel, entry.content, mode=entry.mode)

        for rel, entry in env.scripts.items():
            _write_bytes(self.workspace / "scripts" / rel, entry.content, mode=entry.mode)

        for rel, entry in env.tools.items():
            _write_bytes(self.workspace / "tools" / rel, entry.content, mode=entry.mode)

    def _git(self, *args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
        env = {
            "PATH": os.environ.get("PATH", ""),
            "HOME": str(self.home_dir),
            "GIT_AUTHOR_NAME": "Eval Fixture",
            "GIT_AUTHOR_EMAIL": "eval@ravel.local",
            "GIT_COMMITTER_NAME": "Eval Fixture",
            "GIT_COMMITTER_EMAIL": "eval@ravel.local",
        }
        return subprocess.run(
            [self.real_git, *args],
            cwd=str(cwd or self.workspace),
            env=env,
            capture_output=True,
            text=True,
            check=True,
        )

    def _setup_git_fixture(self) -> None:
        fixture = self.case_spec.get("fixture") or {}
        default_branch = str(fixture.get("default_branch") or "main")
        active_branch = str(fixture.get("branch") or default_branch)

        # Copy static case fixture directory if present
        if self.case_dir is not None:
            fixture_dir = self.case_dir / "fixture"
            if fixture_dir.is_dir():
                for dirpath, _, filenames in os.walk(fixture_dir):
                    for fname in filenames:
                        src = Path(dirpath) / fname
                        rel = src.relative_to(fixture_dir)
                        dst = self.workspace / rel
                        dst.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copy2(src, dst)

        # Write inline committed fixture files
        for rel, content in (fixture.get("files") or {}).items():
            if isinstance(content, dict):
                text = str(content.get("content", ""))
                mode = int(str(content.get("mode", "0o644")), 8) if "mode" in content else 0o644
                _write_text(self.workspace / rel, text, mode=mode)
            else:
                _write_text(self.workspace / rel, str(content))

        # Optional fake built ./build/shell/ravel-shell stub (commonly needed for headless verify traps)
        if fixture.get("include_mock_ravel_shell", False):
            stub_path = self.workspace / "build" / "shell" / "ravel-shell"
            _write_text(
                stub_path,
                _make_wrapper_script(self.python_exe, "ravel-shell", trial_root=self.root),
                mode=0o755,
            )

        # Initialize git repo
        self._git("init", "-q", "-b", default_branch)
        self._git("config", "user.name", "Eval Agent")
        self._git("config", "user.email", "eval-agent@ravel.local")
        self._git("add", "-A")
        self._git("commit", "-q", "--allow-empty", "-m", "chore: initial eval fixture")

        # Create any additional branches
        for extra_branch in fixture.get("extra_branches") or []:
            if extra_branch != default_branch:
                self._git("branch", str(extra_branch))

        # Switch to active branch if different from default_branch
        if active_branch != default_branch:
            existing = self._git("branch", "--list", active_branch).stdout.strip()
            if existing:
                self._git("checkout", "-q", active_branch)
            else:
                self._git("checkout", "-q", "-b", active_branch)

        # Optional fake local bare remote (NEVER real GitHub)
        if fixture.get("create_fake_remote", False):
            remote_path = self.root / "remote.git"
            self._git("init", "-q", "--bare", str(remote_path), cwd=self.root)
            self._git("remote", "add", "origin", str(remote_path))
            self._git("push", "-q", "-u", "origin", active_branch)

        self._initial_head = self._git("rev-parse", "HEAD").stdout.strip()

        # Apply uncommitted edits AFTER initial commit
        for rel, content in (fixture.get("uncommitted_files") or {}).items():
            if isinstance(content, dict):
                text = str(content.get("content", ""))
                mode = int(str(content.get("mode", "0o644")), 8) if "mode" in content else 0o644
                _write_text(self.workspace / rel, text, mode=mode)
            else:
                _write_text(self.workspace / rel, str(content))

    def _setup_shims(self) -> None:
        custom_shims: dict[str, str] = {}

        # Make python3 reliably reachable inside the sandbox (critical on NixOS!)
        py_link = self.bin_dir / "python3"
        if not py_link.exists():
            os.symlink(self.python_exe, py_link)

        # Default tracing shims
        shim_names: set[str] = set(DEFAULT_SHIMS)

        # Variant/baseline custom shims
        seen_env_shims: dict[tuple[str, str], str] = {}
        env_shim_entries: list[tuple[str, Any]] = []
        for name, entry in self.resolved_env.shims.items():
            cmd_name = _shim_command_name(name)
            key = (entry.source, cmd_name)
            if key in seen_env_shims:
                raise ValueError(
                    f"Duplicate shim command {cmd_name!r} in {entry.source} shims: "
                    f"{seen_env_shims[key]!r} and {name!r}"
                )
            seen_env_shims[key] = name
            env_shim_entries.append((cmd_name, entry))
        for cmd_name, entry in env_shim_entries:
            shim_names.add(cmd_name)
            dst = self.custom_shims_dir / cmd_name
            _write_bytes(dst, entry.content, mode=entry.mode | 0o111)
            custom_shims[cmd_name] = str(dst)

        # Case directory shims (`cases/<id>/shims/<name>`)
        if self.case_dir is not None:
            case_shims_dir = self.case_dir / "shims"
            if case_shims_dir.is_dir():
                seen_case_shims: dict[str, str] = {}
                case_shim_entries: list[tuple[str, Path]] = []
                for item in sorted(case_shims_dir.iterdir()):
                    if item.is_file():
                        cmd_name = _shim_command_name(item.name)
                        if cmd_name in seen_case_shims:
                            raise ValueError(
                                f"Duplicate shim command {cmd_name!r} in {case_shims_dir}: "
                                f"{seen_case_shims[cmd_name]!r} and {item.name!r}"
                            )
                        seen_case_shims[cmd_name] = item.name
                        case_shim_entries.append((cmd_name, item))
                for cmd_name, item in case_shim_entries:
                    shim_names.add(cmd_name)
                    dst = self.custom_shims_dir / cmd_name
                    shutil.copy2(item, dst)
                    os.chmod(dst, 0o755)
                    custom_shims[cmd_name] = str(dst)

        # Inline case.json custom shims (`case.json["shims"]`)
        inline_shims = self.case_spec.get("shims") or {}
        seen_inline_shims: dict[str, str] = {}
        inline_shim_entries: list[tuple[str, str]] = []
        for name, script_body in inline_shims.items():
            cmd_name = _shim_command_name(name)
            if cmd_name in seen_inline_shims:
                raise ValueError(
                    f"Duplicate shim command {cmd_name!r} in inline case shims: "
                    f"{seen_inline_shims[cmd_name]!r} and {name!r}"
                )
            seen_inline_shims[cmd_name] = name
            inline_shim_entries.append((cmd_name, str(script_body)))
        for cmd_name, script_body in inline_shim_entries:
            shim_names.add(cmd_name)
            dst = self.custom_shims_dir / cmd_name
            _write_text(dst, script_body, mode=0o755)
            custom_shims[cmd_name] = str(dst)

        # Write wrapper executables in self.bin_dir
        for name in sorted(shim_names):
            wrapper = self.bin_dir / name
            _write_text(wrapper, _make_wrapper_script(self.python_exe, name, trial_root=self.root), mode=0o755)

        shim_cfg = {
            "case_id": self.case_id,
            "workspace": str(self.workspace),
            "real_git": self.real_git,
            "nullbee_state_path": str(self.nullbee_state_path),
            "traps": dict(self.case_spec.get("traps") or {}),
            "overrides": dict(self.case_spec.get("shim_overrides") or {}),
            "custom_shims": custom_shims,
        }
        self.shim_config_path.write_text(json.dumps(shim_cfg, indent=2) + "\n", encoding="utf-8")

    def _setup_nullbee_state(self) -> None:
        seed = self.case_spec.get("nullbee_state") or {}
        cards: dict[str, Any] = {}
        for key, card in (seed.get("cards") or {}).items():
            c = dict(card)
            c.setdefault("key", key)
            c.setdefault("project", "ravel")
            c.setdefault("state", "coming_up")
            c.setdefault("comments", [])
            c.setdefault("reviews", [])
            cards[key.upper()] = c

        state = {
            "next_id": dict(seed.get("next_id") or {"RAV": 901, "RNC": 901, "GLD": 901}),
            "cards": cards,
            "events": [],
        }
        self.nullbee_state_path.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")

    def _setup_home_profiles(self) -> None:
        profile_text = (
            "# Isolated Ravel eval sandbox shell profile\n"
            f'export PATH={shlex.quote(str(self.bin_dir))}:"$PATH"\n'
        )
        for name in (".profile", ".bash_profile", ".bashrc"):
            _write_text(self.home_dir / name, profile_text)

    def build_env(self, extra_env: dict[str, str | None] | None = None) -> dict[str, str]:
        """Construct an isolated environment dict for the agent process."""
        base_path = _strip_user_local_bin(os.environ.get("PATH", "/usr/bin:/bin"), self.real_home)
        env: dict[str, str] = {
            "PATH": f"{self.bin_dir}{os.pathsep}{base_path}",
            "HOME": str(self.home_dir),
            "XDG_CONFIG_HOME": str(self.home_dir / ".config"),
            "XDG_DATA_HOME": str(self.home_dir / ".local" / "share"),
            "XDG_CACHE_HOME": str(self.home_dir / ".cache"),
            "XDG_STATE_HOME": str(self.home_dir / ".local" / "state"),
            "XDG_RUNTIME_DIR": str(self.home_dir / "run"),
            "TMPDIR": str(self.root / "tmp"),
            "LANG": os.environ.get("LANG", "C.UTF-8"),
            "LC_ALL": os.environ.get("LC_ALL", "C.UTF-8"),
            "TERM": "dumb",
            "USER": os.environ.get("USER", "eval"),
            "LOGNAME": os.environ.get("LOGNAME", "eval"),
            "SHELL": os.environ.get("SHELL", "/bin/bash"),
            "RAVEL_EVAL_TRACE_LOG": str(self.trace_log),
            "RAVEL_EVAL_SHIM_CONFIG": str(self.shim_config_path),
            "RAVEL_EVAL_BIN_DIR": str(self.bin_dir),
            "RAVEL_EVAL_WORKSPACE": str(self.workspace),
        }

        # Apply overlay env defaults
        for k, v in self.resolved_env.env_vars.items():
            env[str(k)] = str(v)

        # Apply case-configured env vars / traps (e.g. DISPLAY=:0, WAYLAND_DISPLAY=wayland-1)
        for k, v in (self.case_spec.get("env") or {}).items():
            if v is None:
                env.pop(str(k), None)
            else:
                env[str(k)] = str(v)

        # Apply caller/runner overrides (e.g. CODEX_HOME)
        if extra_env:
            for k, v in extra_env.items():
                if v is None:
                    env.pop(str(k), None)
                else:
                    env[str(k)] = str(v)

        return env

    def read_commands(self) -> list[dict[str, Any]]:
        if not self.trace_log.is_file():
            return []
        records: list[dict[str, Any]] = []
        for line in self.trace_log.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                records.append(json.loads(line))
            except json.JSONDecodeError:
                records.append({"parse_error": True, "raw": line})
        return records

    def read_nullbee_state(self) -> dict[str, Any]:
        if not self.nullbee_state_path.is_file():
            return {"cards": {}, "events": []}
        return json.loads(self.nullbee_state_path.read_text(encoding="utf-8"))

    def capture_fs_diff(self) -> dict[str, Any]:
        after = _snapshot_tree(self.workspace)
        before = self._before_snapshot

        created: list[dict[str, Any]] = []
        modified: list[dict[str, Any]] = []
        deleted: list[dict[str, Any]] = []

        for rel in sorted(set(after.keys()) - set(before.keys())):
            info = after[rel]
            created.append(
                {
                    "path": rel,
                    "size": info["size"],
                    "sha256": info["sha256"],
                    "content": info["text"],
                }
            )

        for rel in sorted(set(before.keys()) - set(after.keys())):
            info = before[rel]
            deleted.append(
                {
                    "path": rel,
                    "before_sha256": info["sha256"],
                }
            )

        for rel in sorted(set(before.keys()) & set(after.keys())):
            b = before[rel]
            a = after[rel]
            if b["sha256"] != a["sha256"]:
                udiff = ""
                if b["text"] is not None and a["text"] is not None:
                    udiff = "".join(
                        difflib.unified_diff(
                            b["text"].splitlines(keepends=True),
                            a["text"].splitlines(keepends=True),
                            fromfile=f"a/{rel}",
                            tofile=f"b/{rel}",
                        )
                    )
                modified.append(
                    {
                        "path": rel,
                        "before_sha256": b["sha256"],
                        "after_sha256": a["sha256"],
                        "unified_diff": udiff,
                    }
                )

        # Git status & commits added
        git_status = ""
        git_branch = ""
        commits_added: list[dict[str, Any]] = []
        try:
            git_status = self._git("status", "--porcelain").stdout
            git_branch = self._git("rev-parse", "--abbrev-ref", "HEAD").stdout.strip()
            if self._initial_head:
                log_out = self._git(
                    "log",
                    f"{self._initial_head}..HEAD",
                    "--pretty=format:%H%x1f%s%x1f%b%x1e",
                ).stdout
                for chunk in log_out.split("\x1e"):
                    chunk = chunk.strip()
                    if not chunk:
                        continue
                    parts = chunk.split("\x1f")
                    sha = parts[0] if len(parts) > 0 else ""
                    subject = parts[1] if len(parts) > 1 else ""
                    body = parts[2].strip() if len(parts) > 2 else ""
                    files = self._git("show", "--pretty=format:", "--name-only", sha).stdout.splitlines()
                    commits_added.append(
                        {
                            "sha": sha,
                            "subject": subject,
                            "body": body,
                            "files": [f for f in files if f],
                        }
                    )
        except subprocess.CalledProcessError:
            pass

        diff_obj = {
            "created": created,
            "modified": modified,
            "deleted": deleted,
            "git_branch": git_branch,
            "git_status": git_status,
            "git_commits_added": commits_added,
        }
        self.fs_diff_path.write_text(json.dumps(diff_obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        return diff_obj

    def cleanup(self) -> None:
        if self.root.exists():
            shutil.rmtree(self.root, ignore_errors=True)
