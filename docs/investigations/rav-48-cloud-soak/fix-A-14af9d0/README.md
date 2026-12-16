# Short soak after the RAV-48 soak fixes (build 14af9d0)

Same 40-tab profile as Run A (`scripts/soak/cloud-soak.sh --run A --minutes 20 --nofile 1024`), on
runic-builder, December 16 2026, 12:10–12:37 UTC. The shell was started with a soft open-file limit
of 1024, as in the run that hit EMFILE. Another worker's C++ build shared the VM for part of the run,
so CPU timings are noisy; memory figures are not affected.

This build has per-process scopes, media helpers in their renderer's scope, the Loading fix,
re-compress and the kept-loaded reason. It does **not** yet have direct placement (f8d4af0), the
video decoder fix (2456e9b) or the helper launcher (65b6c25); see "What is still charged to the
shell" below.

## Frozen tabs, before and after

Private MB of the tab's processes while frozen, steady window. "Before" is Run A in
`../run-A/report.md` (build 3d0iidkj, one scope per tab).

| Frozen tab | Before | After |
| --- | ---: | ---: |
| GitHub: Ladybird | 131.8 (0.0 charged to its scope) | 15.5 |
| Wikipedia | 232–258 | 0.1 |
| Hacker News | 13.7 | 15.4 |
| Probe: essential scroll | 10.3 | 15.7 |
| Median frozen tab | 52–56 | 15.6 |
| Stack Overflow | 1934, never unloaded | 189.8, still loaded: **form result** |

What is left in a frozen tab (about 15 MB) is what its renderer touched before systemd moved it
into its scope. `--verify-lifecycle` 4b measures this: the total charged outside the renderers' own
scopes across its four cases (five renderers), with the kernel each run reported.

| | Through systemd (14af9d0) | Direct placement (c1a2478) | Helper launcher (b2959c7) |
| --- | ---: | ---: | ---: |
| Desktop, Linux 6.18.56 (dev and packaged build) | 8 MB (1–13 MB per renderer) | 5–9 MB (0.4–2.2 MB per renderer) | 0 KB (232 KB per renderer at placement) |
| runic-builder, Linux 6.1.0-58-cloud-amd64 (packaged build) | 65 MB | 71–79 MB (16–21 MB per renderer) | 0 KB (192–200 KB per renderer at placement) |

Direct placement alone did not help on runic-builder: a renderer already held 16–21 MB of RssAnon
when Ladybird reported it (`on_process_added`), even with the pid written before anything else ran.
So the renderer, media and video helpers now start as `ravel-helper-launcher`, which waits until the
shell has put it into its scope and only then runs the real helper (rav-48-sleep-levels.md, "The
helper launcher"). The same build with the launcher off (`RAVEL_NO_HELPER_LAUNCHER=1`) left 7.4–8.7 MB
outside on the desktop. 4b now allows a directly placed renderer at most 1 MB at placement + 2 MB, so
it fails on either machine if the launcher stops working.

## Stack Overflow

It no longer stays loaded because it is "loading": it is held by the `post-result` blocker
(`kept_loaded` = "form result" from 721 s on, in `tabs.csv.gz`). stackoverflow.com/questions sits
behind a Cloudflare challenge that submits a form; Cloudflare answers that POST with the page itself
(Ladybird clears the POST resource after a redirect, so this is a real POST result). By design
(rav-48-sleep-levels.md, "Pages reached by submitting a form"), such a tab is never unloaded
automatically, not even under memory pressure. Re-compress took it from 2560 MB to 190 MB resident
(1.8 GB in zram). Whether memory pressure should override `post-result` for big tabs is a product
decision; waking such a tab loads it by address and never resends the form.

## Open files (RAV-56)

| | Before (Run A/B) | After |
| --- | --- | --- |
| Soft limit at start | 1024 (EMFILE at about 25 tabs) | raised to 1048576 ("open file limit raised from 1024 to 1048576") |
| Shell fds at 40 tabs | max 2355 | median 998, max 2518 |
| EMFILE / "Too many open files" | yes | none |

## What is still charged to the shell's cgroup

Median 1950 MB of anonymous memory in the shell's cgroup against 377 MB of shell private memory.
Renderers outside any scope: 0. That gap is (1) each renderer's pre-placement memory, about 15 MB
on this VM times the live renderers (223 renderer scopes were created by the time all tabs were
open), which the helper launcher removes, and (2) a median of 6.5 helper processes the harness counts
as media but that were outside every scope: the hardware video decoders, which join their renderer's
scope since 2456e9b, and the per-renderer audio processes, which stay in the shell's cgroup on
purpose (the shell calls them synchronously at any time).
