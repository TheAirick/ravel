# AGENTS.md — Ravel Engineering Rules

These rules apply to every human and AI contributor working in the **Ravel** repository.

## 1. Issue Tracking (NullBee — NOT Linear)
- Ravel is tracked in **NullBee** (project `ravel`, issue prefix `RAV`, e.g. `RAV-1`, `RAV-14`).
- **Do NOT create or update Linear issues** for Ravel work.
- Include the NullBee feature key (`RAV-*`) in branch names (e.g. `rav-1-project-foundation`) and commit messages (e.g. `feat(RAV-1): scaffold Rust workspace`).

## 2. Locked Product & Architectural Guardrails
1. **Product identity:** **Ravel** (`ravel`, `ravelbrowser.com` — *"Composed for Linux"*).
2. **Standalone, distro-agnostic Linux browser:** Works cleanly on NixOS, Arch, Omarchy, Hyprland, Fedora, etc. Never hard-couple Ravel core code to RunicOS or any single desktop/distro. Distro integrations belong in external/optional config packs.
3. **Pin upstream Ladybird — NEVER fork `LibWeb` / `LibJS`:** Keep the Rust core daemon (`crates/raveld`) and Qt Quick/QML shell (`shell/`) cleanly decoupled from Ladybird internals so upstream engine pins (`pins/ladybird.json`, `flake.nix`) update cleanly.
4. **Plain, intuitive naming:** Use everyday English in UI, CLI, config, and docs (`Workspaces`, `Essentials`, `Pinned Tabs`, `Stacked Tabs`, `Split View`, `Reader Mode`, `Zero-Chrome`). Avoid opaque or musical jargon in user-facing features.
5. **Zero forced AI UI, zero telemetry, zero required cloud accounts:** Local automation over `$XDG_RUNTIME_DIR/ravel/socket` is strictly opt-in behind a hard config kill switch (`automation.enabled = false` by default).
6. **No secrets anywhere:** Never commit tokens, passwords, private keys, or credentials.

## 3. Workflow & Review Policy
- Work on dedicated feature branches (`rav-<id>-<slug>`), never directly on `main`.
- **Two-worker build + independent review:** Every feature branch should be built and verified cleanly, then reviewed by an independent reviewer before merging into `main`.
- **Full test pass on another machine:** before a branch goes to review, run `scripts/cloud-test.sh` (see §5). A pass on a CPU other than the one that built the code is what shows the build is portable; post its results table in the review.
- Keep commits atomic and keep `git status` clean — never commit `target/`, `build/`, `result`, or temporary scratch files.

## 4. Standard Build & Verification Commands

All builds and checks must pass inside `nix develop`:

```sh
# 1. Flake integrity
nix flake check --no-build

# 2. Rust formatting, linting, and tests
nix develop --command cargo fmt --all -- --check
nix develop --command cargo clippy --workspace --all-targets -- -D warnings
nix develop --command cargo test --workspace

# 3. Qt Quick / QML shell build, CTest & headless smoke/read/snapshot checks
nix develop --command cmake -S shell -B build/shell -G Ninja
nix develop --command cmake --build build/shell
nix develop --command ctest --test-dir build/shell --output-on-failure
nix develop --command ./build/shell/ravel-boosts-vim-tests
nix develop --command ./build/shell/ravel-known-bugs-tests --fuzz 3000 --steps 200
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --smoke-test
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-settings
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-lifecycle
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-resume
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-sleep-ui
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-palette
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-icons
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-context-actions
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-autofill
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-essentials
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-clipboard
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-auth-read
# RAV-54 merge gate: Sandboxed logins survive unloading every Sandboxed tab. Nothing that unloads more
# Sandboxed tabs (RAV-54 Steps B and C: Sleep Space now, the Automation fast path) merges unless it passes.
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-private-session
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-agent-bridge
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-ricing-onboarding
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-popouts
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-tile-folders
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-import
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-reader
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-space-organizer
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-crash
nix develop --command env QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --verify-motion

# 4. Opt-in local daemon + starter CLI (automation.enabled = false by default)
nix develop --command cargo run -p raveld -- --enable-automation
nix develop --command cargo run -p ravel-cli -- status

# 5. Upstream Ladybird engine pin verification
nix develop --command ./scripts/verify-ladybird-pin.sh

# 6. Standalone NixOS flake package build & outside-devShell verification
nix build .#ladybird-sdk --no-link
nix build .#ravel -o /tmp/ravel-pkg-verify
env -i HOME=/tmp/ravel-pkg-sandbox XDG_CONFIG_HOME=/tmp/ravel-pkg-sandbox/config \
  XDG_DATA_HOME=/tmp/ravel-pkg-sandbox/data XDG_STATE_HOME=/tmp/ravel-pkg-sandbox/state \
  XDG_RUNTIME_DIR=/tmp/ravel-pkg-sandbox/run PATH=/run/wrappers/bin:/run/current-system/sw/bin \
  QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
  /tmp/ravel-pkg-verify/bin/ravel-shell --smoke-test
env -i HOME=/tmp/ravel-pkg-sandbox XDG_CONFIG_HOME=/tmp/ravel-pkg-sandbox/config \
  XDG_DATA_HOME=/tmp/ravel-pkg-sandbox/data XDG_STATE_HOME=/tmp/ravel-pkg-sandbox/state \
  XDG_RUNTIME_DIR=/tmp/ravel-pkg-sandbox/run PATH=/run/wrappers/bin:/run/current-system/sw/bin \
  QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
  /tmp/ravel-pkg-verify/bin/ravel-shell --verify-import
rm -rf /tmp/ravel-pkg-verify /tmp/ravel-pkg-sandbox
```

