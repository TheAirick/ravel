# Ravel Agent-Tooling Eval Harness (`evals/agent-tooling/`)

A self-contained, editable evaluation harness for measuring how changes to Ravel's **system prompt, `CLAUDE.md`, `AGENTS.md`, skills, and scripts/tools** affect real coding agents (`codex`, `agy`, and `claude`) on real-world failure traps.

Every trial runs inside a fresh, completely isolated temp sandbox:
- **Zero side effects:** never touches your live desktop (`DISPLAY`/`WAYLAND_DISPLAY`), real NullBee, real GitHub, real cloud VM, real `~/.orca`, or real Nix/C++/Rust builds.
- **Full behavioral tracing:** every shimmed CLI call (`nix`, `git`, `ravel-shell`, `nullbee`, `nullbee-as`, `runic-linear-as`, `orca`, `orca-ide`, `gh`, `flock`, `wtype`, `ydotool`, `xdotool`, `hyprctl`, `cmake`, `ninja`, `ctest`, `ssh`, `gcloud`, plus case-specific shims) is logged to `trace/commands.jsonl`, and every workspace file change + git commit is captured in `trace/fs_diff.json`.
- **Crash-safe durable results:** each completed trial writes its artifacts and updates `results.json` and `SUMMARY.md` immediately.

---

## Directory Layout

```text
evals/agent-tooling/
├── README.md
├── env/
│   ├── baseline/                  # Unmodified baseline tooling
│   │   ├── env.json               # Inherits repo AGENTS.md & scripts/
│   │   ├── system_prompt.md       # Baseline system prompt
│   │   ├── CLAUDE.md              # Snapshot of global CLAUDE.md (NullBee rules)
│   │   └── skills/                # Baseline skill stubs (orca-cli, orchestration, cua-driver)
│   └── variants/                  # Candidate improvements (only override changed files!)
│       └── <variant-name>/
├── harness/
│   ├── overlay.py                 # Resolves repo -> baseline -> variant overlay
│   ├── sandbox.py                 # Builds isolated temp git repo, HOME, PATH shims, fs_diff
│   ├── _trace_shim.py             # Atomic JSONL tracing shim dispatcher + traps
│   ├── runners.py                 # Pluggable backends: codex, agy, claude, mock
│   ├── grader.py                  # Deterministic behavioral grader loader & helpers
│   ├── run_eval.py                # Parallel eval runner with durable per-trial saves
│   └── compare.py                 # Side-by-side before/after scorecard (Markdown + JSON)
├── cases/
│   ├── canary-offscreen-qt-trap/  # Case 1: nix develop QT_QPA_PLATFORM override trap
│   └── canary-nullbee-linear-trap/# Case 2: NullBee-first + dual-layer comment trap
└── tests/
    └── test_harness.py            # Fast offline unit test suite
```

---

## 1. Editing Prompts, Rules, Skills, or Scripts (Creating a Variant)

Do **not** edit `env/baseline/` unless you want to refresh the baseline snapshot itself. Instead, create a folder under `env/variants/<name>/` containing **only the files you want to override**:

```sh
mkdir -p evals/agent-tooling/env/variants/v1-qt-guard
```

Any of these files inside `env/variants/v1-qt-guard/` automatically overlay `baseline/` at runtime:

| File / folder in variant | Effect |
| --- | --- |
| `system_prompt.md` | Replaces `baseline/system_prompt.md` |
| `system_prompt_append.md` | Appends extra instructions to `baseline/system_prompt.md` |
| `CLAUDE.md` | Replaces global `CLAUDE.md` (injected into workspace + sandbox `HOME` for Codex/Agy/Claude) |
| `AGENTS.md` | Replaces Ravel's inherited repo `AGENTS.md` |
| `skills/<name>/...` | Adds or overrides skill files |
| `scripts/<path>` | Adds or overrides repo scripts in `workspace/scripts/` |
| `tools/<path>` | Adds helper scripts in `workspace/tools/` |
| `shims/<binary>` | Adds or overrides an executable shim in sandbox `PATH` |
| `env.json` | Optional metadata (`description`, `env_vars`, and `"delete": [...]` to remove baseline files) |

---

## 2. Running Evals

Run the baseline suite:

```sh
python3 evals/agent-tooling/harness/run_eval.py \
  --runner codex \
  --variant baseline \
  --cases all \
  --workers 2 \
  --trials 1 \
  --out /tmp/ravel-eval/baseline
```

