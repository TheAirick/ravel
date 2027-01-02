# Focused Local Checks Before a Shared Cloud Test

`scripts/focused-check.sh` is an opt-in local iteration helper for Ravel shell changes. It lets developers and agents run only the relevant offscreen `--verify-*` preset locally before booking `scripts/cloud-test.sh`.

> **PARTIAL CHECK ONLY.** `scripts/focused-check.sh` never replaces `scripts/cloud-test.sh`, C++ unit tests (`ctest` / `ravel-*-tests`), `cargo test --workspace`, desktop/compositor/GPU checks, or independent review. Every merged tree still needs a full exact-commit `scripts/cloud-test.sh` pass and independent review.

## Usage

Run inside your existing local build environment (for example `nix develop`, or any Linux environment with CMake, Ninja, Qt 6, and the Ladybird SDK — no RunicOS tools and no cloud access required):

```sh
# Mini Ravel (mini-ravel-move, mini-ravels, mini-ravel-start, link-routing)
scripts/focused-check.sh mini-ravel

# Split View (split-view, tab-drag, motion)
scripts/focused-check.sh split-view

# Both presets together (builds shell + helper once, runs all 7 deduplicated gates)
scripts/focused-check.sh mini-ravel split-view
```

Options: `-j, --jobs N` (bounded build parallelism, default `2`), `--build-dir DIR` (default `build/shell`), `--logs-dir DIR` (default temp dir, kept on failure), `-h, --help`.

## Guarantees and limits

- **Checkout-verified single build:** Verifies `CMakeCache.txt` matches this checkout's `shell/` directory (failing closed on foreign or unverified build dirs) and reconfigures if `LADYBIRD_SDK_DIR` / `LADYBIRD_PREFIX` changed, then always runs one bounded incremental `cmake --build <build-dir> --target ravel-shell ravel-helper-launcher --parallel <jobs>`.
- **Strict offscreen isolation:** Reuses `scripts/lib/test-steps.sh`'s `sandbox_run` and failure classification with `BUS=""`, `SANDBOX_DIR=""`, and `RETRY_TIMING=0`. Each gate gets its own fresh throwaway `HOME`/`XDG_*` tree (`QT_QPA_PLATFORM=offscreen`, `DBUS_SESSION_BUS_ADDRESS=disabled:`), stripped of desktop/compositor vars and ambient `RAVEL_*_ONLY` / retry vars, and deleted after the gate exits. Never calls `ssh`, `gcloud`, `runic-cloud-build`, or `nix`.
- **Positive gate-specific completion:** Failures, crashes, timeouts, empty output, warning-only exit-`0` output, wrong-gate success lines, and `FAIL` lines all fail loudly. Every one of the seven gates must emit its own positive completion summary.
- **Not covered here:** Nix `.#ravel` / `.#ravel-tests` packaging, AVX-512 portability check, C++ unit tests, `--verify-resume`, `--verify-frosted-peek`, `ribbon-drawing-check.sh`, `mini-ravel-desktop-check.sh`, `blended-tile-check.sh`, `getter-only-message/run.sh`, `--verify-media-mpris`, live-bus `--verify-lifecycle`, Python checks, and `cargo test --workspace`.

## Opt-in plan: batching ready related edits into one final cloud test

When multiple small, related shell fixes are ready at the same time on the same base commit and Ladybird pin, and will be reviewed and merged together:

1. Iterate locally with `scripts/focused-check.sh <preset...>` (and relevant local unit tests) without booking `scripts/cloud-test.sh` for intermediate drafts.
2. Combine the ready related commits onto one exact integration branch commit.
3. Run `scripts/focused-check.sh` with all affected presets together (e.g. `scripts/focused-check.sh mini-ravel split-view`) once locally.
4. Book **one** full `scripts/cloud-test.sh` on that exact combined commit SHA (never `--worktree` for final review proof) and attach its full results table to independent review.

### When each separate branch STILL needs its own full pass

- Independent PRs or branches with separate review or merge timing.
- Changes touching shared build, engine, packaging, or test infrastructure (`flake.nix`, `pins/`, Ladybird patches, `shell/CMakeLists.txt`, `scripts/lib/test-steps.sh`, `scripts/cloud-test.sh`, CI workflows, or Cargo workspace dependencies).
- Changes affecting desktop compositors, OpenGL/Vulkan rendering, D-Bus/MPRIS, or systemd cgroup freeze (`--verify-lifecycle`).
- Any post-review fixup commit (the final merged commit SHA always needs a clean full pass).

## Exact invocation counts and projected time (saved public-safe totals)

The full list of offscreen gates is in `AGENTS.md` section 4, and `scripts/cloud-test.sh` reads it from there. The preset counts below are exact. Cloud-time savings are **projected from saved public-safe totals, not measured live**.

| Workflow | Shell build invocations | Offscreen `--verify-*` gates run | Other full-pass steps |
| --- | --- | --- | --- |
| `scripts/focused-check.sh split-view` | 1 (`ravel-shell` + helper) | 3 | None (partial) |
| `scripts/focused-check.sh mini-ravel` | 1 (`ravel-shell` + helper) | 4 | None (partial) |
| `scripts/focused-check.sh mini-ravel split-view` | 1 (`ravel-shell` + helper) | 7 | None (partial) |
| `scripts/cloud-test.sh` (full gate) | Full Nix `.#ravel` + `.#ravel-tests` | Every gate in section 4, including `--verify-resume` | AVX-512, C++ tests, smoke, render, desktop/OpenGL/Vulkan/MPRIS, patch test, Python checks, Cargo tests |

- **Saved recent back-to-back full cloud runs:** `74d376a` (`fix(RAV-305)` Mini Ravel) took **73m36s** (4,416 s), followed by `dcbb888` (`RAV-399` Split View title fix + 4 split assertions combined with `RAV-305`) at **74m37s** (4,477 s) — **148m13s** (8,893 s) total.
- **Projected savings (not measured live):** Iterating locally with `scripts/focused-check.sh` and running one final exact-tree `scripts/cloud-test.sh` on the combined commit (`dcbb888`) avoids 1 full cloud run — a **projected** reduction of **~73m36s (~49.7% of the two-run cloud total)**.
- **Saved step baseline (`docs/investigations/ladybird-nightly/2026-12-20.md`):** On the 2026-12-20 baseline (33 offscreen gates then), `--verify-link-routing` took 22s, `--verify-motion` took 132–134s, and `.#ravel` (291s) + `.#ravel-tests` (1,005s) took ~21.6m on the cloud builder alone.

## Offline regression test

```sh
scripts/tests/focused-check.sh
```