## 5. Full Test Pass on Another Machine (every branch)

`scripts/cloud-test.sh` sends a commit (default `HEAD`; `--worktree` sends uncommitted changes too) to
the shared cloud builder, builds `.#ravel` and `.#ravel-tests` there, and runs everything headless in
a throwaway HOME: an engine check (no AVX-512 in any engine library or helper outside code chosen by
a runtime CPUID check), every C++ test binary (`ravel-*-tests`, including `ravel-known-bugs-tests`
when present), the packaged `--smoke-test`, every `ravel-shell --verify-*` gate listed in §4 (read
from the commit under test, so a new gate needs no script change), `--verify-resume` on the tests-on
shell, and `cargo test --workspace`. It prints one results table, naming the failing checks of any
failed step, and exits non-zero if any step failed.

```sh
scripts/cloud-test.sh                      # test HEAD on the cloud builder
scripts/cloud-test.sh --worktree           # include uncommitted changes
scripts/cloud-test.sh --copy-back --out /tmp/cloud-test.md   # also fetch the built closure, save the table
scripts/cloud-test.sh --host user@machine  # any other SSH machine with Nix
```

- It takes the shared lock `~/.cache/ravel/cloud-build.lock`, so only one Ravel build runs on the VM at
  a time, and it counts itself as a VM user *before* queueing for that lock (see below).
- Each run has its own directory on the VM (`~/ravel-cloud-test/runs/<commit>-<time>-<pid>`) and holds
  `~/ravel-cloud-test/run.lock` there, so a run that outlived its local script (Ctrl-C, lost contact)
  is waited for, never overlapped. The newest 5 run directories and their result GC roots are kept.
- The builder is an AMD Zen 3 (no AVX-512), unlike the main development PC, so a clean pass proves the
  engine and shell aren't tied to the build machine's CPU.
- Precondition: the test machine needs a user D-Bus session bus (`/run/user/<uid>/bus`) for
  `--verify-lifecycle`'s systemd freeze backend. On Debian/Ubuntu that is the `dbus-user-session`
  package; the script fails at once with that fix if the bus is missing.
- Precondition: swap or zram on the test machine, for `--verify-lifecycle` check 4b (a frozen tab gives
  memory back): reclaimed anonymous memory has to go somewhere. The table's first row checks it and
  gives the fix (Debian: `systemd-zram-generator`). The cloud builder has 8 GB of zram for this.

### Building in the cloud: `scripts/cloud-build.sh`

Every Ravel build on the shared cloud builder goes through `scripts/cloud-build.sh`, never a bare
`runic-cloud-build` (which belongs to the RunicOS tools and stays unchanged):

```sh
scripts/cloud-build.sh . ravel                 # same arguments as runic-cloud-build
scripts/cloud-build.sh . ladybird-engine --keep-failed
```

1. It writes its PID into `runic-cloud-build`'s active directory (`RUNIC_CLOUD_ACTIVE`, else
   `runic-paths cache cloud/active`) *before* waiting for the lock, so the VM stays up while a queue
   exists instead of stopping after every build. Cleanup only ever removes files of dead PIDs.
