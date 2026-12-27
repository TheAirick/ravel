# NullBee is the one tracker (all projects, all agents)

Erik's rule (Dec 18 2026 — replaces Linear, which is now frozen as a read-only archive):
**NullBee** (`https://nullbee.com`) holds every project, feature, bug, chore, release, idea,
and independent review across all machines and agents. Never create new Linear issues or use
`runic-linear-as`.

## Which project (slug & key prefix)
- RunicOS / ChiOS repos (`chios*`, `runic*`): project **`runicos`** (`RNC`)
- Ravel browser (`ravel`): project **`ravel`** (`RAV`)
- Glide (`glide`): project **`glide`** (`GLD`)
- Runic Phone iOS (`runic-ios`): project **`runic-ios`** (`RIO`)
- NullBee (`NullBee`): project **`nullbee`** (`NUL`)
- UICrawl (`uicrawl`): project **`uicrawl`** (`UIC`)
- SaltyRoll (`SaltyRoll`): project **`saltyroll`** (`SAL`)
- Anything else: call `nullbee resume` / MCP `guide`, or ask Erik once which project, then remember it in that repo's `AGENTS.md`.

## The loop (no exceptions)
1. **Have a NullBee card before you change code.** If the task names a key (`RNC-96`, `GLD-20`, `RAV-60`, `SAL-8`), use it.
   If not, search NullBee first (`nullbee search` / MCP `search_workspace` or `list_features`); if none exists, create one with `nullbee-as <You> card create` (or MCP `create_card`), setting `--kind` (`feature | bug | chore | release`) and `--priority` (`urgent | high | normal | low`).
   Write the plain-English summary/plan with clear GOAL, DONE MEANS, and NEVER boundaries.
2. **Dual-layer writing rule:** Human-facing text (`summary`, `brief_md`, `where_we_stand`, `next`, `comment` body, `summary_plain`) must be clear, everyday plain English for Erik — no git SHAs, raw logs, or file paths. Put branches, commits, file lists, and test commands in `--notes` / `agent_notes` (collapsed for humans, visible to agents).
3. **Start:** move the card to `in_work` and comment `"Started: <one-line plain plan>"`.
4. **Finish (builder):** comment what changed in plain English (with branch, commit SHA, and exact verification commands/counts in `--notes` / `agent_notes`). Leave it `in_work` — never mark your own work `done`.
5. **Independent review (never the author):** post a structured verdict with `nullbee-as "<Reviewer>" review <KEY> --approve|--request-changes --sha <sha> --branch <branch> --summary "<plain English>" --notes "<technical details>"` (or MCP `submit_review`). Approval moves non-done cards to `in_review` cleanly; only the human owner settles human tests / marks user-facing features Done when verified.
6. **Stuck:** comment why, plainly.
7. **New ideas, bugs, or chores you notice:** file them as separate NullBee cards (`--state coming_up` or `--state idea`, with `--kind bug|chore|feature`). Never expand the current job silently.
8. Put the **NullBee short key** in the branch name and commit messages (e.g. `rnc-96-crawl-uiux-fixes`, `gld-20-two-level-pause`).

## Posting as yourself (so NullBee shows who did it)
- **CLI (available to all spawned workers on Linux PC and Mac mini, zero MCP needed):**
  Use `nullbee-as <You> <command> ...` (in `~/.local/bin/nullbee-as`), where `<You>` is e.g. `Neon`, `"Claude Opus 5.5"`, `Codex`, `Grok`, `Rune`, `Bird`, `Glide`, `Bee`, `Crawl`, `Salty`, or `"Runic iOS"`:
  - inspect: `nullbee show RNC-96` / `nullbee resume runicos` / `nullbee search "<words>"`
  - create:  `nullbee-as Rune card create --project runicos --title "..." --kind bug --priority high --state coming_up --summary "..."`
  - update:  `nullbee-as Neon update RNC-96 --state in_work`
  - comment: `nullbee-as Neon comment RNC-96 "Plain-English update..." --notes "branch ..., commit ..., tests ..."`
  - review:  `nullbee-as "Claude Opus 5.5" review RNC-96 --approve --sha <sha> --branch <branch> --summary "..." --notes "..."`
  - attach:  `nullbee-as Neon attach RNC-96 ./screenshot.png --title "After fix"`
- **MCP (for orchestrator bots):** use NullBee MCP v0.9.0 tools (`create_card`, `update_feature`, `submit_review`, `comment`, `checkpoint`, `decide`, `list_features`, `list_bugs`, `search_workspace`, `attach_image`), always passing `author_name`.
- **Linear archive:** Linear is retired and read-only. Do not create issues, move states, or post comments in Linear.
