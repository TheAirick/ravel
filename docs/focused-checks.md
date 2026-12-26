# Focused Local Checks Before a Shared Cloud Test

`scripts/focused-check.sh` is an opt-in local iteration helper for Ravel shell changes. It lets developers and agents run only the relevant offscreen `--verify-*` gates quickly on their own machine while iterating, before booking the shared cloud builder for a full `scripts/cloud-test.sh` pass.

> **PARTIAL CHECK ONLY.** `scripts/focused-check.sh` never replaces `scripts/cloud-test.sh`, C++ unit tests (`ctest` / `ravel-*-tests`), `cargo test --workspace`, desktop/compositor/GPU checks, or independent review. Review policy is unchanged: every merged tree still needs a full exact-commit `scripts/cloud-test.sh` pass and independent review.

## Quick start

Run inside your existing local build environment (for example `nix develop`, or any Linux environment with CMake, Ninja, Qt 6, and the Ladybird SDK — no RunicOS tools and no cloud access required):

```sh
# Check Mini Ravel (move, list, start, link-routing)
scripts/focused-check.sh mini-ravel

# Check Split View (split-view, tab-drag, motion)
scripts/focused-check.sh split-view

# Check both areas together (builds shell + helper once, runs all 7 gates)
scripts/focused-check.sh mini-ravel split-view

# Check specific offscreen gates listed in AGENTS.md section 4
scripts/focused-check.sh --gate mini-ravels --gate split-view

# List presets and all offscreen gates from AGENTS.md section 4
scripts/focused-check.sh --list
```

### Options

| Option | Default | Purpose |
| --- | --- | --- |
| `mini-ravel` | — | Preset: `mini-ravel-move`, `mini-ravels`, `mini-ravel-start`, `link-routing` |
| `split-view` | — | Preset: `split-view`, `tab-drag`, `motion` |
| `--gate NAME` | — | Add any offscreen `--verify-<NAME>` gate listed in `AGENTS.md` section 4 (repeatable; deduplicated) |
| `-j, --jobs N` | `2` (`RAVEL_FOCUSED_JOBS`) | Bounded Ninja build parallelism |
| `--build-dir DIR` | `build/shell` | Local CMake/Ninja build directory |
| `--logs-dir DIR` | temp dir (kept on failure) | Directory for build and per-gate logs |
| `--timeout SECS` | `600` | Per-gate timeout in seconds |
| `--no-build` | off | Skip `cmake --build` only if both binaries exist and are newer than `shell/` sources |
| `--list` | off | Print presets and valid gates without building or running |

## What the helper guarantees

1. **Builds shell and helper once, with bounded jobs.** Runs `cmake --build <build-dir> --target ravel-shell ravel-helper-launcher --parallel <jobs>` once per invocation (configuring only if `build.ninja` is missing or `LADYBIRD_SDK_DIR` changed). Building both `ravel-shell` and `ravel-helper-launcher` avoids unrelated failures from a missing helper binary, while skipping the 30+ C++ test executables, Rust crates, and Nix packaging.
2. **Strict offscreen sandbox per gate.** Reuses `scripts/lib/test-steps.sh`'s `sandbox_run` and failure classification with `BUS=""` and `SANDBOX_DIR=""`:
   - `env -i` strips `DISPLAY`, `WAYLAND_DISPLAY`, `XDG_CURRENT_DESKTOP`, `SWAYSOCK`, `NIRI_SOCKET`, `HYPRLAND_INSTANCE_SIGNATURE`, `DBUS_SESSION_BUS_ADDRESS`, and caller `HOME`/`XDG_*`.
   - Every gate gets its own fresh throwaway `HOME` and `XDG_*` tree (`QT_QPA_PLATFORM=offscreen`, `DBUS_SESSION_BUS_ADDRESS=disabled:`, `RAVEL_DISABLE_MPRIS=1`, `RAVEL_DISABLE_HYPRLAND_PIP_IPC=1`), deleted right after the gate exits. No browsing state leaks between gates or into your desktop profile.
   - Never calls `ssh`, `gcloud`, `runic-cloud-build`, or `nix`.
3. **Fails closed on missing, failed, or stale checks.**
   - Unknown flags, unknown presets, unknown `--gate` names, missing gates in `AGENTS.md` section 4, or invalid `--jobs`/`--timeout` exit `2` before building or running anything.
   - A failed configure/build, a missing `ravel-shell` or `ravel-helper-launcher`, or a binary older than `shell/` sources (including under `--no-build` or after a broken no-op build) fails immediately with `0` gates run so a stale binary is never tested.
   - Crashes (`SIGSEGV`/`SIGILL`), timeouts, non-zero exits, empty gate output, and exit-`0` runs that still contain `FAIL` lines all fail loudly with check names and preserved logs.
4. **Honest partial status.** Every run prints `PARTIAL CHECK ONLY` in both its header and summary, along with exact build and gate invocation counts.

## What focused checks do NOT cover

Focused offscreen checks are intentionally narrow. They do **not** run:

- Full `.#ravel` and `.#ravel-tests` Nix builds or the AVX-512 portability check on another CPU
- C++ unit test binaries (`ctest` / `ravel-*-tests`, including `ravel-known-bugs-tests`)
- `--verify-resume` (requires tests-on shell), `--verify-frosted-peek`
- Desktop, compositor, OpenGL, Vulkan, and bus checks (`ribbon-drawing-check.sh`, `mini-ravel-desktop-check.sh`, `blended-tile-check.sh`, `--verify-media-mpris`, `--verify-lifecycle` with a live systemd user bus)
- Ladybird patch regression scripts (`tests/ladybird-regressions/getter-only-message/run.sh`)
- Python script checks (`scripts/changelog.py --check`, etc.) and `cargo test --workspace`

