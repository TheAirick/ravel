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
outside on the desktop. 4b now checks each renderer scope: a directly placed process may leave at
most 1 MB outside its scope and must have held at most 1 MB when it was placed, so it fails on any
kernel if the launcher stops working. With `RAVEL_NO_HELPER_LAUNCHER=1` on the desktop (Linux
6.18.56) it fails: renderers held 1148–1460 KB when placed, 5204 KB in all outside their scopes.

### 4b on runic-builder, build d4b955b (review fixes and the form-result rule)

From `scripts/cloud-test.sh` of d4b955b (0 failed steps), `logs/verify-lifecycle.log` on the VM,
line 37, split at its `|` separators:

```
PASS 4b.frozen-tab-gives-memory-back (Linux 6.1.0-58-cloud-amd64: total charged outside the renderers' own scopes: 0 KB across 5 processes (5 placed directly, helper launcher on)
heavy: RssAnon 229 MB -> 0 MB (-100%), 0 KB charged outside the renderers' own scopes (allowed 1024 KB); frozen=true compressed=true; pid 48206 RssAnon 229 MB, 196 KB when placed (directly); scope ravel-tab-process-48016-10.scope: RssAnon 229 MB, charged to it 230 MB
shared: RssAnon 489 MB -> 0 MB (-100%), 0 KB charged outside the renderers' own scopes (allowed 1024 KB); frozen=true compressed=true; pid 48224 RssAnon 489 MB, 196 KB when placed (directly); scope ravel-tab-process-48016-11.scope: RssAnon 489 MB, charged to it 490 MB; one renderer for both tabs=true
cross-site: RssAnon 227 MB -> 0 MB (-100%), 0 KB charged outside the renderers' own scopes (allowed 1024 KB); frozen=true compressed=true; pid 48295 RssAnon 227 MB, 192 KB when placed (directly); scope ravel-tab-process-48016-15.scope: RssAnon 227 MB, charged to it 228 MB; new renderer=true (48262 -> 48295)
popup: RssAnon 297 MB -> 69 MB (-77%), 0 KB charged outside the renderers' own scopes (allowed 2048 KB); frozen=true compressed=true; pid 48278 RssAnon 69 MB, 192 KB when placed (directly); scope ravel-tab-process-48016-14.scope: RssAnon 69 MB, charged to it 70 MB; pid 48339 RssAnon 227 MB, 196 KB when placed (directly); scope ravel-tab-process-48016-17.scope: RssAnon 227 MB, charged to it 228 MB)
```

### 4b on runic-builder, build 453bbd5 (main fdd5340 merged: Ladybird 4cf925a8)

The new pin opens every helper once and starts it from that file descriptor, so this is the first
run where Ladybird starts `ravel-helper-launcher` by fd. `scripts/cloud-test.sh` of 453bbd5 (0
failed steps), `logs/verify-lifecycle.log` on the VM, split at its `|` separators. No verify gate
logged a launcher error or a fallback to running a helper by path.

```
PASS 4b.frozen-tab-gives-memory-back (Linux 6.1.0-58-cloud-amd64: total charged outside the renderers' own scopes: 0 KB across 5 processes (5 placed directly, helper launcher on)
heavy: RssAnon 227 MB -> 0 MB (-100%), 0 KB charged outside the renderers' own scopes (allowed 1024 KB); frozen=true compressed=true; pid 159069 RssAnon 227 MB, 196 KB when placed (directly); scope ravel-tab-process-158873-10.scope: RssAnon 227 MB, charged to it 227 MB
shared: RssAnon 487 MB -> 0 MB (-100%), 0 KB charged outside the renderers' own scopes (allowed 1024 KB); frozen=true compressed=true; pid 159088 RssAnon 487 MB, 192 KB when placed (directly); scope ravel-tab-process-158873-11.scope: RssAnon 487 MB, charged to it 487 MB; one renderer for both tabs=true
cross-site: RssAnon 225 MB -> 0 MB (-100%), 0 KB charged outside the renderers' own scopes (allowed 1024 KB); frozen=true compressed=true; pid 159139 RssAnon 225 MB, 196 KB when placed (directly); scope ravel-tab-process-158873-14.scope: RssAnon 225 MB, charged to it 225 MB; new renderer=true (159123 -> 159139)
popup: RssAnon 296 MB -> 71 MB (-76%), 0 KB charged outside the renderers' own scopes (allowed 2048 KB); frozen=true compressed=true; pid 159156 RssAnon 71 MB, 192 KB when placed (directly); scope ravel-tab-process-158873-15.scope: RssAnon 71 MB, charged to it 71 MB; pid 159172 RssAnon 225 MB, 188 KB when placed (directly); scope ravel-tab-process-158873-16.scope: RssAnon 225 MB, charged to it 225 MB)
```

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