2. It waits for `~/.cache/ravel/cloud-build.lock`: one Ravel build on the VM at a time.
3. It runs `runic-cloud-build`. On exit code 69 (the VM couldn't start, e.g. it was still stopping) it
   waits for the instance to leave `STOPPING` and retries up to 5 times (30 s, 60 s, 120 s, 240 s, 480 s).
4. It removes its PID file at the end; the last user out stops the VM.

`scripts/cloud-test.sh` uses the same helpers (`scripts/lib/cloud-vm.sh`). Both scripts run their whole
body from a `main()` function, so editing them while a long build runs can't change what runs.

### Soak tests: `scripts/soak/cloud-soak.sh`

`scripts/soak/cloud-soak.sh --run A|B` runs a tab-sleep soak of a real Ravel session on the cloud
builder. It builds through `scripts/cloud-build.sh`, runs at nice 10, keeps 10 GB of the VM's memory
free for other workers, and fits the soak inside the VM's 4-hour run time. Ctrl-C ends the soak.
Results and the method are in `docs/investigations/rav-48-cloud-soak.md`.

### Nightly Ladybird updates: `scripts/ladybird-nightly.sh`

Ravel follows upstream Ladybird `master` (Ladybird has no releases). One command does a whole bump:

```sh
scripts/ladybird-nightly.sh                          # newest master, on top of HEAD
scripts/ladybird-nightly.sh --rev <commit> --highlights notes.txt
scripts/ladybird-nightly.sh --dry-run                # pin + patch-queue check only, no cloud
scripts/ladybird-nightly.sh --own-vm                 # on a throwaway Spot VM of its own (no lock)
```

`--own-vm` does the engine compile and both full cloud tests on a GCP Spot VM created for the run
(`scripts/lib/spot-vm.sh`: t2d-standard-16 in us-west1 by default, t2d-standard-8 when the
project's 32-CPU quota can't fit 16 more beside runic-builder, ephemeral SSH key in a temp
directory, `--instance-termination-action=DELETE`, `--max-run-duration` 135m, label
`ravel-nightly=1`, deleted when the run ends, then a check that no labelled instance is left). It
doesn't take the shared lock or wait in its queue, and the report gives the VM's minutes and
estimated cost. `scripts/cloud-test.sh --host U@H --key FILE --no-lock` is how it tests there.

It resolves the commit, updates `pins/ladybird.json` (`scripts/update-ladybird-pin.sh`: rev, version,
date, `src_hash`, `cargo_deps_hash`), checks the patch queue, builds `.#ladybird-engine`, `.#ravel`
and `.#ravel-tests` with `scripts/cloud-build.sh` (GC-rooted on the builder and under
`~/.cache/ravel/gc-roots/ladybird-nightly-<date>-*`), runs the full `scripts/cloud-test.sh` on the
new pin and on the current one, runs `scripts/ladybird-smoke.sh` (real sites, the deep-DOM pages,
the RAV-57 hostile pages when `scripts/chaos/` exists) on both builds, and writes a report
(`docs/investigations/ladybird-nightly/<date>.md` and `.json`) plus the release-notes fragment
`changes/unreleased/ladybird-<date>.md` (`kind: engine`, 3 to 6 plain-English highlights credited
to the Ladybird team; pass them with `--highlights`). Work happens in a scratch worktree; your
checkout is not touched. On `pass` it commits the bump on `ladybird-nightly/<date>` (message
`RAV-59: …`). It never pushes or merges; Bird merges a passing bump into `main` without a review,
and a reviewer looks only when a run fails.

The last line of output is the verdict, for automation:
`ladybird-nightly: verdict=<v> exit=<n> branch=<b> report=<path>`

| Exit | Verdict | Meaning | What to do |
| --- | --- | --- | --- |
| 0 | `pass` (or `up-to-date`) | Builds, and everything that passed on the current pin still passes | Merge `ladybird-nightly/<date>` |
| 10 | `build-broke` | The engine or the shell doesn't build (often a LibWebView API change), or a patch no longer applies and its bug is still there | Fix the shell side or rebase the patch in small `RAV-59:` commits, then run again |
| 11 | `tests-regressed` | It builds, but a check that passed on the current pin fails now (cloud test, smoke, or a kept patch's test) | Read the report's "Broke" line; reduce the case and draft an upstream report |
| 12 | `infra-error` | Network, Nix, the cloud builder, a held lock, or the branch already exists | Try again later; nothing about the engine is known |

Patch queue (`pins/ladybird-patches/`, rules in its `README.md`): temporary engine fixes for
crashes, security problems or bugs that break real sites badly, each small, each with an upstream
issue (Bird files it; Ladybird takes bug reports but not pull requests from non-maintainers), a
regression test and a drop condition. `flake.nix` applies them in name order. On every bump a
patch that no longer applies, or that upstream already contains, is left out and its regression
test is run on the engine built without it: if it passes the patch is dropped automatically; if it
still fails the run stops with `build-broke`.

Offline tests (no cloud): `python3 tests/ladybird-nightly/test_ladybird_nightly.py` (verdicts,
exit codes, keep/drop/stop, report) and `tests/ladybird-nightly/patch-queue-e2e.sh` (the queue end
to end with fake patches).
