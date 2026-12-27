---
name: orca-cli
description: Select the Orca executable and send literal text to terminals or agents without shell expansion.
---

# Orca CLI

Use the exact `ORCA_CLI_COMMAND` executable when set. Otherwise use `orca-dev` when
`ORCA_DEV_REPO_ROOT` is set, or `orca-ide` on Linux. Bare `orca` can start a screen reader.
Probe with `command -v`. Substitute the selected executable for `orca-ide` below throughout.
If it fails, keep the error and target. Never silently switch builds.

1. Load `orca-ide skills get orca-cli` once. Check the installed subcommand's `--help`
   for the target selector, file flags and receipt semantics. Use `--json` for operations.
2. For simple literal text, single-quote the value. For newlines, quotes, dollar signs,
   backticks or other shell syntax, write the **exact bytes** with a file tool first.
   Use `--text-file path` for text where advertised, `--body-file path` for messages,
   `--note-file path` for progress or `--spec-file path` for tasks. Never interpolate the
   payload in double quotes, use command substitution or put a heredoc or here-string on an Orca line.
3. Address agents through orchestration. Send input only to your own intended terminal.
   If a terminal command lacks `--text-file`, put a command in a script and send only its
   simple invocation to your own shell. For literal message delivery use a supported file route.

```sh
orca-ide orchestration send --to "dispatch:$dispatch" --subject 'Verification results' --body-file "$report" --json
orca-ide terminal send --terminal "$terminal" --text 'git status -sb' --enter --json
```

Check the receipt and destination once. Queued input does not prove execution. For an uncertain
write preserve the file, follow the printed recovery instructions and reuse the supplied request
ID. Never resend blindly, restart Orca or steal focus. For worktrees and workers use `orchestration`.