## Opt-in plan: batching ready related edits into one final cloud test

When multiple small, related shell fixes are ready around the same time, running `scripts/cloud-test.sh` after every single edit repeats the entire ~74-minute cloud build-and-test pass for each edit.

### When to batch (opt-in)

Batch into one final shared cloud test **only when all of these hold**:

1. Two or more related edits are ready at the same time on the same base commit and Ladybird pin.
2. They are planned to be reviewed and merged together as one exact combined tree (for example, combining a Mini Ravel fix and a Split View fix onto one integration commit).
3. Each edit has already passed its local focused checks (plus any relevant local `ctest` or `cargo test` targets).

### Step-by-step workflow

1. **Iterate locally:** For each edit, run `scripts/focused-check.sh <preset...>` (and targeted unit tests if applicable) until clean. Do not queue `scripts/cloud-test.sh` for intermediate drafts.
2. **Combine onto one exact tree:** Merge or cherry-pick the ready related commits onto one integration branch commit.
3. **Run combined focused checks once locally:** Run `scripts/focused-check.sh` with all affected presets selected together (e.g. `scripts/focused-check.sh mini-ravel split-view`) to catch cross-area interactions in minutes before queueing the cloud VM.
4. **Book one full exact-tree cloud test:** Run `scripts/cloud-test.sh` once on that exact combined commit SHA (never `--worktree` for final review proof), then post its full results table for independent review.

### When each separate branch STILL needs its own full pass

Do **not** batch away separate cloud passes when any of the following apply:

- **Independent PRs or merge timing:** Every branch reviewed or merged on its own needs its own exact-commit `scripts/cloud-test.sh` pass. If one change might stall in review or be reverted, keep its pass separate.
- **Shared build, engine, or test infrastructure:** Any edit to `flake.nix`, `pins/`, Ladybird patches, `shell/CMakeLists.txt`, `scripts/lib/test-steps.sh`, `scripts/cloud-test.sh`, CI workflows, or Cargo workspace dependencies needs its own isolated full pass.
- **Outside offscreen scope:** Changes affecting Wayland compositors (`mini-ravel-desktop-check.sh`), shaders/OpenGL (`ribbon-drawing-check.sh`), Vulkan (`blended-tile-check.sh`), D-Bus/MPRIS (`--verify-media-mpris`), or systemd cgroup freeze (`--verify-lifecycle`) require full coverage on their own branch.
- **Post-review fixups:** Any commit added after review changes the tree SHA; the final exact commit being merged still needs a clean full pass.

## Exact invocation counts and projected time (saved public-safe totals)

The build and gate counts below are exact for `scripts/focused-check.sh` on the current `AGENTS.md` section 4 inventory (42 offscreen gates). The cloud-time savings below are **projected from saved public-safe totals, not measured live**.

### Build and gate invocation counts

| Workflow | Shell build invocations | Offscreen `--verify-*` gates run | Other full-pass steps |
| --- | --- | --- | --- |
| `scripts/focused-check.sh --gate <name>` | 1 (`ravel-shell` + helper) | 1 of 42 | None (partial) |
| `scripts/focused-check.sh split-view` | 1 (`ravel-shell` + helper) | 3 of 42 | None (partial) |
| `scripts/focused-check.sh mini-ravel` | 1 (`ravel-shell` + helper) | 4 of 42 | None (partial) |
| `scripts/focused-check.sh mini-ravel split-view` | 1 (`ravel-shell` + helper) | 7 of 42 | None (partial) |
| `scripts/cloud-test.sh` (full gate) | Full Nix `.#ravel` + `.#ravel-tests` | 42 of 42 + `--verify-resume` | AVX-512, C++ tests, smoke, render, desktop/OpenGL/Vulkan/MPRIS, patch test, Python checks, Cargo tests |

### Projected cloud-builder savings from saved public-safe runs

- **Saved recent back-to-back full cloud runs:**
  - `74d376a` (`fix(RAV-305)` Mini Ravel): **73m36s** (4,416 s)
  - `dcbb888` (`RAV-399` Split View title fix + 4 split assertions combined with `RAV-305`): **74m37s** (4,477 s), re-running all earlier cases plus the four split assertions
  - Combined two-run cloud total: **148m13s** (8,893 s)
- **Projected savings (not measured live):** Iterating locally with `scripts/focused-check.sh` and booking one final exact-tree `scripts/cloud-test.sh` on the combined commit (`dcbb888`) avoids 1 full cloud run — a **projected** reduction of **~73m36s (~49.7% of the 148m13s two-run cloud total)** in shared cloud-builder time for a ready 2-edit pair.
- **Saved public-safe step reference (`docs/investigations/ladybird-nightly/2026-12-20.md`):** On the 2026-12-20 baseline (33 offscreen gates then, before `mini-ravel-*`, `split-view`, and `tab-drag` were added), `--verify-link-routing` took 22s, `--verify-motion` took 132–134s, and the two Nix builds `.#ravel` (291s) + `.#ravel-tests` (1,005s) took ~21.6m on the cloud builder alone.

## Offline regression test

Verify the helper offline (using isolated fixture fakes — no real build, no cloud calls, no live sites):

```sh
scripts/tests/focused-check.sh
```
