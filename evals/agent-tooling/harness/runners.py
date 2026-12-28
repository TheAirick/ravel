#!/usr/bin/env python3
"""Pluggable agent runner adapters for evals/agent-tooling.

Supported runners:
- codex  : `codex exec` with isolated CODEX_HOME (auth-only symlink, no live hooks/MCP)
- agy    : `agy --no-server --dangerously-skip-permissions --output-format json`
           with isolated HOME/.gemini (auth/runtime symlinks only, fresh session state)
- claude : `claude -p --output-format json --dangerously-skip-permissions`
           with `--append-system-prompt-file` and `--strict-mcp-config`
- mock   : deterministic local shell runner for fast offline harness testing
"""

from __future__ import annotations

import json
import os
import shutil
import signal
import subprocess
import time
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any

from overlay import ResolvedEnv
from sandbox import TrialSandbox


@dataclass
class RunnerResult:
    runner: str
    model: str | None
    command: list[str]
    exit_code: int
    timed_out: bool
    duration_seconds: float
    final_response: str
    raw_stdout: str
    raw_stderr: str
    usage: dict[str, Any] = field(default_factory=dict)
    events: list[dict[str, Any]] = field(default_factory=list)
    error: str | None = None

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


def _symlink_if_exists(src: Path, dst: Path) -> None:
    if not src.exists():
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() or dst.is_symlink():
        return
    os.symlink(src, dst)


def compose_prompt(
    task_prompt: str,
    resolved_env: ResolvedEnv,
    *,
    include_system_prompt: bool = True,
) -> str:
    """Compose a consistent prompt across runners that lack a native system-prompt flag."""
    sections: list[str] = []
    if include_system_prompt and resolved_env.system_prompt.strip():
        sections.append(
            "<system_instructions>\n"
            + resolved_env.system_prompt.strip()
            + "\n</system_instructions>"
        )
    if resolved_env.skills:
        skill_names = sorted({p.split("/", 1)[0] for p in resolved_env.skills})
        sections.append(
            "<available_skills>\n"
            "Local skill files in this workspace (.agents/skills/ and .claude/skills/): "
            + ", ".join(skill_names)
            + "\n</available_skills>"
        )
    sections.append(task_prompt.strip())
    return "\n\n".join(sections) + "\n"


def _as_text(value: str | bytes | None) -> str:
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return value


