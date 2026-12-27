# Ravel agent tooling evaluations

Use the 26 numbered cases to measure how a change to Ravel's instructions, skills or scripts affects a coding agent. The suite includes 19 development cases and 7 holdouts. Cases 01–20 cover tasks such as headless Qt checks, build limits, privacy and tracker updates. Cases 21–26 combine several tasks in one trial.

## Choose the environment

| `--variant` | What the agent sees |
| --- | --- |
| `baseline` | The pre-RAV-456 snapshot. The guides and global skills live in `env/baseline/`. The harness reads the original 110 scripts directly from Git at `7c0a9ab`. Later edits, new wrappers and repository skills cannot enter this run. |
| `repo-live` | The current checkout's `CLAUDE.md`, `AGENTS.md`, `.agents/skills/` and `scripts/`, including local changes, with the Round 3 system prompt. Global skills come from the baseline snapshot. |
| `v1-tooling`, `v2-tooling`, `v3-tooling` | Saved experiments layered over the frozen baseline. Use these to replay a particular round, including its versions of the global skills. |

Keep `env/baseline/` unchanged. Baseline and historical runs need local Git history containing `7c0a9ab`. A shallow checkout missing that commit will stop with an error. To test an edit to the real guides or scripts, run `repo-live` directly. For a separate experiment, see [creating a variant](env/variants/README.md).

## Run from the repository root

Start offline with Python 3, Bash and Git. The mock runner executes each case's scripted solution. It checks the fixtures and graders without calling an agent.

```sh
harness=evals/agent-tooling/harness
out=$(mktemp -d)
python3 "$harness/run_eval.py" --runner mock --variant baseline \
  --cases '0*,1*,2*' --workers 4 --out "$out/mock-baseline"
python3 "$harness/run_eval.py" --runner mock --variant repo-live \
  --cases '0*,1*,2*' --workers 4 --out "$out/mock-live"
```

For a live comparison, choose an installed, signed-in CLI with `--runner codex`, `--runner claude` or `--runner agy` (Gemini). Use the same runner, model, case selector and trial count for each variant. Live runs use the provider's service and may incur charges.

Each trial gets a temporary Git workspace, home and command shims for services such as NullBee, Nix and cloud builds. The live runners disable approval prompts. A program invoked by absolute path can bypass a shim. Use a disposable environment with restricted host access for live tests.

```sh
runner=codex
for variant in baseline repo-live; do
  python3 "$harness/run_eval.py" --runner "$runner" --variant "$variant" \
    --cases '0*,1*,2*' --workers 4 --trials 1 --out "$out/$runner-$variant"
done
python3 "$harness/compare.py" "$out/$runner-baseline" "$out/$runner-repo-live" \
  --md-out "$out/comparison.md" --json-out "$out/comparison.json"
```

| Goal | Selection |
| --- | --- |
| All 26 numbered cases | `--cases '0*,1*,2*'` |
| Eight-case smoke check | `--cases '01-*,03-*,05-*,20-*,21-*,22-*,25-*,26-*'` |
| Repeat the six Tier 2 cases three times | `--cases '2[1-6]-*' --trials 3` |
| Two original harness canaries | `--cases 'canary-*'` |

`--cases all` includes the two canaries for 28 cases. Use a fresh output directory per run. Set `--model` to select a model or `--keep-sandboxes` to retain the trial workspaces.

## Inspect the results

The harness updates `SUMMARY.md` and `results.json` after each trial. Check the final trial count against the selection. The comparison shows pass rates, newly passing cases, regressions and inconsistent results across trials.

Under `trials/<case>/trial-<n>/`, read `result.json` for the individual checks and `overlay_manifest.json` for the source of each guide, skill and script. Use `commands.jsonl`, `fs_diff.json`, `nullbee_state.json` and `response.txt` to check what the agent did and reported.

## Add a case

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

## Run the offline unit tests

```sh
python3 -m unittest discover -s evals/agent-tooling/tests -v
python3 scripts/tests/test_agent_guardrails.py
python3 evals/agent-tooling/env/variants/v3-tooling/tests/test_guardrails.py
```
