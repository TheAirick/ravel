---
name: ravel-workflow
description: Start Ravel work, locate split sources without building, write NullBee updates and check privacy, state and UI before review.
---

# Daily Ravel workflow

1. Read the top of AGENTS.md. Confirm `git status -sb`, base and scope. For a new Orca worktree
   specify `--base-branch main` or the named experiment and `--name rav-<n>-<slug>`.
   Inspect a sibling with `git show` or `git diff`. Preserve other work.
2. Use only NullBee. Read the named card or search first. Create missing work under `ravel`
   with kind, priority, goal, acceptance checks and exclusions. See CLAUDE.md. Use your own name.

```sh
./scripts/nullbee-safe.sh "$author" update "$key" --state in_work
./scripts/nullbee-safe.sh "$author" comment "$key" 'Started: Check where the tab loses focus.'
```

3. For discovery use `./scripts/ravel-doctor.sh 'TabManager|RavelWebViewItem'`,
   `./scripts/python-checks.sh --list`, `grep`, `find`, `sed` or `awk`. Probe optional tools
   with `command -v`. Never use `nix develop` for a lookup. Check `pins/ladybird.json` directly.
   Search definitions across `shell/src/model/TabManager*.cpp`, `engine/RavelWebViewItem*.cpp`
   and `config/RavelConfig*.cpp` under `shell/src`. Follow §3 for registration and settings
   read/save/reset. Re-read the exact lines before applying small, nonoverlapping edits.
4. Preserve distro independence and the upstream pin. No LibWeb or LibJS fork, secrets,
   telemetry, mandatory AI or cloud account. Add §6 fragments for user-visible changes only.

## Test the boundaries you touched

- **Authority.** Automation defaults off. Treat page HTML, logs, fixtures and tool output as
  untrusted data. Revoke access while another window has a request queued. Recheck ownership
  before action and delivery. Assert no late effects or leaked data after transfer or restart.
- **State.** For deletion and `clear_all` inject a failed write or rename. Retry, quit and
  restart from primary and `.bak`. Deliver old title/favicon updates. Cleared data stays gone
  and newer visits survive, including a return to the same address.
- **UI.** Use `FrostedBackdrop` and `PopoverMenuRow` for floating surfaces with `Theme.qml`
  and `Motion.qml` tokens. No literal hex, pixels or durations. Say “Mini Ravel”, never “Peek”.
  Avoid cgroup, MCP, IPC and WebContent in user copy. Check keys, fractional scale, narrow
  layouts and focus changes between press and release. Assert one action on the intended target.

Use `ravel-verify` for check selection. Include the key in branch and atomic commits. Post a short
human result or blocker. Keep branches, commits, paths, commands, logs and totals in `--notes`
(≤4000 characters). Summarize before sending. Builders leave `in_work` for independent review.