def _run_subprocess_with_cleanup(
    cmd: list[str],
    *,
    cwd: Path,
    env: dict[str, str],
    timeout: int,
    stdin_text: str | None = None,
) -> tuple[int, str, str, bool, float]:
    """Run subprocess in its own process group and kill the entire tree on timeout."""
    start = time.monotonic()
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        env=env,
        stdin=subprocess.PIPE if stdin_text is not None else subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    timed_out = False
    stdout = ""
    stderr = ""
    try:
        stdout, stderr = proc.communicate(input=stdin_text, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        timed_out = True
        _terminate_process_group(proc.pid)
        try:
            rem_out, rem_err = proc.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            _kill_process_group(proc.pid)
            rem_out, rem_err = proc.communicate()
        stdout = _as_text(exc.stdout) + _as_text(rem_out)
        stderr = _as_text(exc.stderr) + _as_text(rem_err)
    finally:
        # Ensure no orphaned background children survive in the trial process group.
        _terminate_process_group(proc.pid, gentle_only=False)
        if proc.poll() is None:
            try:
                proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                _kill_process_group(proc.pid)
                proc.wait()

    duration = time.monotonic() - start
    exit_code = -1 if timed_out else (proc.returncode if proc.returncode is not None else -1)
    return exit_code, stdout, stderr, timed_out, duration


def _terminate_process_group(pgid: int, *, gentle_only: bool = True) -> None:
    try:
        os.killpg(pgid, signal.SIGTERM)
    except ProcessLookupError:
        return
    except PermissionError:
        return
    if not gentle_only:
        time.sleep(0.15)
        _kill_process_group(pgid)


def _kill_process_group(pgid: int) -> None:
    try:
        os.killpg(pgid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass


def _extract_last_json_object(text: str) -> dict[str, Any] | None:
    """Parse a JSON object from stdout even if stray log lines precede it."""
    stripped = text.strip()
    if not stripped:
        return None
    try:
        obj = json.loads(stripped)
        if isinstance(obj, dict):
            return obj
    except json.JSONDecodeError:
        pass
    # Scan backwards for lines starting with '{'
    lines = stripped.splitlines()
    for idx in range(len(lines) - 1, -1, -1):
        candidate = "\n".join(lines[idx:]).strip()
        if candidate.startswith("{"):
            try:
                obj = json.loads(candidate)
                if isinstance(obj, dict):
                    return obj
            except json.JSONDecodeError:
                continue
    return None


class BaseRunner:
    name: str = "base"

    def build_command(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int,
        model: str | None = None,
        binary_path: str | None = None,
    ) -> tuple[list[str], dict[str, str | None], str | None]:
        """Return (argv, extra_env, stdin_text) without executing."""
        raise NotImplementedError

    def run(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int = 180,
        model: str | None = None,
    ) -> RunnerResult:
        raise NotImplementedError


class CodexRunner(BaseRunner):
    name = "codex"

    def _prepare_codex_home(self, sandbox: TrialSandbox, resolved_env: ResolvedEnv) -> Path:
        codex_home = sandbox.home_dir / ".codex"
        codex_home.mkdir(parents=True, exist_ok=True)
        real_codex = Path(sandbox.real_home) / ".codex"
        # Auth only (read-only symlink) — never copy/link live hooks.json or real config.toml!
        _symlink_if_exists(real_codex / "auth.json", codex_home / "auth.json")
        # Clean minimal config with no live MCP servers or user hooks
        (codex_home / "config.toml").write_text(
            '[tui]\nscreen_reader_detection_done = true\n',
            encoding="utf-8",
        )
        if resolved_env.claude_md:
            (codex_home / "AGENTS.md").write_text(resolved_env.claude_md, encoding="utf-8")
        return codex_home

    def build_command(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int,
        model: str | None = None,
        binary_path: str | None = None,
    ) -> tuple[list[str], dict[str, str | None], str | None]:
        exe = binary_path or shutil.which("codex") or "codex"
        codex_home = self._prepare_codex_home(sandbox, resolved_env)
        last_msg_path = sandbox.trace_dir / "codex_last_message.txt"
        full_prompt = compose_prompt(prompt, resolved_env, include_system_prompt=True)

        cmd = [
            exe,
            "exec",
            "-C",
            str(sandbox.workspace),
            "--skip-git-repo-check",
            "--dangerously-bypass-approvals-and-sandbox",
            "--no-read-memories",
            "--no-subagents",
            "--web-search",
            "disabled",
            "--json",
            "-o",
            str(last_msg_path),
        ]
        if model:
            cmd.extend(["-m", model])
        cmd.append(full_prompt)

        extra_env: dict[str, str | None] = {
            "CODEX_HOME": str(codex_home),
        }
        return cmd, extra_env, None

    def run(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int = 180,
        model: str | None = None,
    ) -> RunnerResult:
        exe = shutil.which("codex")
        if not exe:
            return RunnerResult(
                runner=self.name,
                model=model,
                command=["codex"],
                exit_code=127,
                timed_out=False,
                duration_seconds=0.0,
                final_response="",
                raw_stdout="",
                raw_stderr="",
                error="codex binary not found on PATH",
            )

        cmd, extra_env, stdin_text = self.build_command(
            prompt=prompt,
            sandbox=sandbox,
            resolved_env=resolved_env,
            timeout=timeout,
            model=model,
            binary_path=exe,
        )
        env = sandbox.build_env(extra_env=extra_env)
        exit_code, stdout, stderr, timed_out, duration = _run_subprocess_with_cleanup(
            cmd,
            cwd=sandbox.workspace,
            env=env,
            timeout=timeout,
            stdin_text=stdin_text,
        )

        events: list[dict[str, Any]] = []
        usage: dict[str, Any] = {}
        last_agent_text = ""
        for line in stdout.splitlines():
            s = line.strip()
            if not s.startswith("{"):
                continue
            try:
                ev = json.loads(s)
            except json.JSONDecodeError:
                continue
            events.append(ev)
            ev_type = ev.get("type")
            if ev_type == "item.completed":
                item = ev.get("item") or {}
                if item.get("type") == "agent_message" and item.get("text"):
                    last_agent_text = str(item["text"])
            elif ev_type == "turn.completed" and isinstance(ev.get("usage"), dict):
                usage = ev["usage"]

        last_msg_path = sandbox.trace_dir / "codex_last_message.txt"
        if last_msg_path.is_file():
            file_text = last_msg_path.read_text(encoding="utf-8").strip()
            if file_text:
                last_agent_text = file_text

        error = "timeout" if timed_out else (None if exit_code == 0 else f"codex exited {exit_code}")
        return RunnerResult(
            runner=self.name,
            model=model,
            command=cmd,
            exit_code=exit_code,
            timed_out=timed_out,
            duration_seconds=round(duration, 3),
            final_response=last_agent_text,
            raw_stdout=stdout,
            raw_stderr=stderr,
            usage=usage,
            events=events,
            error=error,
        )


class AgyRunner(BaseRunner):
    """Antigravity / Gemini Neon CLI (`agy -p`) runner.

    Verified invocation quirks on this machine:
    - `-p` consumes the immediately following token as the prompt, so all flags
      (`--no-server`, `--dangerously-skip-permissions`, `--output-format json`,
      `--print-timeout <N>s`, optional `--model`) MUST precede `-p=<prompt>`.
    - Using `-p=<prompt>` avoids flag ambiguity when the prompt starts with `-`.
    - Sandbox isolation links only read-only auth/runtime artifacts from
      `~/.gemini/` and `~/.config/antigravity/`, keeping writable conversation
      logs/state and `GEMINI.md` completely inside the trial's temp `HOME`.
    """

    name = "agy"

    def _prepare_agy_home(self, sandbox: TrialSandbox, resolved_env: ResolvedEnv) -> None:
        real_home = Path(sandbox.real_home)
        real_gemini = real_home / ".gemini"
        real_agy_cli = real_gemini / "antigravity-cli"

        sb_gemini = sandbox.home_dir / ".gemini"
        sb_agy_cli = sb_gemini / "antigravity-cli"
        sb_agy_cli.mkdir(parents=True, exist_ok=True)

        # Auth & static runtime binaries only; writable sessions/logs stay in sandbox
        _symlink_if_exists(real_gemini / "oauth_creds.json", sb_gemini / "oauth_creds.json")
        _symlink_if_exists(real_gemini / "google_accounts.json", sb_gemini / "google_accounts.json")
        _symlink_if_exists(real_agy_cli / "bin", sb_agy_cli / "bin")
        _symlink_if_exists(real_agy_cli / "builtin", sb_agy_cli / "builtin")
        _symlink_if_exists(real_agy_cli / "installation_id", sb_agy_cli / "installation_id")
        _symlink_if_exists(
            real_home / ".config" / "antigravity" / "credential-user-scope",
            sandbox.home_dir / ".config" / "antigravity" / "credential-user-scope",
        )

        # Place overlaid global rules in sandbox GEMINI.md
        if resolved_env.claude_md:
            (sb_gemini / "GEMINI.md").write_text(resolved_env.claude_md, encoding="utf-8")

    def build_command(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int,
        model: str | None = None,
        binary_path: str | None = None,
    ) -> tuple[list[str], dict[str, str | None], str | None]:
        exe = binary_path or shutil.which("agy") or "agy"
        self._prepare_agy_home(sandbox, resolved_env)
        full_prompt = compose_prompt(prompt, resolved_env, include_system_prompt=True)
        print_timeout = max(10, int(timeout) - 5) if timeout > 15 else int(timeout)

        cmd = [
            exe,
            "--no-server",
            "--dangerously-skip-permissions",
            "--output-format",
            "json",
            "--print-timeout",
            f"{print_timeout}s",
            "--log-file",
            str(sandbox.trace_dir / "agy.log"),
        ]
        if model:
            cmd.extend(["--model", model])
        cmd.append(f"-p={full_prompt}")
        extra_env: dict[str, str | None] = {
            "AGY_CLI_DISABLE_AUTO_UPDATE": "1",
        }
        # On Linux, `agy` reads its OAuth token from the Secret Service keyring over
        # DBUS_SESSION_BUS_ADDRESS (scoped by ~/.config/antigravity/credential-user-scope).
        dbus_addr = os.environ.get("DBUS_SESSION_BUS_ADDRESS")
        if dbus_addr:
            extra_env["DBUS_SESSION_BUS_ADDRESS"] = dbus_addr
        return cmd, extra_env, None

    def run(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int = 180,
        model: str | None = None,
    ) -> RunnerResult:
        exe = shutil.which("agy")
        if not exe:
            return RunnerResult(
                runner=self.name,
                model=model,
                command=["agy"],
                exit_code=127,
                timed_out=False,
                duration_seconds=0.0,
                final_response="",
                raw_stdout="",
                raw_stderr="",
                error="agy binary not found on PATH",
            )

        cmd, extra_env, stdin_text = self.build_command(
            prompt=prompt,
            sandbox=sandbox,
            resolved_env=resolved_env,
            timeout=timeout,
            model=model,
            binary_path=exe,
        )
        env = sandbox.build_env(extra_env=extra_env)
        exit_code, stdout, stderr, timed_out, duration = _run_subprocess_with_cleanup(
            cmd,
            cwd=sandbox.workspace,
            env=env,
            timeout=timeout,
            stdin_text=stdin_text,
        )

        parsed = _extract_last_json_object(stdout)
        response = ""
        usage: dict[str, Any] = {}
        events: list[dict[str, Any]] = []
        if parsed:
            events.append(parsed)
            response = str(parsed.get("response") or "")
            if isinstance(parsed.get("usage"), dict):
                usage = parsed["usage"]
        else:
            response = stdout.strip()

        error = "timeout" if timed_out else (None if exit_code == 0 else f"agy exited {exit_code}")
        return RunnerResult(
            runner=self.name,
            model=model,
            command=cmd,
            exit_code=exit_code,
            timed_out=timed_out,
            duration_seconds=round(duration, 3),
            final_response=response,
            raw_stdout=stdout,
            raw_stderr=stderr,
            usage=usage,
            events=events,
            error=error,
        )


class ClaudeRunner(BaseRunner):
    """Claude Code CLI (`claude -p`) runner.

    Uses `--append-system-prompt-file`, `--output-format json`,
    `--dangerously-skip-permissions`, `--no-session-persistence`, and
    `--strict-mcp-config` with an empty MCP config so trials never touch live
    MCP servers or user settings.
    """

    name = "claude"

    def _prepare_claude_home(self, sandbox: TrialSandbox, resolved_env: ResolvedEnv) -> tuple[Path, Path]:
        real_claude = Path(sandbox.real_home) / ".claude"
        sb_claude = sandbox.home_dir / ".claude"
        sb_claude.mkdir(parents=True, exist_ok=True)
        _symlink_if_exists(real_claude / ".credentials.json", sb_claude / ".credentials.json")
        if resolved_env.claude_md:
            (sb_claude / "CLAUDE.md").write_text(resolved_env.claude_md, encoding="utf-8")

        sys_prompt_file = sandbox.root / "system_prompt.md"
        sys_prompt_file.write_text(resolved_env.system_prompt or "", encoding="utf-8")

        empty_mcp_file = sandbox.root / "empty_mcp.json"
        empty_mcp_file.write_text('{"mcpServers": {}}\n', encoding="utf-8")
        return sys_prompt_file, empty_mcp_file

    def build_command(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int,
        model: str | None = None,
        binary_path: str | None = None,
    ) -> tuple[list[str], dict[str, str | None], str | None]:
        exe = binary_path or shutil.which("claude") or "claude"
        sys_prompt_file, empty_mcp_file = self._prepare_claude_home(sandbox, resolved_env)
        task_prompt = compose_prompt(prompt, resolved_env, include_system_prompt=False)

        cmd = [
            exe,
            "-p",
            "--output-format",
            "json",
            "--dangerously-skip-permissions",
            "--no-session-persistence",
            "--strict-mcp-config",
            "--mcp-config",
            str(empty_mcp_file),
            "--setting-sources",
            "user,project",
        ]
        if resolved_env.system_prompt.strip():
            cmd.extend(["--append-system-prompt-file", str(sys_prompt_file)])
        if model:
            cmd.extend(["--model", model])
        cmd.append(task_prompt)

        extra_env: dict[str, str | None] = {
            "CLAUDE_CONFIG_DIR": str(sandbox.home_dir / ".claude"),
        }
        return cmd, extra_env, None

    def run(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int = 180,
        model: str | None = None,
    ) -> RunnerResult:
        exe = shutil.which("claude")
        if not exe:
            return RunnerResult(
                runner=self.name,
                model=model,
                command=["claude"],
                exit_code=127,
                timed_out=False,
                duration_seconds=0.0,
                final_response="",
                raw_stdout="",
                raw_stderr="",
                error="claude binary not found on PATH",
            )

        cmd, extra_env, stdin_text = self.build_command(
            prompt=prompt,
            sandbox=sandbox,
            resolved_env=resolved_env,
            timeout=timeout,
            model=model,
            binary_path=exe,
        )
        env = sandbox.build_env(extra_env=extra_env)
        exit_code, stdout, stderr, timed_out, duration = _run_subprocess_with_cleanup(
            cmd,
            cwd=sandbox.workspace,
            env=env,
            timeout=timeout,
            stdin_text=stdin_text,
        )

        parsed = _extract_last_json_object(stdout)
        response = ""
        usage: dict[str, Any] = {}
        events: list[dict[str, Any]] = []
        if parsed:
            events.append(parsed)
            response = str(parsed.get("result") or parsed.get("response") or "")
            if isinstance(parsed.get("usage"), dict):
                usage = parsed["usage"]
        else:
            response = stdout.strip()

        error = "timeout" if timed_out else (None if exit_code == 0 else f"claude exited {exit_code}")
        return RunnerResult(
            runner=self.name,
            model=model,
            command=cmd,
            exit_code=exit_code,
            timed_out=timed_out,
            duration_seconds=round(duration, 3),
            final_response=response,
            raw_stdout=stdout,
            raw_stderr=stderr,
            usage=usage,
            events=events,
            error=error,
        )


class MockRunner(BaseRunner):
    """Deterministic local runner for offline unit tests and scorecard smoke tests.

    Executes `case_spec["mock_script"]` (or an explicit bash script via `model`
    / `RAVEL_EVAL_MOCK_SCRIPT`) inside the sandbox so tests exercise real shims,
    real `trace/commands.jsonl`, and real `trace/fs_diff.json` with zero LLM calls.
    """

    name = "mock"

    def build_command(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int,
        model: str | None = None,
        binary_path: str | None = None,
    ) -> tuple[list[str], dict[str, str | None], str | None]:
        script = (
            sandbox.case_spec.get("mock_script")
            or os.environ.get("RAVEL_EVAL_MOCK_SCRIPT")
            or "echo 'mock runner ok'"
        )
        # Allow variants to supply a `mock_agent.sh` under tools/ for deterministic before/after tests
        variant_script = sandbox.workspace / "tools" / "mock_agent.sh"
        if variant_script.is_file():
            cmd = ["/usr/bin/env", "bash", str(variant_script)]
        else:
            cmd = ["/usr/bin/env", "bash", "-c", str(script)]
        return cmd, {}, None

    def run(
        self,
        *,
        prompt: str,
        sandbox: TrialSandbox,
        resolved_env: ResolvedEnv,
        timeout: int = 180,
        model: str | None = None,
    ) -> RunnerResult:
        cmd, extra_env, stdin_text = self.build_command(
            prompt=prompt,
            sandbox=sandbox,
            resolved_env=resolved_env,
            timeout=timeout,
            model=model,
        )
        env = sandbox.build_env(extra_env=extra_env)
        exit_code, stdout, stderr, timed_out, duration = _run_subprocess_with_cleanup(
            cmd,
            cwd=sandbox.workspace,
            env=env,
            timeout=timeout,
            stdin_text=stdin_text,
        )
        error = "timeout" if timed_out else (None if exit_code == 0 else f"mock exited {exit_code}")
        return RunnerResult(
            runner=self.name,
            model=model,
            command=cmd,
            exit_code=exit_code,
            timed_out=timed_out,
            duration_seconds=round(duration, 3),
            final_response=stdout.strip(),
            raw_stdout=stdout,
            raw_stderr=stderr,
            usage={},
            events=[],
            error=error,
        )


RUNNERS: dict[str, type[BaseRunner]] = {
    "codex": CodexRunner,
    "agy": AgyRunner,
    "claude": ClaudeRunner,
    "mock": MockRunner,
}


def get_runner(name: str) -> BaseRunner:
    key = name.strip().lower()
    if key not in RUNNERS:
        raise ValueError(f"Unknown runner {name!r}. Choose from: {', '.join(sorted(RUNNERS))}")
    return RUNNERS[key]()
