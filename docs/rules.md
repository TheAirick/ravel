# Site rules (`rules.toml`)

Rules tell Ravel how to treat particular sites, folders and Spaces. Each rule says **which tabs**
it's about and **what to do** with them. Today a rule can set how a tab sleeps. Opening links in a
Space, rewriting addresses, choosing download folders and running a command are already read and
checked, and shown as **Later** in Settings; they start working when those features ship, with no
change to your file.

You write rules in a plain text file. Ravel reads it again every time you save, and never changes
it. There is no per-site rules editor on purpose: the file is the one place rules live, so it's
easy to keep in your dotfiles, share, or generate.

Review shared dotfiles like programs. Rules in `rules.d/*.toml`, `[actions]`, custom QML and
the `[rules]` editor can run code with your account's permissions. Check each host glob
carefully. A wildcard may include subdomains run by someone else.

## Where the file lives

- `~/.config/ravel/rules.toml` (to be exact, `$XDG_CONFIG_HOME/ravel/rules.toml`).
- Then every `~/.config/ravel/rules.d/*.toml` file, in file-name order (`10-work.toml` before
  `20-home.toml`). Files starting with `.` and files not ending in `.toml` are ignored. This is
  where a theme pack, a Nix home-manager module or your team can add rules without touching your
  own file.

The easiest start: open **Settings → Rules** and click **Create rules.toml**. Ravel writes a
starter file in which every example is commented out, and opens it in your editor. Remove the `# `
in front of a rule's lines to use it.

Symlinks are fine (home-manager links files into `/nix/store`).

## A first rule

```toml
version = 1

[[rule]]
name = "Chat stays reachable"
host = ["slack.com", "discord.com"]
sleep = "doze"
```

- `[[rule]]` starts a rule. Everything below it, until the next `[[rule]]`, belongs to it.
- `name` is optional. It is shown in Settings and in messages, so it's worth adding.
- `host` is a **match key**: this rule is about tabs on slack.com and discord.com (and their
  subdomains).
- `sleep` is an **action key**: those tabs doze instead of freezing, so messages keep arriving.

Save the file and the rule is live within a moment. Check it in **Settings → Rules**, or in a
terminal:

```sh
ravel rules check
ravel rules test https://app.slack.com/client
```

## Which tabs: match keys

Every match key in a rule must match. When a key has a list, any one item may match.

| Key | Value | Matches |
|---|---|---|
| `host` | text or list | The site. `"slack.com"` and `"*.slack.com"` both match slack.com and every subdomain (app.slack.com, …). `"*"` matches every site. |
| `url` | text or list | The full address. `*` stands for any run of characters, including `/`. Nothing else is special. Example: `"https://www.youtube.com/watch*"`. |
| `folder` | text or list | The tab's folder by name (upper or lower case doesn't matter), or any folder above it. `"*"` means "in any folder". |
| `space` | text or list | The tab's Space, by name or by its id. |
| `kind` | `"essential"`, `"pinned"`, `"today"` or a list | The kind of tab. Tabs in folders count as `"pinned"`. |
| `download` | list | *(Later)* File types for download rules: extensions like `"pdf"` or types like `"application/epub+zip"`. |

A rule needs at least one match key. A rule without one is skipped, so a typo can never apply to
every page by accident. If you really mean every site, write `host = "*"`.

Addresses are compared after a little tidying: the scheme and host are lowercased, the default port
(`:443`, `:80`) and the `#fragment` are dropped, and a bare host gets a `/`. So
`url = "https://example.com/*"` also matches `HTTPS://Example.com:443/page#top`.

International domains: write them the way the address bar sends them, in their `xn--` form
(`xn--bcher-kva.de`, not `bücher.de`).

## What to do: action keys

