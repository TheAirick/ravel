# Ravel quick start

- **Product, design, security, release and tracker rules:** Ravel's NullBee Project Brain is the only canonical copy. Run
  `nullbee resume ravel` or open <https://nullbee.com/p/ravel/book> before product, UI or policy work.
- **Commands, code maps and checks for this checkout:** the table at the top of [AGENTS.md](AGENTS.md), and its §4 checklist.
- **Choosing and running checks:** [ravel-verify](.agents/skills/ravel-verify/SKILL.md).

The four wrappers to know:

- `./scripts/ravel-doctor.sh` finds sources, text (`--search PATTERN DIR`) and JSON values (`--json FILE dotted.key`). Never
  call `rg` or `jq` in a bare shell, and never start Nix for a lookup.
- `./scripts/safe-build.sh` runs every local build: it takes the shared lock and bounds the jobs.
- `./scripts/run-offscreen.sh` runs Qt checks away from the live desktop. Never use `wtype`, `ydotool`, `xdotool` or
  `hyprctl sendshortcut` there.
- `./scripts/nullbee-safe.sh "<Your name>" …` writes to NullBee, the only tracker (never Linear). `--help` shows the syntax.
