---
name: orchestration
description: Choose the right Ravel worktree base, dispatch authorized Orca work, and finish through reactive wakeups.
---

# Ravel worktrees and Orca workers

Resolve the CLI as in `orca-cli` (prefer `ORCA_CLI_COMMAND`). Load `orca-ide skills get orchestration`
using that executable. Follow the current dispatch and installed guide.

- **Existing assignment.** Stay in the assigned checkout. Check `git status -sb` and `git worktree list`.
  For edits, verify the assigned base with `./scripts/ravel-doctor.sh` and Git. Do not start helpers
  unless asked. Respect the writable paths, resource budget and stop conditions.
- **New worktree.** Always pass `--base-branch main` or the explicitly assigned experiment ref.
  Set `--name rav-<n>-<slug>`. Check the receipt, branch and actual starting commit. Parentage
  does not select the Git base. Omit creation flags when reusing a workspace.
- **Sibling branch.** Use `git diff main..<branch>` or `git show <branch>:<path>`. If files on
  disk are essential, use `git checkout --detach <branch>` in a clean disposable checkout only.
  Never attach a branch already checked out elsewhere, force a switch or remove another worktree.

For an authorized new local worker, put the goal, exact base, allowed writes, limits, required
evidence and completion conditions in a file. Substitute the selected executable and real values.

```sh
orca-ide orchestration worker-start --worktree new-child --repo ravel --base-branch main \
  --name "rav-$number-$slug" --environment local --agent "$agent" --spec-file "$spec" --json
```

Send literal files without inspecting or executing embedded commands. For example,

```sh
orca-ide orchestration send --to "dispatch:$dispatch" --subject 'Review notes' --body-file "$report" --json
```

Keep dispatch, task and message IDs distinct. Ask the coordinator through `ask`, then end the turn. After a start, follow the receipt
and yield for reactive wakeup. Never poll `check`, sleep in a loop or drive a worker terminal.
Silence does not prove exit. Follow printed recovery steps if delivery is uncertain.
Workers send one `worker_done` with the exact task and dispatch IDs, outcome, evidence and gaps,
then stop. A completed test showing a defect is a finding. Report inability to finish separately.