| Key | Works | Value | What it does |
|---|---|---|---|
| `sleep` | **now** | `"always-awake"`, `"doze"`, `"freeze"` or `"unload"` | How the tab sleeps when you're not using it. |
| `unload_after` | **now** | a time like `"15m"`, `"2h"`, `"1d"` (1 minute to 7 days) | With `sleep = "unload"`: how long to wait. Without it, the tab kind's usual time is used. |
| `open_in_space` | Later | a Space name or id | Links to the site opened from other apps open in that Space. |
| `rewrite` | Later | an address with `{scheme}`, `{host}`, `{path}`, `{query}`, `{fragment}` or `{url}` | Changes the address before the page loads, e.g. `"https://old.reddit.com{path}{query}"`. |
| `download_to` | Later | a folder, `~` allowed | Where matching downloads are saved. |
| `run` | Later | a command as a list, like `["notify-send", "--", "Saved", "{file}"]` | Runs a command when the event in `on` happens. See [Commands](#commands-run). |
| `on` | Later | `"page-loaded"`, `"tab-opened"`, `"tab-slept"`, `"tab-woke"` or `"download-finished"` | The event for `run`. Needed with `run`. |

**Later** actions are read and checked now: mistakes in them are reported, and Settings → Rules
shows them with a **Later** tag. They don't do anything yet.

### The sleep levels

- **Always awake**: never paused. For things that must stay live, like a dashboard on another
  screen.
- **Doze**: keeps running so messages and notifications arrive, with its memory squeezed.
- **Freeze**: paused until you come back. Never unloaded, so it never loses its place.
- **Unload**: frozen, then unloaded after a while to free memory. It reloads when you open it.

## Order: the first match wins

Ravel reads `rules.toml` from top to bottom, then each `rules.d/` file in name order. **For each
action, the first rule that matches and sets it wins.** So put specific rules first and general
ones last:

```toml
[[rule]]
name = "Work chat stays awake"
space = "Work"
host = "slack.com"
sleep = "always-awake"

[[rule]]
name = "Chat dozes everywhere else"
host = "slack.com"
sleep = "doze"
```

Different actions combine: one rule can set `sleep` and another `open_in_space` for the same site,
and both apply.

When a rule can never win because an earlier rule always matches first, Settings → Rules says
**Never applies: rule “…” wins** next to it, in orange.

### Rules and your other settings

A level you set on a tab itself (from the tab's menu) beats any rule. A rule beats everything
else: the folder's level, the notifications default, the tab kind's default and the global
default in **Settings → Performance**.

The tab's **Sleep** menu, its hover card and the table in Settings → Performance show the level a
rule gives and name the rule, like `Always awake · rule "Chat apps" (rules.toml:12)`. On a tab with
its own level, **Use default** names the rule the tab goes back to.

When you save a change that makes a tab's level looser (a frozen tab is now Always awake), it
applies at once. A stricter level waits for the tab's normal timers: saving the file never unloads
a batch of tabs at once.

## When something is wrong

Ravel is forgiving. Problems are skipped and reported with their line number; the rest of the file
keeps working.

| You wrote | What happens |
|---|---|
| A misspelled key, like `sleeep = "doze"` | That key is skipped, the rest of the rule works. The message suggests `sleep`. |
| A bad action value, like `sleep = "hibernate"` | That action is skipped, the rest of the rule works. |
| A bad match value, like `url = "https://[bad"` | The **whole rule** is skipped, because a rule matching only half of what you meant could apply too widely. |
| A rule with no match keys | The rule is skipped. |
| The same key twice in one rule | The first one is used, with a warning. |
| A syntax error (a missing `=`, a missing quote or `]`) | Ravel keeps using the **last good version** of that file until you fix it, and Settings shows a red banner with the line and column. A file that was broken from the start adds no rules. |
| `version = 2` | Ravel reads what it understands and warns once. |

Limits: files over 256 KiB, more than 1000 rules in all, more than 64 patterns in one key, or
patterns longer than 2048 characters: the extra parts are skipped with a warning. One file reports
at most 200 problems, then "...and N more problems in this file"; Settings → Rules lists the first
50 and `ravel rules check` lists them all.

Messages quote what you wrote. Control characters in it (an escape sequence typed as `\u001b`, for
example) are shown as `\u001b`, so a message can't change how your terminal looks.

You see the same messages in three places: Settings → Rules (click a problem to open the file at
that line), `ravel rules check`, and the system journal (`journalctl --user -g ravel.rules`). When a
saved file has a new problem, Ravel also shows one short notice; when it's fixed, another.

### What `rules.toml` supports

`rules.toml` uses a small, plain part of [TOML](https://toml.io): `[[rule]]` tables, `key = value`
lines, text in `"double"` or `'single'` quotes (with the usual `\"`, `\\`, `\n`, `\t`, `\uXXXX`
escapes in double quotes), whole numbers, `true`/`false`, lists in `[ ]` (over several lines, with
comments and a trailing comma if you like), and `#` comments. Multi-line text (`"""`), inline tables
(`{ ... }`), dotted keys (`a.b = 1`), dates and decimal numbers aren't supported, and are reported
as an error on their line.

Two places differ from TOML on purpose or follow it strictly:

- **A key set twice is a warning, not an error.** TOML calls `sleep` set twice in one rule (or
  `version` set twice, or `[rule]` next to `[[rule]]`) an error. Ravel uses the first one and warns,
  so one slip doesn't switch off the whole file.
- **Comments are plain text.** As in TOML, a comment can't contain control characters other than
  tab (a stray carriage return included); that is reported as an error on its line.

A byte order mark at the very start of the file is ignored. Anywhere else, including a second one
at the start, `U+FEFF` is an ordinary character, so a table header with that invisible mark typed
inside it is an error, as in TOML.

## Settings → Rules

**Settings → Rules** (under Advanced) shows:

- **Files**: each rules file, how many rules and problems it has, and when it was last reloaded,
  with **Open in editor** and a button to copy the path.
- **Problems**: every warning, with its line. Click one to open the file there.
- **Rules**: every rule in order, with what it matches, what it does, and how many open tabs it
  decides. Click a rule to open the file at its line. Later actions are tagged **Later**.
- **Test a link**: paste an address to see which rule decides each action, with its file and line.

To change a rule, edit the file. The page updates when you save.

### Choosing the editor

By default Ravel opens the file with your desktop's default app for `.toml` files. To open it at
the exact line in your editor, set the command in `config.toml`:

```toml
[rules]
editor = ["code", "--goto", "--", "{file}:{line}"]
# editor = ["kitty", "-e", "nvim", "+{line}", "--", "{file}"]
# editor = ["gnome-text-editor", "+{line}", "--", "{file}"]
```

`{file}` and `{line}` are filled in. The command runs directly, never through a shell.

## Switches in `config.toml`

```toml
[rules]
enabled = true      # false = ignore rules.toml and rules.d completely
allow_run = false   # allow `run` commands (when they ship; also needs [automation] enabled = true)
editor = []         # the command Settings uses to open the file (see above)
```

These live in `config.toml`, never in the rules file, so a rules file can't turn on its own powers.

Write them as a `[rules]` table, as above. The browser's `config.toml` reader doesn't yet understand
the other TOML spellings (`rules = { enabled = false }` or a top-level `rules.enabled = false`),
while `ravel rules` does, so with those spellings the command line says rules are off while the
browser still applies them. The new config reader fixes this for every section.

## The command line

Both commands read the files directly, so they work whether or not Ravel is running, and with
automation off.

```sh
ravel rules check
# rules.toml: 9 rules · 2 problems
#   line 18: unknown key "sleeep" in rule "Chat apps", skipped. Did you mean "sleep"?
#   line 29: unload_after = "90" needs a unit, like "90m". That setting was skipped; the rule still applies.
#   line 14: rule "Chat apps" never applies for sleep: rule "Chat stays reachable" (rules.toml:4) always matches first.

ravel rules test https://app.slack.com/client --space Work --kind pinned
# sleep          doze         rule "Chat stays reachable" (rules.toml:8)
# open_in_space  Work         rule "Slack links open in Work" (rules.toml:36)  [later]
# rewrite        —            no rule matches
# ...
```

- `ravel rules check` exits with 0 when everything is fine or there are only warnings, and 1 when
  a file can't be read (a syntax error or a permissions problem), so you can use it in scripts and
  before committing your dotfiles.
- `ravel rules test <link>` takes `--space`, `--folder` (repeat it for parent folders, nearest
  first), `--kind essential|pinned|today` and `--download pdf` to describe the tab.
- Both take `--file <path>` to read only that file, and `--json` for machine-readable output.
- They read the `rules.toml` next to your `config.toml` (`--config` changes both).

The browser takes `ravel-shell --rules <file>` to read rules only from that file, which is handy
for trying a file out. Temporary windows (`--temporary-profile`, `RAVEL_NO_SESSION=1`) read no
rules unless `--rules` is given.

## Commands (`run`)

`run` is **Later**: Ravel reads and checks `run` rules today but never runs them. When it ships, a
command will only run when all of these hold:

1. `[automation] enabled = true` in `config.toml` (the master switch for local scripts),
2. `[rules] allow_run = true` in `config.toml`,
3. the tab's Space doesn't have automation turned Off,
4. the rules file can't be changed by other users (it isn't writable by group or others, and it's
   owned by you or root; files in `/nix/store` are fine), and
5. you said yes once to that exact command. The first time a new or changed command would run,
   Ravel asks: “rules.toml wants to run `notify-send` when downloads finish. Allow?” Your answer is
   stored in `~/.local/state/ravel/rule-approvals.json`, never in the rules file, so a file dropped
   into `rules.d/` can't approve itself. Changing even one character of the command asks again,
   and so does the same command in another file. Review the event and all matching
   conditions before approving. A change to the host or another condition alone may
   reuse an existing approval.

Settings → Rules shows what is still missing for each `run` rule (for example “needs [rules]
allow_run”).

Commands are given as a list (`["notify-send", "--", "Saved", "{file}"]`) and never go through a shell.

## A full example

This is the starter file with every rule turned on.

```toml
version = 1

# Chat and mail keep running so messages and notifications arrive.
[[rule]]
name = "Chat stays reachable"
host = ["slack.com", "discord.com", "app.element.io", "mail.proton.me"]
sleep = "doze"

# A video page should never lose its place, and should wake instantly.
[[rule]]
name = "YouTube watch pages"
url = "https://www.youtube.com/watch*"
sleep = "freeze"

# Shopping tabs are cheap to reload.
[[rule]]
name = "Shopping goes quickly"
folder = "Shopping"
sleep = "unload"
unload_after = "15m"

# The Grafana board on my second monitor must stay live.
[[rule]]
name = "Wall dashboard"
space = "Work"
host = "grafana.example.internal"
sleep = "always-awake"

# ---------- Later: checked now, applied when each feature ships ----------

# Slack links from other apps open in the Work Space.
[[rule]]
name = "Slack links open in Work"
host = "*.slack.com"
open_in_space = "Work"

# Prefer old Reddit.
[[rule]]
name = "Old Reddit"
url = ["https://reddit.com/*", "https://www.reddit.com/*"]
rewrite = "https://old.reddit.com{path}{query}"

# Papers go to one folder.
[[rule]]
name = "Papers"
host = "*"
download = ["pdf"]
download_to = "~/Documents/Papers"

# Tell me when a paper lands (needs [rules] allow_run = true in config.toml).
[[rule]]
name = "Paper notification"
host = "*"
download = ["pdf"]
on = "download-finished"
run = ["notify-send", "--", "Saved paper", "{file}"]
```

### More ideas

```toml
# Everything in my Research Space stays frozen rather than unloading.
[[rule]]
space = "Research"
sleep = "freeze"

# Essentials doze instead of freezing.
[[rule]]
kind = "essential"
sleep = "doze"

# Docs sites unload after an hour, except the one I keep open all day.
[[rule]]
name = "My team's docs"
url = "https://docs.example.com/team/*"
sleep = "always-awake"

[[rule]]
name = "Other docs"
host = ["docs.example.com", "developer.mozilla.org"]
sleep = "unload"
unload_after = "1h"
```