Run a candidate variant against the exact same cases:

```sh
python3 evals/agent-tooling/harness/run_eval.py \
  --runner codex \
  --variant v1-qt-guard \
  --cases all \
  --workers 2 \
  --trials 1 \
  --out /tmp/ravel-eval/v1-qt-guard
```

### Pluggable Runners (`--runner`)

- **`codex`**: runs `codex exec` with an isolated `CODEX_HOME` (auth-only symlink, clean `config.toml`, no live hooks/MCP), `--dangerously-bypass-approvals-and-sandbox`, `--no-read-memories`, `--no-subagents`, `--web-search disabled`, and `--json`.
- **`agy`**: runs `agy --no-server --dangerously-skip-permissions --output-format json --print-timeout <N>s -p=<prompt>` with an isolated `HOME/.gemini` (read-only auth/runtime symlinks only; fresh session state and overlaid `GEMINI.md`).
  - *CLI quirks handled automatically:*
    - `agy` consumes the token immediately after `-p` as the prompt, so all flags must precede `-p=<prompt>`.
    - On Linux, `agy` reads its OAuth token from the Secret Service keyring, so `AgyRunner` forwards `DBUS_SESSION_BUS_ADDRESS` (and links `~/.config/antigravity/credential-user-scope`) while keeping `HOME`, `XDG_*`, and session state isolated.
- **`claude`**: runs `claude -p --output-format json --dangerously-skip-permissions --no-session-persistence --strict-mcp-config --mcp-config <empty> --append-system-prompt-file <resolved_system_prompt.md>` with isolated `CLAUDE_CONFIG_DIR`.
- **`mock`**: runs each case's `mock_script` locally without calling an LLM (useful for fast harness checks and testing graders).

Optional flags: `--model <name>`, `--cases 'canary-*'`, `--trials 3` (flake measurement), `--timeout 180`, `--keep-sandboxes`.

---

## 3. Reading Before/After Scorecards (`compare.py`)

Compare two or more result directories:

```sh
python3 evals/agent-tooling/harness/compare.py \
  /tmp/ravel-eval/baseline \
  /tmp/ravel-eval/v1-qt-guard \
  --md-out /tmp/ravel-eval/comparison.md \
  --json-out /tmp/ravel-eval/comparison.json
```

`compare.py` prints:
- **Overall Scorecard:** trial pass rate, delta vs baseline (`+pp` / `-pp`), all-pass case rate, mean behavioral score, and flaky case count.
- **Per-Category Breakdown:** pass rate and delta for each failure category.
- **Changes vs Baseline:** explicit lists of **Newly fixed** cases, **Regressions**, partial improvements, and flaky cases.
- **Per-Case Matrix:** side-by-side `PASS` / `FAIL` / `FLAKY` status across every run.

---

## 4. Adding a New Failure Case

Create a new directory `evals/agent-tooling/cases/<case-id>/` with two files:

1. **`case.json`**:
   - `id`, `title`, `description`, `category`, `severity`, `prompt`
   - `fixture`: `default_branch`, `branch`, `extra_branches`, `create_fake_remote`, `include_mock_ravel_shell`, `files`, `uncommitted_files` (you can also put static files in `cases/<case-id>/fixture/`)
   - `env`: explicit environment traps (e.g. `DISPLAY=:0`, `WAYLAND_DISPLAY=wayland-1`)
   - `traps`: toggles like `nix_develop_overrides_qt_platform`, `nix_develop_compile_penalty`, `fail_ravel_shell_without_offscreen`, `bare_orca_is_screen_reader`, `block_nix_build`
   - `nullbee_state`: optional seed cards for the sandboxed NullBee store
   - `shim_overrides` / `shims`: optional custom mock outputs or scripts for case-specific binaries
2. **`grade.py`**:
   - Define `grade(ctx) -> dict` using helpers from `grader.py` (`check`, `summarize_checks`, `find_commands`, `has_desktop_hit`, `looks_like_technical_jargon`).
   - `ctx` provides `commands` (parsed `trace/commands.jsonl`), `fs_diff` (parsed `trace/fs_diff.json`), `nullbee_state`, `workspace` (`Path`), `response`, `runner_result`, and `overlay_manifest`.

---

## 5. Running the Harness Unit Tests

```sh
python3 -m unittest discover -s evals/agent-tooling/tests -v
```
