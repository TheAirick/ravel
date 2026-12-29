---
name: ravel-verify
description: Select focused or full Ravel checks, isolate Qt, serialize builds, wait for jobs and validate results.
---

# Select the smallest useful check

- For read-only discovery run `./scripts/ravel-doctor.sh` and `./scripts/python-checks.sh --list`.
  Never start Nix for inspection. Before building verify the checkout, SDK, disk and budget.
- For small UI edits use the relevant local preset in this checkout's existing dev shell.
  `mini-ravel` selects four gates and `split-view` three. Both together select seven in one build.
  For other features choose the target and applicable §4 gates. Do not book full cloud runs for drafts.

```sh
./scripts/safe-build.sh ./scripts/focused-check.sh mini-ravel split-view
./scripts/safe-build.sh --build-dir build/shell --target ravel-shell ravel-helper-launcher
./scripts/safe-build.sh --systemd --build-dir build/shell --target ravel-shell
./scripts/safe-build.sh ninja -C build/shell ravel-shell
```

These are alternatives. For authorized builds outside the dev shell, prefix a build with
`nix develop --command`. Local builds must take `flock "$HOME/.cache/ravel/local-heavy.lock"`
and use `-j "${RAVEL_BUILD_JOBS:-4}"`. The wrapper supplies both. Never nest the same lock.

## Headless checks

```sh
./scripts/run-offscreen.sh ./build/shell/ravel-shell --verify-settings
```

Nix can overwrite an outer setting with `wayland;xcb`. From outside the dev shell prefix the command
with `nix develop --command`. Inside the shell the wrapper runs
`env -u DISPLAY -u WAYLAND_DISPLAY QT_QPA_PLATFORM=offscreen` with a disposable HOME, XDG and
TMPDIR and `RAVEL_NO_SESSION=1`. Never drive a live display. Tests needing D-Bus, systemd,
a compositor or GPU require their dedicated environment. Report uncovered backends separately.

## Long jobs and recovery

Use a completion notification or one blocking wait. No sleep loops. Choose an appropriate deadline.

```sh
job=$(./scripts/local-job.sh start -- timeout 30m ./scripts/safe-build.sh ./scripts/focused-check.sh split-view)
./scripts/local-job.sh wait "$job" --timeout 570
```

Wait status 3 means still running, 4 unknown, 1 failed or stopped. Check the recorded child status.
Exit 124 means timeout. Preserve compatible `build*` directories and logs, confirm child exit and
diagnose before resuming in the same compatible directory. Report the incomplete run
and the verified count separately from any static checks. Exit 75 means defer and leave locks intact. Never kill jobs by name.

For a low-priority user service, `--systemd` sets `Nice=19` and waits for the child.
It supplies `--working-directory="$PWD"` and absolute `"$(command -v bash)"`.
If startup fails, verify the working directory, executable and build environment
before retrying. A service may survive a client timeout. Keep its lock intact.

## Evidence for review

Use `./scripts/cloud-build.sh . ravel` for a cloud build, never bare `runic-cloud-build`.
The wrappers own `~/.cache/ravel/cloud-build.lock`. For feature iteration and review rounds,
inspect `./scripts/cloud-fast.sh --auto --dry-run` and run `./scripts/cloud-fast.sh --auto` with any
missing tests or gates added. Use `./scripts/cloud-test.sh --rev "$(git rev-parse HEAD)"` for major
merges, engine updates, cross-cutting refactors and releases (§5).

Define expected cases and a failing control first. Check producer status, run ID, revision, each
expected row exactly once, passed == expected, zero failures and a final completion marker
(`incomplete=0` where provided). For focused checks match the selected gate names and positive
summaries to the final totals. Exit 0 alone, a stale table or a missing row cannot prove success.
Record skips, retries, timeouts and remaining gaps. Keep the full table available and reference it
in technical notes for independent review. Never describe focused coverage as a full pass.
