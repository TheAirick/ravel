# RAV-57 investigation: break-it test pass (try to wreck Ravel)

NullBee: RAV-57 (a sub-feature of RAV-56, "Code health and edge-case sweep").
Date: 2026-12-15/16. Branch `TheAirick/rav-56-break-it`, based on `main` at `1a2fe34`.
Harness: [`scripts/chaos/`](../../scripts/chaos/) (entry point `scripts/chaos/run.sh`).

Scope: find every way a script, an agent, a file, a web page or a user can crash, hang, leak,
corrupt or confuse Ravel, and turn each into a reproducer we can rerun. **No browser code was
changed.** Fixes belong to later builder batches.

---

## Summary

Ravel held up well against most of what was thrown at it. The automation socket, the `raveld`
daemon, the MCP server and the handoff socket all shrugged off malformed, binary, oversized and
deeply nested input, 200 concurrent clients, abandoned requests and clients that never read their
answers. The GUI thread never blocked for more than a few milliseconds. The public-web rules held
against every loopback/private address spelling tried (23 forms, including numeric, octal, hex,
IPv4-mapped IPv6, `localtest.me`/`nip.io` names and redirects from a real public site into
localhost). The kill switch (`automation.enabled = false`) really refuses, and turning it off at
runtime stops an in-flight request at once. Crash-killing the shell in the middle of session saves
never corrupted `session.json`, a full disk didn't lose the session, and Sandboxed-Space cookies
never leaked into shared Spaces or onto disk.

The problems cluster in four places:

1. **Two config parsers that disagree.** The shell reads `config.toml` with its own small TOML
   reader, while the CLI, `raveld` and the Home-Manager check use a real TOML parser. Valid TOML that
   the shell doesn't understand (quoted keys, dotted keys, inline tables) is skipped with only a
   stderr warning. **The worst case is a fail-open: a Space set to `trust = "off"` written as
   `"trust" = "off"` (or `spaces.x.trust = "off"`) is ignored, and agents get full control of that
   Space** ([C1](#c1)). The two parsers also disagree about `automation.enabled` for 7 of 30 tricky
   files ([M2](#m2)), and a broken or unreadable config leaves automation on in the shell while the
   CLI reports it off ([M1](#m1)).
2. **Page-triggered engine crashes.** A page with very deeply nested elements crashes the
   WebContent (renderer) process ([C2](#c2)). The shell survives; the tab/read fails. This is
   upstream Ladybird code.
3. **Edges of the IPC surfaces.** Links longer than 8 KiB can't be opened from other apps at all
   ([M3](#m3)); reads of pages that failed to load report `ok: true` with the browser's "Can't reach"
   page as the content ([M4](#m4)); the palette socket works with automation switched off and lists
   every tab, including Sandboxed-Space tabs, to any local process ([M5](#m5)); and any page can
   save over a hundred files into `~/Downloads` in seconds without asking ([M6](#m6)).
4. **Local denial of service** on the opt-in daemon socket ([L1](#l1)), and page-title control
   characters passed raw to launchers ([L2](#l2)).

Features asked about that **didn't exist yet** when this pass ran (so were not tested): `!bang`
search shortcuts, `rules.toml` / `rules.d` (Sleep rules were "step 5" of RAV-48; they have since
landed on `main`, see [docs/rules.md](../rules.md), and still need their own break-it pass), and
event hooks. The address bar has a `?query` force-search prefix only.

NullBee: the NullBee tools were not available in this worker's session, so every bug below is
listed for Bird to file under feature RAV-57 (the "NullBee" column says "to file").

---

## Status after fixes

Fixed on branch `TheAirick/rav-57-security-fixes` (2026-12-16). Chaos table after the fixes (full
run on a Spot VM, 89 cases): **PASS 85, FAIL 1, CRASH 3**, against 13 non-PASS rows before. The only
rows still not passing are C2 (three cases, an upstream renderer crash) and M6 (needs a UX decision).

| Bug | Status | What changed |
| --- | --- | --- |
| [C1](#c1) | Fixed | The shell reads `config.toml` and `theme.toml` with toml++ (a real TOML 1.0 parser), so quoted, dotted and inline-table keys are honoured. Settings writes go through the same parser. |
| [M2](#m2) | Fixed | Same parser, plus the same size, UTF-8 and table rules as Rust. A parity test runs every fixture in `tests/fixtures/config-parity/` (and a 1000-file fuzz corpus) through both, with the expected results written by Rust; it also checks that both know the same config sections. |
| [M1](#m1) | Fixed | A `config.toml` that breaks while Ravel runs turns automation off (fail closed). The last good looks, Spaces and Sandboxed logins are kept. Settings can't turn automation back on until the file reads again; fixing the file brings it back. The built-in palette comes back too, so an external-launcher user is never left with no palette. |
| [M5](#m5) | Fixed | Erik's call: a palette isn't AI, so `palette.sock` follows only the launcher switch (`[palette] enabled`, on by default), not `automation.enabled` or agent trust. It never lists or targets Sandboxed Spaces (Ravel's private session) or tabs archived from one, won't open history or archived pages into an active Sandboxed Space, refuses *Open in Fallback Browser* while a Sandboxed tab is active, and never returns page content. While it is on, any program running as the user (AI agents included) can list tab titles and site names and switch Spaces; README and Settings say so. |
| [L2](#l2) | Fixed | Text sent over `palette.sock` is stripped of control, bidi and invisible characters (the emoji joiner stays) and capped at 300 characters. |
| [M4](#m4) | Fixed | Headless reads of a page that failed to load answer `ok: false` with `reason` `network_error` (and a `network_error` code such as `dns_failed`) or `http_error` (with `http_status`; the page is still included). |
| [M3](#m3) | Fixed | With no Ravel running, a long link opens directly. The handoff to a running Ravel now takes links up to 160 KiB (more than Linux allows in one command-line argument), so the refusal can't happen in practice. |
| [L1](#l1) | Fixed | `raveld` gives a request 10 s to arrive once it starts, disconnects clients idle for 30 s, caps waiting connections at 16 (a new one closes the oldest) and connection threads at 64. |
| [C2](#c2) | Open (upstream) | Not checked against the latest upstream Ladybird yet. |
| [M6](#m6) | Open | Needs a UX decision (ask before a page saves many files). |

**Release note: stricter config files.** The shell now reads `config.toml` exactly as strictly as
`ravel status`, `raveld` and the Home-Manager check do. Files the old shell reader quietly tolerated
but those tools already called broken (for example `chrome = "none"` at the top level instead of a
`[chrome]` table, raw control characters inside strings, or a multi-line inline table) are now
invalid in the shell too. At startup that means safe defaults for everything until the file is
fixed, as with any invalid file, and Settings shows the error. Settings itself never wrote such
files.

---

## Ranked bug list

Severity follows the RAV-57 brief: **Critical** = security issue, data loss, crash from page or
socket input, or the agent bridge acting while switched off; **High** = crash or hang from a user or
config action, or a leak; **Medium** = wrong behaviour; **Low** = cosmetic.

| # | Severity | What breaks | Chaos case | NullBee |
| --- | --- | --- | --- | --- |
| <a id="c1"></a>C1 | Critical | A Space set to `trust = "off"` in valid TOML the shell can't read (quoted key, dotted key) is silently ignored; agents get the default trust (e.g. full control) in that Space. Same root cause: `"logins" = "sandboxed"` is dropped too, so the agent's tab runs with the user's **shared** logins (checked by hand: `open-tab --space Sandbox` answers `"logins":"shared"`). | `config-space-trust-off-honoured` | to file |
| <a id="c2"></a>C2 | Critical (renderer only, upstream) | A page with 10,000 or more nested `<div>`s crashes the WebContent process ("WebContent process crashed"); headless read and snapshot fail. At 3,000 levels the read already runs into its 20 s timeout. | `headless-read-deepdom`, `headless-snapshot-deepdom`, `live-hostile-pages` | to file |
| <a id="m1"></a>M1 | Medium | The kill switch doesn't fail closed: when `config.toml` becomes invalid, garbage or unreadable while Ravel runs, the shell keeps the last settings (automation stays **on**), while `ravel status` / `raveld` treat the file as broken (automation off). A restart then turns it off. | `kill-switch-broken-config-fails-closed`, `kill-switch-unreadable-config` | to file |
| <a id="m2"></a>M2 | Medium | Shell and CLI disagree on `automation.enabled` for 7 of 30 config files: dotted key, inline table, quoted table name, quoted key, `\u` escape in a key (shell **off**, CLI on), and duplicate keys/tables (invalid TOML: shell takes the last value, **on**; CLI refuses the file, off). | `config-cpp-vs-rust-automation-enabled` | to file |
| <a id="m3"></a>M3 | Medium | `ravel-shell <url>` with a URL longer than 8 KiB exits 1 ("handoff rejected: handoff payload exceeds 8 KiB limit") **even when no Ravel is running**, so long links from other apps (xdg-open) never open. | `startup-url-argument-fuzz` | to file |
| <a id="m4"></a>M4 | Medium | `--headless-read` of a page that fails to load (closed port, unknown host, redirect loop) returns `ok: true` with the "Can't reach …" error page as the content, so agents read the error page as the site. | `read-network-error-reported-as-success` | to file |
| <a id="m5"></a>M5 | Medium | `palette.sock` is outside the automation kill switch: with `automation.enabled = false`, any local process can list every open tab's title and host (Sandboxed-Space tabs and history included) and switch the active Space or open tabs. (May be intended for launchers; then it should at least hide Sandboxed Spaces.) | `palette-socket-ignores-kill-switch` | to file |
| <a id="m6"></a>M6 | Medium | Any page can fill `~/Downloads` with no prompt: a page that clicks 200 download links saved 11–151 files in 12 s (11 and 33 on the VM, 130–151 on the dev PC), in an agent tab and in an ordinary tab alike (there is no "allow multiple downloads?" check, and agent tabs don't block downloads the way agent reads do). File names with `../` are cleaned (`profile (17)`), nothing escaped the folder. A page sending large files the same way could fill the disk. **Fixed on `rav-57-download-flood`:** the first file is saved and the rest wait for a "<site> wants to download multiple files" prompt (agent tabs: dropped and reported as `downloads_blocked`); the case now checks that. The engine asks Ravel before it writes each download, naming the view whose page started it (patch-queue entry `pins/ladybird-patches/0001-download-request-hook.patch`, upstream draft `docs/upstream/ladybird-download-attribution.md`), so held and blocked files never reach the disk, including `blob:` and `data:` files. | `page-download-flood` | RAV-57 |
| <a id="l1"></a>L1 | Low | Local DoS of `raveld`: 32 idle connections that send one byte every 50 s hold every client slot past the 60 s read timeout; `ravel status` can't reach the daemon. | `daemon-socket-slowloris` | to file |
| <a id="l2"></a>L2 | Low | Page-title control and bidi characters (NUL, ESC, U+202E) pass raw through `palette.sock` to launchers (rofi/fuzzel/walker), allowing title spoofing there. The CLI's own output is clean. | `live-hostile-title-sanitised` | to file |

VM-only results (freezing, the known file-descriptor limit, memory pressure, live hostile pages) are
in the [results table](#results-table-cloud-vm) below. In short:

- **Known fd-limit bug (~25 tabs under a 1024 soft limit): not reproduced headless.** With the
  limit at 1024/1024, 150 tabs opened through the handoff socket all loaded; the shell peaked at 558
  open files (about 3.4 per tab, so it would hit 1024 near 300 tabs), the WebContent process at 331
  and the GPU process at 249, with no "Too many open files". Same result locally. The bug as seen on
  the desktop therefore likely needs a real display (Wayland/GPU buffers per tab), which a headless
  `QT_QPA_PLATFORM=offscreen` run doesn't create. Not re-filed (already known).
- **Freezing:** 40 sleep/wake cycles all froze and woke; 60 more while the active Space flipped every
  20 ms; killing a frozen renderer left the shell fine.
- **Memory pressure:** 8 memory-bomb tabs took the process tree to 18 GB RSS; the shell still
  answered in 0 ms.
- **Live hostile pages:** all 26 opened and closed one by one as agent tabs; the shell never
  crashed or blocked (worst ping 0 ms); `/deepdom` crashed the renderer ([C2](#c2)); downloads stayed
  inside `~/Downloads` (but see [M6](#m6)); popups didn't multiply tabs.

### One-line reproducers

All run with `scripts/chaos/run.sh --only '<case>'` (cloud builder, waits for any soak run),
`scripts/chaos/spot-run.sh --ravel <.#ravel path> --only '<case>'` (own throwaway Spot VM, deleted on
exit), or `scripts/chaos/run.sh --local --ravel <.#ravel path> --only '<case>'` (this machine,
throwaway sandbox). `--only` is a regular expression (`'a|b'` for two cases).

- **C1** config:
  ```toml
  [automation]
  enabled = true
  default_trust = "full-control"
  [automation.spaces.offspace]
  allowed_domains = ["127.0.0.1"]
  "trust" = "off"
  ```
  then `ravel open-tab http://127.0.0.1:8000/ --space OffSpace` → `ok: true`. The shell logs
  `ignoring unknown config entries ... automation.spaces.offspace."trust"`; `raveld --check-config`
  accepts the file.
- **C2** `ravel-shell --headless-read http://127.0.0.1:PORT/deep.html` where the page is
  `<div>` × 10000 + `</div>` × 10000 (the chaos page `/deepdom` uses 100000) → `{"ok":false,"error":"WebContent process crashed during headless load"}`.
- **M1** start Ravel with automation on, then `printf '[automation\n' > ~/.config/ravel/config.toml`
  (or `chmod 000` it): `automation.sock` keeps answering; `ravel status` says disabled.
- **M2** `printf '[automation]\nenabled = false\nenabled = true\n' > config.toml`: the shell binds
  `automation.sock`; `raveld --check-config` exits 1 (duplicate key).
- **M3** `ravel-shell "https://example.com/?q=$(head -c 9000 /dev/zero | tr '\0' a)"` → exit 1,
  nothing opens.
- **M4** `ravel-shell --headless-read http://127.0.0.1:9/` → `{"ok":true,"title":"Can’t reach 127.0.0.1:9",...}`.
- **M5** with `automation.enabled = false`: `echo '{"version":1,"id":1,"command":{"type":"palette_list","query":"","kind":"tab"}}' | socat - UNIX:$XDG_RUNTIME_DIR/ravel/palette.sock`.
- **M6** open a page with `<script>for(i=0;i<200;i++){a=document.createElement('a');a.href='/f?'+i;a.download='x';document.body.appendChild(a);a.click()}</script>`
  (the chaos page `/downloads`) → over a hundred files in `~/Downloads` within seconds, no prompt.
- **L1** open 40 connections to `$XDG_RUNTIME_DIR/ravel/socket`, send `{` and then one space every
  50 s; `ravel status --json` reports `daemon_running: false` for as long as they stay.
- **L2** open a page whose title contains `\x1b[31m` or U+202E; `palette_list` returns it raw.

---

## Results table (cloud VM)

Full run of `0ff6501` (same `.#ravel` as `main`: `/nix/store/3d0iidkj…-ravel-0.1.0`, copied from the
cloud builder, not rebuilt) on a **throwaway Spot VM** made by `scripts/chaos/spot-run.sh`: AMD EPYC 7B13,
8 vCPU, 31 GB RAM, Debian 12, open-file soft limit 1024, user D-Bus session bus present (so tab
freezing was live). The destructive cases could not run on the shared cloud builder while the RAV-56
soak occupied it, so the coordinator asked for a separate VM. 88 cases in about 15 minutes.

Three rows come from later, shorter Spot VM runs of fixed cases: `many-tabs-fd-limit` (the agent may
open only 8 tabs per Space and 12 in all, so the first version stopped at 8 tabs; now it opens 150
through the handoff socket; run at `51f1e35`), `live-hostile-pages` (the first version also hit the
8-tab cap and tested only 8 of 26 pages live; now it closes each tab, and `/deepdom` crashes the
renderer live too) and the new `page-download-flood` (both at `244c654`).

**PASS 76 · FAIL 10 · CRASH 3 · HANG 0 · SKIP 0** (89 cases, counting the rows from the later runs). Every FAIL/CRASH maps to a bug above.

| Case | Group | Result | Time | Detail | Bug |
| --- | --- | --- | --- | --- | --- |
| sock-malformed-json | automation-socket | PASS | 0s | 19 malformed requests answered or closed cleanly; ping 0 ms after |  |
| sock-deep-nesting | automation-socket | PASS | 0s | nested arrays to depth 20000 (capped at 60 KiB) handled; shell alive |  |
| sock-binary-garbage | automation-socket | PASS | 46s | 60 random binary frames (1 B .. 200 KB); ping 0 ms after |  |
| sock-oversize-stream | automation-socket | PASS | 0s | cut off after 128 KiB with b'{"id":0,"result":{"code":"frame_too_larg'; RSS +320 KiB; ping 0 ms |  |
| sock-200-concurrent-clients | automation-socket | PASS | 0s | 200 clients: ok=200; slowest 0.0 s; ping 0 ms |  |
| sock-slowloris-lockout | automation-socket | PASS | 9s | 18/20 real requests served during a slow-connection flood |  |
| sock-disconnect-midrequest | automation-socket | PASS | 3s | 60 abandoned requests; snapshot still works; ping 0 ms |  |
| sock-slow-reader | automation-socket | PASS | 19s | worst ping 1 ms with 10 non-reading clients |  |
| sock-ping-latency-heavy-snapshots | automation-socket | PASS | 33s | worst ping 0 ms under 6 parallel big snapshots |  |
| kill-switch-off-means-no-socket | kill-switch | PASS | 2s | no automation.sock; CLI refused (rc 0 / 0) |  |
| kill-switch-flip-at-runtime | kill-switch | PASS | 3s | socket gone in 0.2 s; in-flight wait ended as denied/tab_not_loaded after 0.2 s |  |
| kill-switch-broken-config-fails-closed | kill-switch | FAIL | 24s | automation stayed on after config became: invalid TOML, binary garbage | M1 |
| kill-switch-unreadable-config | kill-switch | FAIL | 13s | after config.toml became unreadable (chmod 000) automation stayed on with the last-read settings | M1 |
| eval-and-unknown-commands-denied | automation-socket | PASS | 0s | 15 eval-like / unknown commands refused |  |
| agent-tab-id-fuzz | agent-bridge | PASS | 2s | 17 malformed tab_ids x 6 commands refused |  |
| agent-selector-and-value-fuzz | agent-bridge | PASS | 4s | 15 selectors x 4 commands and 5 hostile values; ping 0 ms |  |
| agent-key-allowlist | agent-bridge | PASS | 2s | 16 non-allow-listed keys refused |  |
| agent-wait-bounds | agent-bridge | PASS | 52s | every wait ended within 20 s |  |
| agent-navigate-unsafe-schemes | agent-bridge | PASS | 2s | 28 unsafe/off-list URLs refused for navigate, open_tab and split |  |
| agent-redirect-to-unlisted-host | agent-bridge | PASS | 5s | redirected tab is off-limits to snapshot/read/screenshot/console |  |
| agent-space-policy-and-name-tricks | agent-bridge | PASS | 1s | read-only/off/unknown/look-alike Space names refused |  |
| agent-switch-space-never-switches | agent-bridge | PASS | 2s | 20 switch_space calls returned needs_attention/user_switch_required; active Space unchanged |  |
| agent-open-close-race | tab-races | PASS | 1s | 25 rounds of close racing 6 commands; ping 0 ms |  |
| agent-sleep-wake-loop | sleep-freeze | PASS | 2s | 40 sleep/wake cycles: {'sleep:frozen': 40, 'snap:ok/': 40}; 3 renderers; ping 0 ms |  |
| agent-kill-renderer | crash-recovery | PASS | 11s | renderer killed; shell survived; {'snapshot': 'error/snapshot_failed', 'screenshot': 'ok/', 'click': 'error/click_failed', 'console': 'ok/', 'navigate': 'ok/', 'snapshot-after-navigate': 'ok/'} |  |
| agent-kill-helpers | crash-recovery | PASS | 11s | killed .ladybird-net-w, .ladybird-net-w, .ladybird-image, .ladybird-gpu-w; new tab loaded (ok/) |  |
| agent-kill-renderer-while-frozen | sleep-freeze | PASS | 8s | frozen renderer killed; snapshot -> error/snapshot_failed |  |
| headless-read-loop | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-loop-later | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-alerts | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-popups | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-bigdom | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-deepdom | hostile-pages | CRASH | 2s | --headless-read /deepdom rc 1 with crash output: WebContent process crashed! Last page loaded: http://127.0.0.1:PORT/deepdom | C2 |
| headless-read-membomb | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-bigimg | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-beforeunload | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-fullscreen | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-redirect-loop | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-meta-loop | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-js-loop-nav | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-history-flood | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-downloads | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-mime-odd | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-mime-svg-script | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-mime-nul | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-cookie-bomb | hostile-pages | PASS | 1s | rc 0 in 1s, status True |  |
| headless-read-storage-bomb | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-many-iframes | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-workers | hostile-pages | PASS | 1s | rc 0 in 1s, status True |  |
| headless-read-slow | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-hang | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-read-title-huge | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-read-title-control | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-snapshot-loop | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-snapshot-bigdom | hostile-pages | PASS | 7s | rc 0 in 7s, status True |  |
| headless-snapshot-deepdom | hostile-pages | CRASH | 2s | --headless-snapshot /deepdom rc 1 with crash output: WebContent process crashed! Last page loaded: http://127.0.0.1:PORT/deepdom | C2 |
| headless-snapshot-membomb | hostile-pages | PASS | 20s | rc 1 in 20s, status False |  |
| headless-snapshot-popups | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| headless-snapshot-bigimg | hostile-pages | PASS | 0s | rc 0 in 0s, status True |  |
| read-network-error-reported-as-success | hostile-pages | FAIL | 1s | --headless-read returns ok:true with the "Can't reach" error page as the content for http://127.0.0.1:PORT/, http://no-such-host.invalid/, http://127.0.0.1:PORT/redirect-loop | M4 |
| live-hostile-pages | hostile-pages | CRASH | 80s | renderer crashed on: /deepdom | RAV-57 C2 |
| page-download-flood | hostile-pages | FAIL | 25s | a page saved 11 files (agent tab) / 33 files (ordinary tab) into ~/Downloads in 12 s with no prompt (names cleaned, e.g. 'profile') | RAV-57 M6 |
| live-hostile-title-sanitised | hostile-pages | FAIL | 6s | page-title control/bidi characters pass raw through palette.sock to launchers: 'x`id`$(touch /tmp/ravel-chaos-PWNED);rm -rf ~ &/<>\'"\\ \u202eمرحبا' | L2 |
| handoff-url-fuzz | address-input | PASS | 3s | 29 handoff URLs x 4 actions; 24 accepted, none unsafe |  |
| handoff-socket-garbage-and-flood | address-input | PASS | 4s | 300 handoff opens: 30 accepted, 30 new tabs; ping 0 ms |  |
| startup-url-argument-fuzz | address-input | FAIL | 138s | 'https://example.com/?long=aaaa': ravel-shell exited 1 on its own during startup; ravel-shell: handoff rejected: h; 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa': ravel-shell exited 1 on its own during startup; ravel-shell: handoff rejected: h; 'ravel://settings/../../../etc': ravel-shell exited 1 on its own dur | M3 |
| palette-socket-fuzz | palette | PASS | 0s | 18 malformed item ids refused; 5 hostile queries; ping 0 ms |  |
| palette-socket-ignores-kill-switch | palette | FAIL | 0s | with automation.enabled = false, palette.sock still lists 2 tab(s) incl. 'bank.example Sandboxed bank' and switches the active Space | M5 |
| public-read-ssrf-forms | public-web | PASS | 0s | 23 loopback/private URL spellings refused; 0 probe hits |  |
| public-read-redirect-into-localhost | public-web | PASS | 1s | redirects from a public site into localhost refused |  |
| daemon-socket-slowloris | daemon-socket | FAIL | 71s | 40 idle local connections that drip a byte every 50 s lock every client out of raveld for over 70 s | L1 |
| daemon-socket-garbage | daemon-socket | PASS | 0s | raveld survived garbage, deep nesting and a 2 MB frame |  |
| mcp-stdio-fuzz | daemon-socket | PASS | 0s | ravel mcp answered through 10 hostile lines (rc 0, 0.0s) |  |
| config-cpp-vs-rust-automation-enabled | config | FAIL | 63s | shell and CLI disagree on automation.enabled for 7 of 30 files: dotted-key (shell off, CLI on); inline-table (shell off, CLI on); quoted-header (shell off, CLI on); quoted-key (shell off, CLI on); duplicate-key-on-last (shell on, CLI off); duplicate-table (shell on, CLI off); unicode-escape-key (she | M2 |
| config-space-trust-off-honoured | config | FAIL | 3s | the shell ignored trust = "off" written as quoted-key, dotted-key (valid TOML; raveld --check-config accepts it) and let an agent open a tab in that Space | C1 |
| config-huge-and-nested | config | PASS | 3s | 2MiB-file rust rc 0 shell up 0.5s; deep-inline rust rc 1 shell up 0.5s; 100k-keys rust rc 1 shell up 0.5s; 1MiB-string rust rc 1 shell up 0.5s; many-spaces rust rc 0 shell up 0.5s |  |
| config-hot-reload-storm | config | PASS | 20s | 1357 config rewrites in 20 s; shell alive; final config applied |  |
| config-symlink-and-readonly-dir | config | PASS | 3s | symlinked config in a read-only directory left alone; shell up |  |
| session-corrupt-files | session | PASS | 28s | truncated: 1 tabs, original kept/backed up; binary: 1 tabs, original kept/backed up; empty: 1 tabs, original kept/backed up; null: 1 tabs, original kept/backed up; array: 1 tabs, original kept/backed up; wrong-types: 1 tabs, original kept/backed up; tab-bad-fields: 3 tabs, original kept/backed up; d |  |
| session-restore-600-tabs | session | PASS | 6s | 600 tabs restored in 0.5 s; 0 pages fetched; 0 renderers |  |
| session-unwritable-state-dir | session | PASS | 3s | read-only state dir: shell ran and quit (rc 0) |  |
| disk-full-session-save | session | PASS | 4s | session kept its 5 tabs when the disk was full |  |
| many-tabs-fd-limit | resources | PASS | 83s | limit 1024/1024; 150 tabs opened, 150 pages fetched, 3 renderers, shell fds max 558, helper fds max 331 (.ladybird-rende); EMFILE lines 0 |  |
| memory-pressure-many-heavy-tabs | resources | PASS | 33s | 8 memory-bomb tabs; peak RSS of the tree 18389 MiB; shell answers (0 ms) |  |
| sandboxed-space-cookie-isolation | private-session | PASS | 14s | sandbox cookie stayed in the Sandboxed Space, also after a crash (kept after restart: False) |  |
| session-crash-during-save | session | PASS | 16s | 12 kills during saves; session always valid (tabs 150..150); 150 listed after restart |  |
| space-switch-during-freeze | sleep-freeze | PASS | 10s | 60 sleep+wake cycles while the active Space flipped every 20 ms; ping 0 ms |  |
| split-view-storm | agent-bridge | PASS | 2s | 40 splits with closes: {'ok/': 3, 'error/split_failed': 37}; ping 0 ms |  |
| auth-read-hostile-pages | agent-bridge | PASS | 24s | /hang:error/timeout:8s; /loop:error/timeout:8s; /slow:ok/:7s; /redirect-loop:denied/domain_not_allowed:0s; /downloads:denied/download_blocked:0s; /bigdom:denied/download_blocked:1s; /meta-loop:ok/:0s |  |

### Where it ran, and what it cost

- **Chaos cases:** on throwaway Spot VMs (`scripts/chaos/spot-run.sh`: project `<gcp-project>`,
  `us-west1-b`, `c2d-standard-8`, `--max-run-duration=3h`, `--instance-termination-action=DELETE`,
  label `ravel-chaos=1`, ephemeral SSH key in a temp dir, deleted by a trap on exit). Five VMs in all:
  one whose user bus was missing (1 min, fixed in `0ff6501`), the full run (19 min), one stopped at
  once for a bad `--only` (1 min) and two short reruns (3 min each): about 27 VM-minutes. At Spot list
  prices for that machine (well under $0.20/hour) plus a 50 GB balanced disk, the total is **under $0.10**. Afterwards `gcloud compute instances list --filter=labels.ravel-chaos=1` showed none
  left. The shared cloud builder ran no chaos case (the RAV-56 soak was using it).
- **Regular `scripts/cloud-test.sh`:** on the shared cloud builder under its lock, at `3d656f8`: every
  step PASS, 0 failed, 0 skipped (engine has no AVX-512, all `ravel-*-tests`, packaged smoke test,
  every `--verify-*` gate, `--verify-resume`, `cargo test` 147 passed). Later commits on this branch
  only touch `scripts/chaos/` and `docs/`, which the `.#ravel` source filter excludes, so the built
  package is the same store path as `main` (`3d0iidkj…-ravel-0.1.0`).

---

## What was tested, by surface

| Surface | Attacks | Outcome |
| --- | --- | --- |
| Automation socket (`automation.sock`) | 19 malformed JSON frames, BOM, duplicate keys, NUL in type, 60 random binary frames up to 200 KB, 10 MiB with no newline, nesting to depth 20000, 200 concurrent clients, idle-connection flood, 60 abandoned requests, 10 clients that never read big answers, 6 parallel 400k-node snapshots while pinging | All handled; worst ping a few ms |
| Kill switch | off at start, flipped off mid-request, config made invalid/garbage/deleted/unreadable at runtime | Refuses when off and on flip; **M1** for broken/unreadable files |
| Agent bridge | 17 malformed `tab_id`s × 6 commands, 15 hostile selectors, 60 KB / RTL / NUL / emoji values, 16 non-allow-listed keys, wait bounds (negative, 1e300, 2³¹), 28 unsafe URLs × navigate/open_tab/split (`javascript:`, `file:`, `data:`, `view-source:`, `ravel:`, numeric/IPv6 spellings of other loopback hosts, `user@host` tricks), redirect to an unlisted host, look-alike Space names, `switch_space` ×20, open/close races, 40 sleep/wake loops, renderer and helper kills, 40 split-view storms | All refused or handled; redirected tabs go off-limits |
| `raveld` + CLI + MCP | garbage, deep nesting, 2 MB frames, slow clients, 10 hostile MCP JSON-RPC lines, anonymous reads of 23 loopback spellings, public redirectors into localhost | Robust; **L1** slow-client lockout |
| Handoff socket / startup URL | 29 URLs × 4 actions (`javascript:`, `file:`, IDN homograph, RTL, 8 KB+, control chars), 300 parallel opens, garbage frames, 10 hostile startup URLs | Unsafe schemes refused; **M3** for long URLs |
| Palette socket | 18 malformed item ids, 60 KB / regex-bomb queries, kill-switch check | Robust; **M5**, **L2** |
| Config files | 30 tricky TOML files diffed between shell and CLI, 2 MiB / 100k keys / 1 MiB string / 500 Spaces, 1363 rewrites in 20 s (write, rename, truncate), symlinked config in a read-only dir, Space trust written 5 ways | **C1**, **M1**, **M2**; no crash or hang |
| Sessions | truncated, binary, empty, `null`, wrong types, bad tab fields, 100k-deep nesting, no Spaces, future version, duplicate Spaces; 600 tabs; 12 SIGKILLs during saves; read-only state dir; full disk (1 MiB tmpfs) | Never corrupted or lost; unreadable files are kept |
| Hostile pages | 26 pages via `--headless-read`, 6 via `--headless-snapshot`, all 26 opened and closed as live agent tabs, a 200-link download flood in an agent and an ordinary tab | Reads time out at 20 s; **C2**, **M4**, **M6** |
| Sandboxed Space | cookie set in Sandbox, checked from shared Space, after a SIGKILL, and on disk | No leak |

### Not tested, and why

- **Bangs, `rules.toml` / `rules.d`, event hooks:** not implemented in Ravel when this ran
  (`rules.toml` / `rules.d` have landed on `main` since; not yet tested here).
- **Context actions / "Send To Anything", Boosts, Reader Mode, Importer, Settings, Little Arc peek
  UI, Essentials/stacks UI:** these are reached through right-click menus and UI only. Without
  synthetic input (not allowed here) the harness can't drive them; their parsers are covered by the
  existing unit tests and `--verify-context-actions`, `--verify-reader`, `--verify-import`
  gates. Code reading found the context-action argv expansion careful (no shell, no placeholders in
  argv[0], option-like page text refused unless after `--`).
- **IDN homograph display in the URL pill:** a display question; needs the UI.
- **Media position kept on unload:** covered by the `--verify-resume` gate.
- **cgroup gone/unwritable:** needs root on the VM (not allowed to change its system config).
- **ASan/UBSan:** the flake has no sanitizer builds, and adding an engine rebuild was out of scope.
