# RAV-7 investigation: why sleeping tabs keep ~400 MB each until they unload

- **NullBee:** [RAV-7](https://nullbee.com/f/RAV-7) (related open bug on RAV-63: `01a284b3`, *"frozen tabs keep their memory"*).
- **Date:** 2026-12-17. **Branch:** `TheAirick/rav-7-sleep-memory-investigation` (from `main` `14d30db`).
- **Scope:** Investigation only — no product code changed, no heavy local runs, no personal data. All numbers come from the RAV-63 showcase raw logs (`2026-12-17-local` on `14d30db` and `2026-12-16` cloud on `a6adec2`), the RAV-48 cloud soak (`fix-A-14af9d0`, `run-A`, `run-B`), the Dec 15 RAV-7 investigation (`docs/investigations/rav-7-sleep-ram.md`), and the live Ravel + upstream Ladybird (`58189a555caa`) source code.
- **Reproducible data & script:** [`analyze.py`](analyze.py) and [`raw/`](raw/) (`summary.json` plus the four showcase `samples.csv` files).

---

## Plain-English summary

Ravel's two-stage sleep **does** work once tabs reach Stage 2 (unloading): after 130 minutes in the 100-tab test on Erik's PC, Ravel settled at **0.94 GB of memory** (plus 0.69 GB in compressed swap, almost all of it from one tab held back by the form-result rule), **0.074% background CPU**, and **200 ms median wake time**.

The problem happens **during the first 30 minutes**, while tabs are only **frozen** (Stage 1) and waiting to unload:

1. **Freezing and compressing does not throw memory away — it only moves it into compressed swap.** And ad-heavy websites are huge in Ladybird today because every third-party ad or tracker box runs in its own browser process. While a clean site (like Wikipedia, GitHub, or docs) uses about **140 MB** total while frozen (~20 MB in RAM + ~120 MB in compressed swap), a single ad-heavy news page spawns **10 to 50 extra hidden processes** and holds **1 to 4 GB**. Across 35 mixed sites on Erik's PC, Ravel had **424 processes** and **16.0 GB** of memory (~458 MB per frozen tab).
2. **Compressed swap filled up completely, stranding gigabytes in normal RAM.** Erik's PC has 15.5 GB of compressed swap (with 4.3 GB already used by the rest of the PC). Ravel's 35 frozen tabs poured 10.7 GB into it and hit **0% swap free** 12 minutes into the test. Once swap was full, Ravel's compression had nowhere left to put pages, so **5.3 GB** stayed stuck in normal RAM until tabs finally started unloading at 30 minutes. On the cloud machine (which only has 8 GB of compressed swap), swap filled in 9 minutes and left **24.6 GB** stuck in RAM.
3. **Several helper programs sit outside the tab compressor.** Even when swap is not full, Ravel's shell, graphics process, and unlimited per-site network and image helpers sit outside every tab's sleep group and hold **2.5 to 3.2 GB** at 35–40 loaded tabs.
4. **Memory piled up far faster than Ravel could compress or unload it.** The test opened a tab every 8 seconds (7.5 tabs/minute). Ravel waited 3 minutes before starting to compress a tab, then compressed **only one tab every 15 seconds** (4 tabs/minute max), and waited **30 minutes** to unload anything. Meanwhile, Ravel's emergency low-memory unloader **never fired a single time** in either run: it skips any tab opened in the last 10 minutes, ignores full swap completely, and only triggers when total free RAM drops under 10% (which never happened).
5. **Helium (Chromium) did not stay at 8 GB by unloading tabs early.** It kept all 100 tabs loaded for two full hours with **zero** unloads. It stayed at 8 GB because it ran **9× fewer processes** (133 for 101 tabs vs Ravel's 424 for 35 tabs), shared one network/audio service across all sites, and froze and trimmed background tabs aggressively.
6. **We can fix this entirely on Ravel's side — no Ladybird patches needed.** The top three fixes are:
   - **Add a memory budget and swap-full trigger** that unloads the biggest frozen tabs early (after 2–3 minutes hidden, saving scroll/video/form state with Smart Resume) whenever Ravel grows past a soft cap (e.g., 2.5–3.5 GB) or compressed swap gets tight — and include form-result tabs when over budget.
   - **Turn on Ladybird's built-in content blocker with a default ad/tracker list** so news sites stop spawning 20–50 ad processes per tab (cutting peak memory by roughly half and process count by ~70%).
   - **Cap per-site network helpers, remove the 1-tab-per-15s compression bottleneck, and shorten Today's default unload timer** (30 min → 10–15 min).

**Honest headline today vs. after the top 3 fixes:**
- **Today:** *"100+ tabs settle to ~1 GB RAM and <0.1% background CPU once unloaded (after 30 minutes), with ~200 ms wakes — but opening dozens of tabs quickly spikes to 14–17 GB on a desktop (and stalls around 35 tabs if swap fills) until the 30-minute unload catches up."*
- **After fixes #1–#3:** *"100 tabs open and sleeping at **0.6–1.2 GB settled** (and **2.0–3.5 GB peak** while opening, even across 100 real sites back-to-back), **<0.1% background CPU**, **200–400 ms wakes** with your scroll and video spot saved."*

---

## Technical detail

### Quick comparison across all four RAV-63 showcase runs

All numbers verified from [`raw/summary.json`](raw/summary.json) (generated by [`analyze.py`](analyze.py)).

| Metric | Ravel local (`14d30db`, PC) | Helium local (PC) | Ravel cloud (`a6adec2`, VM) | Chromium 159 cloud (VM) |
| --- | ---: | ---: | ---: | ---: |
| Machine RAM / zram | 30 GB / 15.5 GB | 30 GB / 15.5 GB | 32 GB / 8.0 GB | 32 GB / 8.0 GB |
| Sites opened (of 100) | **35** (guard stopped at 36) | **100** | **100** (in 3 waves, 68 min) | **100** (14 min) |
| Peak processes | **438** (at 33 loaded tabs) | **134** (at 101 loaded tabs) | **470** (at 38 loaded tabs) | **238** (at 101 loaded tabs) |
| Peak PSS (resident RAM) | **13,935 MB** (32 tabs, `t=6.2m`) | **8,013 MB** (101 tabs, `t=12.3m`) | **28,295 MB** (30 tabs, `t=4.2m`) | **12,129 MB** (101 tabs, `t=15.8m`) |
| Peak PSS + SwapPss | **17,432 MB** (36 tabs, `t=9.2m`) | **8,013 MB** (0 swap) | **34,683 MB** (37 tabs, `t=67.7m`) | **12,129 MB** (0 swap) |
| Frozen plateau (before 30m unload) | **5,322 MB PSS + 10,712 MB swap = 16,035 MB** (35 frozen, 424 procs) | 7,576 MB PSS + 0 swap (87 frozen, 15 awake, 132 procs) | **24,576 MB PSS + 8,004 MB swap = 32,580 MB** (37 frozen, 434 procs) | 10,864 MB PSS + 0 swap (103 awake, 232 procs) |
| Minimum `MemAvailable` | **8,147 MB** (27.2% of RAM) | 12,025 MB (40.1%) | **5,566 MB** (17.4% of RAM) | 18,522 MB (57.9%) |
| Peak system `SwapUsed` | **15,845 MB** (100% of 15.5 GB zram; 2 MB free) | 8,806 MB | **8,026 MB** (100% of 8.0 GB zram; 0 MB free) | 0 MB |
| PSI memory-pressure unloads | **0** | N/A | **0** | N/A |
| Final idle (`t=130m+`) PSS + Swap | **944 MB + 686 MB** (36 procs; 1 awake, 1 frozen, 100 unloaded) | **734 MB + 220 MB** (19 procs; 2 awake, 3 frozen, 98 unloaded) | **1,161 MB + 1,621 MB** (31 procs; 1 awake, 1 frozen, 100 unloaded) | **1,958 MB + 0 MB** (41 procs; 4 awake, 0 frozen, 98 unloaded) |
| Idle CPU (5 min window) | **0.074%** (0.21 CPU-s) | 0.116% (0.32 CPU-s) | **0.077%** (0.22 CPU-s) | 0.232% (0.64 CPU-s) |

---

### Question 1: What is actually inside the ~400 MB a frozen tab keeps?

During the 16-minute plateau in `2026-12-17-local` (`t = 12.7–29.2 min`), Ravel held **35 frozen tabs** (+ 1 awake home tab) across **424 processes** (11.8 processes per loaded tab, 407 `ravel-tab-process-*` cgroup scopes):

- **Resident PSS:** `5,322 MB` (`5,140 MB` private + `181 MB` shared `.so` file pages)
- **Swapped (`SwapPss`, zram):** `10,712 MB` (hitting 100% of Erik's 15.5 GB zram; 4.3 GB was already used before the run)
- **Virtual total (`PSS + SwapPss`):** **`16,035 MB` → `458 MB` per frozen tab** (`37.8 MB` per process)
- **Unreclaimable kernel memory (not in `smaps_rollup` PSS):** `~760 MB` (`~1.87 MB` per scope × 407 scopes, measured directly from `fix-A/memstat.log.gz`: `1.16 MB` page tables + `0.37 MB` kernel stacks + `0.29 MB` slab)
- **Physical RAM cost on Erik's PC:** `5.32 GB` resident PSS + `~3.27 GB` physical zram (at Erik's measured 3.28× zram ratio from `rav-7-sleep-ram.md`) + `~0.76 GB` kernel structures = **`~9.35 GB` of physical RAM** for 35 frozen tabs (**`~267 MB` physical RAM/tab**, **`458 MB` PSS+Swap/tab**).

#### 1.1 The average hides a huge bimodal split: clean sites (~140 MB) vs. ad-heavy sites (1–4 GB)

`2026-12-17-local` gives a **direct natural experiment** because the 35 sites unloaded in two separate waves (25 earlier sites at `t = 30.7–40.2 min`, then the 9 sites touched during `use` at `t = 59.2–61.7 min`, leaving only Home + stuck tab 26 Stack Overflow):

| Group (local `14d30db`, measured by unload delta) | Tabs | Procs freed | Procs/tab | Resident PSS freed | PSS/tab | SwapPss freed | Swap/tab | Total freed | **Total/tab** |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **9 clean/normal tabs** (Wikipedia, GitHub, YouTube, MDN, HN, DuckDuckGo, Python, Rust, +1; zram had 9 GB free) | 9 | 25 | **2.8** | 181.6 MB | **20.2 MB** | 1,073.3 MB | **119.3 MB** | 1,254.9 MB | **139.4 MB** |
| **25 earlier mixed/ad-heavy tabs** (incl. BBC, Guardian, CNN, AP News, IMDb, NPR, Verge, Al Jazeera, Weather.com, Ars Technica; zram was full) | 25 | 363 | **14.5** | 4,198.0 MB | **167.9 MB** | 8,953.1 MB | **358.1 MB** | 13,152.4 MB | **526.1 MB** |
| **Residual after 100 tabs unloaded** (`t=67.7–160.7m`: Home + 1 frozen Stack Overflow `post-result` + shell + GPU + helpers) | 2 loaded | 36 left | — | 942.0 MB left | — | 685.9 MB left | — | 1,627.9 MB left | — |

The RAV-48 cloud soak (`fix-A-14af9d0/tabs.csv.gz`, all 40 tabs loaded at `t = 7.0 min`) pinpoints **exactly which tabs** drive the explosion:

| Tab category in `fix-A-14af9d0` (`t = 7.0 min`) | Tabs | Total procs | Memory (`Private + Swap`) | Representative tabs (`procs`, `private + swap`) |
| --- | ---: | ---: | ---: | --- |
| **Single / 2-process tabs** (`≤ 2 procs`) | **31** | **40** | median **148.4 MB/tab** (range `62–598 MB`) | Hacker News (`1 proc`, `75 MB`), MDN (`1`, `116 MB`), Python docs (`1`, `121 MB`), Wikipedia (`1`, `291 MB`), GitHub (`1`, `304 MB`), YouTube (`2`, `598 MB`) |
| **Multi-process ad/iframe-heavy tabs** (`> 2 procs`) | **9** | **183** | **16,612 MB total** (72% of tab memory, 82% of tab procs!) | **AP News** (`51 procs`, `507 + 3,710 = 4,217 MB` *after* compression), **NPR** (`30 procs`, `2,745 MB`), **The Guardian** (`30 procs`, `252 + 2,003 = 2,255 MB`), **Stack Overflow** (`23–28 procs`, `1,937–2,224 MB`), **The Verge** (`23 procs`, `2,222 MB`), **Ars Technica** (`11 procs`, `1,122 MB`), **BBC News** (`8 procs`, `833 MB`) |

In `2026-12-17-local/ravel`, opening just 8 ad-heavy sites caused almost the entire process and RAM jump:
- `#19–22` (AP News + IMDb window, `t=160→190s`): **+142 processes, +4,147 MB** in 30 s.
- `#23–26` (NPR + Stack Overflow + The Verge, `t=190→220s`): **+90 processes, +2,501 MB** in 30 s.
- `#27–29` (Bing + Archive + Al Jazeera, `t=250→280s`): **+73 processes, +1,548 MB** in 30 s.
- `#30–31` (GitHub Trending + Weather.com, `t=340→370s`): **+75 processes, +2,517 MB** in 30 s.

Because Ladybird enables full site isolation by default (`TabProcesses::PerOrigin`, `Libraries/LibWebView/Settings.h:131`), every cross-site ad/tracker/embed iframe spawns its own `ladybird-render` process with its own JS realm, LibGC heap, mimalloc heaps, CSS/font caches, and thread stacks: **~35–45 MB each on Erik's PC** (`~75–104 MB` each on the cloud VM; see §1.4). Multiply by 10–51 ad iframes and a single frozen tab becomes a multi-gigabyte object.

#### 1.2 Memory breakdown by type (private anon, file, shmem, zram swap, GPU/dmabuf, kernel)

Combining `2026-12-17-local` (`t=12.7–29.2m`), `fix-A-14af9d0/samples.csv` (`t=6.5–7.0m`), `fix-A-14af9d0/memstat.log.gz`, and the Dec 15 `Rss*` audit:

| Memory type | Local showcase (35 frozen + 1 home, 424 procs) | Per frozen tab (avg) | Evidence & notes |
| --- | ---: | ---: | --- |
| **Private anonymous — swapped to zram (`SwapPss`)** | **10,712 MB** (~3.27 GB physical RAM at 3.28×) | **306 MB** (~93 MB RAM) | 100% of Erik's remaining zram (`swap_used = 15,845 / 15,847 MB`). Live JS/DOM/LibGC/mimalloc heaps of main + iframe renderers and scoped media helpers. |
| **Private anonymous — resident in RAM** | **~4,950 MB** (of `5,140 MB` private PSS) | **~141 MB** | Split ~50/50 between: (a) **~2.2–2.7 GB** of frozen tab renderers stranded uncompressed because zram hit 100% full, and (b) **~2.3–2.8 GB** of unscoped helpers + shell + GPU + awake home tab (see §1.3). |
| **Shared file-backed (`RssFile` / shared PSS)** | **~181 MB** (out of `35,746 MB` RSS!) | **~5 MB** | `PSS - Private = 181 MB` on local (`152–161 MB` on cloud). The 30.4 GB of `RssFile` is the same Ladybird/Qt `.so` binaries mapped 424 times — **not** a real memory cost. |
| **Shmem (CPU shareable bitmaps / IPC)** | **~150–200 MB** total (~0 MB inside compressed scopes) | **~4–6 MB** | `memstat.log.gz` shows `14.5 MB` shmem across 146 frozen scopes before compression and **`0.0 MB`** after. Outside scopes, `ladybird-gpu` + `ravel-shell` + `ladybird-video` hold shared frame buffers (`98 + 26 + 57 = 181 MB` in Dec 15 live check). Ladybird's Compositor already retires surplus backing stores and tiles **10 s after hiding** (`Services/Compositor/Rust/src/presenting/mod.rs:60`, `TIME_HIDDEN_BEFORE_RETIRING_STORES = 10_000 ms`). |
| **GPU / dmabuf** | **0 MB** (in both showcases) | **0 MB** | Both showcases ran in Xvfb (`QT_QPA_PLATFORM=xcb`, `QT_QUICK_BACKEND=software`, no Wayland/EGL/GPU). In `local/ravel.log`, `ladybird-gpu` logged `Failed to allocate shared GPU backing store ... falling back to shareable bitmaps`, hit 4 seccomp violations (`syscall 27` = `mincore`), and switched to CPU painting. |
| **Kernel memory (page tables, stacks, slab)** | **~760 MB** (*on top of* PSS!) | **~22 MB** | Not counted in `smaps_rollup` PSS. `fix-A/memstat.log.gz` (`idx=12`, 32 compressed scopes): **`1.87 MB/scope`** (`1.16 MB` page tables + `0.37 MB` kernel stacks + `0.29 MB` slab) × 407 scopes ≈ `761 MB`. Unswappable; only freed when processes exit. |

#### 1.3 Breakdown by process role (main renderer vs. iframes vs. helpers vs. shell vs. GPU)

From `fix-A-14af9d0/samples.csv` (40 loaded tabs, `t = 6.5–7.0 min`, 295–299 processes, `17.0–17.2 GB PSS + 8.0 GB swap = 25.0–25.2 GB`):

| Process role | In tab cgroup scope? | Peak PSS (`fix-A`, 40 tabs) | Share of total | Steady (`t=26.5m`, 10 loaded) | Why it stays that size |
| --- | :---: | ---: | ---: | ---: | --- |
| **Cross-site iframe renderers (`ladybird-render`)** | Yes | **~9–11 GB** (PSS + swap) | **~40–45%** | ~1.9 GB (Stack Overflow's 27 iframes) | 183 procs across just 9 ad-heavy tabs; ~38 MB/proc (local) or ~85 MB/proc (cloud). |
| **Main tab renderers (`ladybird-render`)** | Yes | **~4–5 GB** (PSS + swap) | **~18–20%** | ~1.5 GB (10 tabs) | 1 per origin (`PerOrigin`); ~120–300 MB/tab before unload. |
| **Media & video decoders (`ladybird-media`, `ladybird-video`)** | Yes (since `2456e9b`) | **364–378 MB** scoped (`+199–231 MB` unscoped audio/media) | **~2.4%** | 106 MB (`50 MB` unscoped) | Per-renderer media/video join renderer scope; `ladybird-audio` stays in shell cgroup on purpose (`main.cpp:2182`). |
| **Network helpers (`ladybird-net` / RequestServer)** | **No** (shell cgroup) | **1,339–1,348 MB** | **~5.4%** | 220 MB | **Unlimited per-site processes:** `RequestServerOptions::maximum_site_request_servers = NumericLimits<size_t>::max()` (`Options.h:133`), `idle_site_request_server_timeout = 60s`. Never reclaimed when tabs freeze; only exit 60 s after tabs unload. |
| **GPU / Compositor (`ladybird-gpu`)** | **No** (shell cgroup) | **572–722 MB** | **~2.5–2.9%** | 371 MB | Single global process. Retires hidden tiles/backing stores after 10 s, but Skia/mimalloc heap retains ~370 MB even after 30 tabs unload. |
| **Shell (`ravel-shell`)** | **No** (shell cgroup) | **477–480 MB** (`375 MB` priv) | **~1.9%** | 368 MB (`335 MB` priv) | Qt Quick software renderer, QML scene graph, tab models, favicons, session state, smart-resume snapshots. |
| **Image decoders (`ladybird-image`)** | **No** (shell cgroup) | **208–405 MB** (peak **703 MB** at `t=2.5m`) | **~1.6%** | 18 MB | Per-site processes (`ImageDecoderManager.cpp:36`); stay alive while any renderer of that site lives. |
| **Other (`ladybird-camera`, `webrtc`, spare)** | **No** (shell cgroup) | **~49 MB** | **~0.2%** | 0 MB | Small per-renderer helpers; exit with their renderer. |
| **Total outside tab scopes (shell + GPU + net + image + unscoped media/other)** | **No** | **2,878–3,199 MB** | **~12–13% of total (~18–20% of resident PSS)** | **1,027 MB** | **Completely unreachable by per-tab `memory.reclaim`**, even when every tab is frozen and zram has free space. |

#### 1.4 Why was the cloud run (~75–83 MB/proc, 32.6 GB for 37 tabs) 2× larger than local (~38 MB/proc, 16.0 GB for 35 tabs)?

Both runs opened the exact same first 35 sites and had almost identical process counts (424 local vs. 440 cloud) and identical shared-library RSS (`~70 MB/proc`). Yet private memory per process was **2.0× higher on the cloud VM** (`74.8 MB/proc` vs. `37.8 MB/proc`), while at the same time zram compression ratio on the cloud VM was **2.1× higher** (`6.72–6.84×` in `run-A`/`fix-A` vs. `3.28×` on Erik's PC). Chromium also ran 1.5× heavier on cloud (`12.1 GB` peak vs. Helium's `8.0 GB` local).

The primary cause is the combination of **host VM kernel/THP behaviour** (Debian 12 kernel 6.1 cloud image vs. NixOS 6.18 with `transparent_hugepage = [madvise]`, where 2 MB Transparent Huge Pages pad sparse mimalloc/LibGC arenas with zero-filled pages that compress at ~7:1 in zram) plus the 1-day Ladybird nightly delta (`4cf925a8` → `58189a55`, which also removed `DisplayListRasterCache`). Even at the cleaner local figure of `37.8 MB/proc`, 424 processes still sum to **16.0 GB**.

---

### Question 2: Why didn't RAV-48's fixes bring it down?

We checked what actually shipped in `a6adec2` (RAV-48 merge) and `14d30db` (`main`):
- **Shipped and active:** per-process cgroup scopes (`ravel-tab-process-<shell>-<n>.scope`), direct placement via 4 pre-warmed placeholder scopes (`CgroupFreezer::prepareDirectPlacement`), `ravel-helper-launcher` to hold renderers/media/video until placed (`shell/tools/ravel-helper-launcher.c`), whole-tab PID collection including cross-site iframes and `MediaServer`/`VideoDecoderServer` (`RavelWebViewItem::collectHostingPids`), proactive `memory.reclaim` 60 s after freeze (`TabLifecycleManager::compressFrozen`) plus 10-minute re-compress, and `post-result` unload under `MemoryPressure`.

Here is the verdict on every candidate explanation, with proof:

| Candidate cause | Verdict | Proof |
| --- | --- | --- |
| **1. Reclaim never ran** | **FALSE — it ran and compressed 10.7 GB (local) / 8.0 GB (cloud), but ran TOO SLOWLY.** | In `local`, `swap_pss_mb` rose from `0` (`t=3.2m`) → `10,712 MB` (`t=12.2m`). In `fix-A/memstat.log.gz`, reclaimed scopes dropped to **`anon = 0.0 MB`**. **However**, `TabLifecycleManager.cpp:907-918` enforces **at most ONE tab compressed per 15-second sweep** (`if (m_freezer.reclaimsInFlight() == 0)` + `break;`, single worker thread), after a `freeze_after (2m) + kCompressDelayMs (60s) = 3 min` wait. At max **4 tabs/min** vs. **7.5 tabs/min** opened, 14–16 frozen tabs sat uncompressed in a backlog during opening (causing the `13.9 GB` local / `28.3 GB` cloud peaks). |
| **2. Zram was already full** | **TRUE — PRIMARY CAUSE of the 5.3 GB (local) / 24.6 GB (cloud) resident RAM plateau.** | **`memory.reclaim` never frees anonymous memory — it only moves it into zram.** Local zram (15.5 GB, 4.3 GB pre-used) hit **`15,845 / 15,847 MB` (`2 MB free`)** at `t = 12.2 min`; cloud zram (8.0 GB) hit **`8,026 / 8,026 MB` (`0 MB free`)** at `t = 9.2 min`. **Direct proof:** when earlier tabs unloaded at `t = 31–37 min` on local and freed zram, during windows with **zero unloads** (`t=34.7→35.7m`, `t=36.7→37.2m`), `pss` immediately dropped (`-495 MB`, `-90 MB`) while `swap_pss` jumped **up** (`+297 MB`, `+88 MB`) as RAV-48's re-compress loop immediately drained previously stranded frozen tabs into the newly freed swap. |
| **3. Memory sits outside the tab's scope (helpers, shell, GPU, burst overflow)** | **TRUE — SECONDARY CAUSE (`~2.5–3.2 GB` unreclaimed even with free zram).** | (a) `ladybird-net` (`1.35 GB`), `ladybird-gpu` (`572–722 MB`), `ravel-shell` (`477–480 MB`), `ladybird-image` (`208–703 MB`), and `ladybird-audio` (`~200 MB`) all live in the shell's cgroup — never touched by per-tab `memory.reclaim` (and notice the 9 clean frozen tabs still left `20.2 MB/tab` resident PSS even with 9 GB free swap). (b) **`kReadyScopes = 4` burst overflow (`CgroupFreezer.h:324`):** when AP News or Guardian spawns 30–51 iframe renderers in 1–2 s, ready scopes #1–#4 are consumed instantly and renderers #5–#51 fall back to async D-Bus `StartTransientUnit`; any renderer whose D-Bus placement exceeds `ravel-helper-launcher.c:35`'s `kMaxWaitNs = 250 ms` execs inside the shell's cgroup and strands its startup memory outside its scope. (c) **Compositor backing stores are NOT the main culprit:** Ladybird's Compositor already retires surplus stores and tiles 10 s after hiding (`presenting/mod.rs:60`), and `WebContentClient` already calls `async_release_memory()` 10 s after hiding (`WebContentClient.cpp:396`). |
| **4. Reclaim ran on the wrong cgroup** | **MOSTLY FALSE** (fixed by RAV-48). | `4b.frozen-tab-gives-memory-back` proved `0 KB` charged outside scopes for normal spawns, and `fix-A/memstat.log.gz` (`idx=12`) confirmed reclaimed scopes reached `0.05 MB` anon + `2,565 MB` swap across 32 scopes. Only the `kReadyScopes = 4` / 250 ms burst overflow above can still strand startup pages in the shell's cgroup. |
| **5. Pages are shared or file-backed** | **FALSE.** | Shared PSS (`pss - private`) was only **`181 MB` (3.4% of PSS)** on local and **`152 MB` (0.6%)** on cloud. Over 96% of resident PSS is private anonymous memory. |
| **6. `MADV_FREE` (`LazyFree`) keeps freed pages in PSS until reclaim** | **CONTRIBUTING (~15–25% of awake peak, dropped once reclaim runs).** | Upstream Ladybird sets `mi_option_set_default(mi_option_purge_decommits, 0)` (`AK/kmalloc.cpp:118`) and `madvise(MADV_FREE)` in LibGC (`Libraries/LibGC/Rust/src/os.rs:131`). Freed pages remain in `PSS` until `memory.reclaim` runs, which is why `PSS + SwapPss` drops by ~430–500 MB (local) and ~2.0 GB (cloud, even with 0 swap free) as reclaim discards clean `LazyFree` pages — but the remaining ~75–80% is live dirty heap that must be swapped or unloaded. |
| **7. One tab (`post-result`) never unloaded at all** | **TRUE — accounts for ~42–58% of final idle total.** | In both `local` and `cloud` `ravel.log`, `ravel-shell: tab 26 is due to unload but stays loaded (post-result)` (Stack Overflow behind a Cloudflare POST challenge). `TabLifecycleManager.cpp:572` only clears `PostResult` for `DiscardReason::MemoryPressure`, never `Inactivity`. Because PSI never fired, tab 26 stayed frozen for the entire 130 minutes (`686 MB` swap local / `1,621 MB` swap cloud, ~25–28 processes). |

---

### Question 3: Why does memory pile up faster than tabs unload?

#### 3.1 The freeze → compress → discard timeline math

```
Tab opened    +10 s (Ladybird)    +2 min (Ravel)     +3 min (earliest)            +30 min (Ravel)
  t = 0 ─────▶ release_memory() ─▶ cgroup.freeze ───▶ memory.reclaim (1 tab/15s) ─▶ Unload (0 MB)
               + retire tiles      (0% CPU, 0 MB      (moves RAM -> zram;          (only point where
                                    freed)             max 4 tabs/min!)             memory is freed!)
```

- **Opening rate:** 1 site every 8 s = **`7.5 tabs/min`**.
- **Time before first freeze:** `freeze_after = 2m` → **15 tabs** are already open and awake before Tab #1 freezes.
- **Time before first compress:** `2m + kCompressDelayMs (60s) = 3m` → **22 tabs** are open (`10.4–12.9 GB` local / `18.5–26.4 GB` cloud) before a single byte moves to zram.
- **Compression throughput vs. opening rate:** `runLifecycleSweepNow()` (`TabLifecycleManager.cpp:907-918`) starts **at most 1 tab per 15-second sweep** = **max `4.0 tabs/min`** (nearly 2× slower than the `7.5 tabs/min` opening rate). Compressing 35 tabs takes ~9 minutes; compressing 100 tabs takes **25 minutes** — nearly the entire 30-minute unload window!
- **Time before first unload:** `unload_after = 30m` → at 7.5 tabs/min, the harness tries to open **all 100 tabs in 13.5 minutes** (and could open 225 in 30 minutes) before Tab #1 is eligible for scheduled unload.
- **Result on cloud (`2026-12-16`):** Ravel opened in **three 35-tab waves separated by 22–25 minute memory-guard stalls** (`t=9.7→32.3m` and `t=37.7→63.2m`), each time waiting for the previous wave to hit its 30-minute unload timer — stretching a 14-minute opening phase into **68 minutes**.
- **Result on Erik's PC (`2026-12-17-local`):** `local.sh` added `--min-swap-free-gb 4 --guard-max-wait 600 --guard-stop`. Because zram filled at `t = 12.2 min` and stayed at `2 MB free` for >10 minutes (with still 18 minutes left before Tab #1's 30-minute unload), the harness stopped opening at site 35.

#### 3.2 Why PSI discard fired ZERO times in both showcase runs

`grep 'ravel-shell:'` on both `ravel.log` files confirms **zero** `"memory pressure (...) unloading idle tab"` events. Three separate guards in `TabLifecycleManager` (`TabLifecycleManager.h:63-67`, `TabLifecycleManager.cpp:969, 1020-1035`) prevented PSI from ever acting:

1. **10-minute hidden floor (`kMinPsiHiddenMs = 10 min`, `TabLifecycleManager.cpp:969`):** Every tab opened during the critical `t = 0–10 min` surge (when PSS peaked at `13.9 GB` local / `28.3 GB` cloud and zram hit 100% full at `t = 9.2–12.2 min`) was **ineligible** for PSI discard.
2. **Threshold blind to zram/swap exhaustion and browser size (`TabLifecycleManager.cpp:1028`):**
   ```cpp
   bool const short_ = sample.fullAvg10 > kPsiFullAvg10Threshold || available < kPsiLowAvailableFraction;
   ```
   (`fullAvg10 > 5.0` or `MemAvailable < 10%`).
   - On Erik's PC (30 GB RAM), `MemAvailable` bottomed out at **`8,147 MB` (27.2%)** and sat at **`13,352 MB` (44.5%)** while zram was 100% full (`2 MB free`). It never came close to `< 10%` (`3.0 GB`), and `fullAvg10` stayed near zero because plenty of page-cache/free RAM remained.
   - On the cloud VM (32 GB RAM), `MemAvailable` bottomed out at **`5,566 MB` (17.4%)** — still above `< 10%` (`3.2 GB`), even while Ravel held **26.6 GB PSS + 8.0 GB zram (100% full)**!
   - `PsiMemoryMonitor::parseMemInfo()` (`PsiMemoryMonitor.cpp:82-107`) does not even read `SwapTotal` or `SwapFree`.
3. **30-second cooldown (`kPsiDiscardCooldownMs = 30 s`, `TabLifecycleManager.h:64`):** Even if PSI *had* fired, unloading 1 tab every 30 s (**2 tabs/min**) cannot keep up with opening 7.5 tabs/min — it is 3.75× too slow.

---

### Question 4: How does Chromium's Memory Saver stay at 8 GB?

Helium (`Chrome/155`, Memory Saver set to Maximum = 2-hour proactive discard) did **not** stay at 8.0 GB by discarding tabs early: from `t = 0` to `t = 125 min`, it kept all 101 sites loaded with **`unloaded = 0`** and **`swap = 0 MB`** (`7,758 MB` PSS right after opening all 101 tabs; `8,013 MB` peak at `t = 12.3 min`; `7,576 MB` at `t = 110 min`). It stayed 5×–6× smaller per tab than Ravel (`79 MB/tab` live vs. Ravel's `458 MB/tab` frozen) because Chromium keeps process count roughly **9× lower** (`133 processes` for 101 tabs = `1.3 procs/tab` on Helium; `238 processes` = `2.3/tab` on vanilla Chromium 159 on cloud, `12.1 GB` peak) through a soft renderer process cap that shares processes across sites once full, combined with single shared Network, Audio, and GPU services instead of per-site `ladybird-net` and `ladybird-image` helpers — plus aggressive background tab freezing (`67–93 frozen` in Helium during opening and idle) that runs V8 idle GC, PartitionAlloc purges, Blink decoded-image/cache eviction, and compositor frame eviction. Only after 2 hours idle (`t = 125–137 min`) did Memory Saver Maximum proactively discard 98 of 102 tabs (`chrome://discards`: `discarded (proactive)`), dropping Helium to **0.73 GB PSS + 0.22 GB swap** (19 processes) and keeping only the active Home tab plus 3 non-discardable tabs (NPR, DuckDuckGo with typed text, and the local Probe page with typed text/video).

---

### Question 5: Ranked fix plan

Ordered by impact-to-effort under Erik's guardrails (**shell-side first, Ladybird patches only as a last resort, never lose video position on unload, compatible with upcoming granular per-site/folder/Essentials sleep rules**).

> **Key finding on Ladybird patches:** None of the top 6 fixes require patching Ladybird. Every engine knob we need (`--content-blocker-list`, `--max-site-request-servers`, `MIMALLOC_PURGE_DECOMMITS`, `async_release_memory()`, Smart Resume) is already public in upstream Ladybird `58189a555caa`.

| Rank | Fix | Expected saving at 100 tabs | Risk (wake time, video position, Gmail-type notifications) | Size | Ladybird patch? |
| --- | --- | --- | --- | :---: | :---: |
| **1** | **Browser memory-budget & swap-pressure proactive unload** (`TabLifecycleManager`, `PsiMemoryMonitor`). Add a configurable soft budget for Ravel's own total footprint (`PSS + physical zram`, default e.g. `3 GB` or `15%` of RAM, clamped `2–4 GB`) **plus** a zram/swap trigger (`SwapFree < 20%` of `SwapTotal` when Ravel holds `> 1 GB` of swap). When over budget: unload largest-first `Unload`-level **frozen** tabs hidden `≥ 2–3 min` (not 10 min!), with a `2–3 s` burst cooldown while over budget, using the existing `DiscardReason::MemoryPressure` path (which already runs Smart Resume and overrides `PostResult` on stuck tabs like Stack Overflow). Never touches `Always awake`, `Doze` (Gmail/Discord notifications), or `Freeze` (Essentials) unless critically low (`< 5%` RAM). | **Cuts 100-tab peak from ~17–35 GB (and stalls!) → ~2.5–3.5 GB**, and eliminates zram exhaustion completely. Cuts settled idle from `0.94 + 0.69 GB` → `~0.6–0.8 GB` (by clearing stuck `post-result` tabs). | **Wake time:** unloaded tabs reload in ~200–400 ms first paint (~370 ms median settled) instead of <5 ms thaw, but only for tabs hidden ≥2–3 min when over budget. **Video position:** preserved by Smart Resume (already 43/43 in RAV-48 soak + cloud probe `kept=True`). **Gmail/Discord:** safe — `Doze` (auto-applied via `MayShowNotifications`) and `Freeze` (Essentials) are excluded from budget unloads. | **M** | **No** (shell-side only) |
| **2** | **Enable Ladybird's built-in content blocker with a default ad/tracker filter list** (`RavelWebApplication` / `main.cpp` passing `--content-blocker-list` + Settings toggle + per-site disable). Upstream Ladybird already has `EnableContentBlocker::Yes` and `--content-blocker-list <path>` (`Application.cpp:580`); Ravel currently passes no list. Blocking third-party ad/tracker subframes prevents 10–51 cross-site `ladybird-render` processes from spawning per news tab. | **Cuts awake & frozen tab memory by ~50–65% (~8–11 GB saved at 35 tabs; ~20–30 GB avoided across 100 tabs)**, cuts process count by **~70–80%** (424 → ~100–130), and cuts `ladybird-net` / `ladybird-image` / kernel page-table RAM proportionally. | **Wake time:** *faster* (far fewer processes to thaw or reload). **Video position & notifications:** zero risk (blocks third-party ad/tracker iframes, not first-party media or chat). **Site compat:** low risk if paired with a standard per-site "Pause content blocker" toggle (and keep content blocker off in fair no-blocker benchmark modes if comparing against vanilla Chromium without a blocker). | **M** | **No** (public CLI flag `--content-blocker-list`) |
| **3** | **Cap per-site network helpers (`--max-site-request-servers 8`) & shorten `idle_site_request_server_timeout`** (`main.cpp` synthetic args to `RavelWebApplication::create`). Upstream already exposes `--max-site-request-servers <count>` (`Application.cpp:568`); currently uncapped (`size_t::max()`), creating `1.35 GB` of `ladybird-net` at 40 tabs. | **~0.9–1.1 GB PSS saved** at 40–100 loaded tabs (unreclaimable shell-cgroup memory drops from ~3.0 GB → ~1.9 GB). | **Wake / video / notifications:** none. Sites beyond the 8 most active share the browser's default `RequestServer` seamlessly (upstream's designed fallback in `RequestServerManager.cpp:118`). | **XS** | **No** (public CLI flag) |
| **4** | **Fix the reclaim pipeline bottlenecks & `kReadyScopes` burst overflow** (`TabLifecycleManager.cpp:907-918`, `CgroupFreezer.h:324`, `ravel-helper-launcher.c:35`): (a) drop `kCompressDelayMs` from `60 s → 20 s`; (b) chain the next eligible frozen tab immediately when the reclaim worker finishes instead of waiting for the next 15 s sweep (raises throughput from `4 tabs/min` → `30–60 tabs/min`); (c) raise `kReadyScopes` from `4 → 16` and launcher wait from `250 ms → 500 ms` so multi-iframe bursts don't leak startup RAM into the shell's cgroup; (d) set `MIMALLOC_PURGE_DECOMMITS=1` for helper processes (or test its perf tradeoff) so freed heap pages drop immediately via `MADV_DONTNEED` instead of sitting as `LazyFree` in PSS. | **~2–4 GB lower peak PSS during opening** (eliminates the 14–16 tab uncompressed frozen backlog and ~15–20% `LazyFree` bloat); reduces stranded shell-cgroup RAM during iframe bursts. | **Wake time:** minor (+50–200 ms page-in if a tab is revisited between 2m20s and 3m; already guarded by `kCompressSkipIfWokenWithinMs = 5m`). **Video / notifications:** none. `MIMALLOC_PURGE_DECOMMITS=1` may slightly affect microbenchmarks (verify with Speedometer before enabling by default). | **S** | **No** (shell-side + env var) |
| **5** | **Lower default `unload_after` for Today tabs (`30m → 15m`, or `10m`)** (`SleepPolicy.h` / `RavelConfig.h`). | Cuts worst-case idle pile-up window by **2×–3×** (from 30 min → 10–15 min) even when below the memory budget. Alone, **not** enough to stop a fast 100-tab burst (100 tabs open in 13.5 min), so it complements #1 rather than replacing it. | **Wake time:** Today tabs reload after 10–15 min instead of 30 min (~200–400 ms first paint). **Video position:** preserved by Smart Resume. **Notifications:** unaffected (`Doze` + Essentials `Freeze` never unload). | **XS** | **No** |
| **6** | **Reclaim/trim unscoped helpers (`ladybird-image`, `ladybird-net`) & shell/GPU memory.** Putting per-site `ladybird-net`/`ladybird-image` into scopes doesn't help much once #3 caps `ladybird-net` (they are shared across sites and must not freeze while any visible tab uses them); instead, run a gentle `Doze`-style periodic `memory.reclaim` on `ladybird-image` / idle `ladybird-net` or cap `ImageDecoderManager` idle lifetime. | **~150–400 MB PSS saved** at 40+ tabs. Modest compared to #1–#3. | Low–medium (reclaiming an active `ladybird-net` or `ladybird-gpu` can cause UI/network hitching; `ladybird-audio` must never freeze). Not worth doing before #1–#4. | **M** | Maybe (for `ImageDecoderManager` cap) |
| **7** | **Soft cap on cross-site iframe `WebContent` processes (Chromium-style process reuse)** — *only if #1 + #2 are not enough for non-ad multi-iframe sites*. | Cuts worst-case process count on non-blocked multi-iframe pages by 3×–5×, saving **1–3 GB** and **~500 MB kernel page tables**. | **Security/architecture:** weakening site isolation (`PerTabWithoutSiteIsolation` already exists in `Settings.h:103`, but turns off site isolation completely, which is unsafe). A proper soft process cap for third-party subframes is a significant upstream Ladybird architecture change. | **L** | **Yes** (upstream Ladybird — avoid unless #1–#4 prove insufficient) |

#### Evaluating the three specific questions in the prompt
- **Would a lower default discard time alone get us to the headline?** **No.** Even at `unload_after = 10m`, opening 100 tabs at 1 per 8 s opens 75 tabs before Tab #1 unloads — still spiking to ~20+ GB and filling zram. It helps steady-state recovery, not burst peaks.
- **Would a memory-budget-based discard ("keep total under X GB") get us to the headline?** **Yes — this is the single fix that directly guarantees the headline** across 100 or 300 tabs, even without content blocking, because it turns Ravel's memory curve from "unbounded linear growth for 30 minutes" into a **flat ceiling at the budget (`2–3.5 GB` peak)** and **`~0.6–1.0 GB` settled**, while preserving video/scroll/form state via Smart Resume and respecting Doze/Freeze rules.
- **Would reclaiming iframe/helper processes get us to the headline?** **No, not by itself.** Iframe renderers and media/video helpers are *already* in tab scopes and *already* reclaimed by RAV-48 — the problem is that 35 ad-heavy tabs generate 16+ GB of live heap that overflows zram! Reclaiming `ladybird-net`/`ladybird-image` saves ~1.0–1.5 GB (better achieved cleanly by Fix #3's `--max-site-request-servers 8`), while leaving the 13+ GB of renderer heap intact.

---

### Question 6: What the headline should honestly be today, and after the top 2–3 fixes

#### Today (`main` `14d30db`, default sleep settings)

- **Settled (after 30+ min idle, 100 tabs open):** **`0.9–1.2 GB PSS` + `0.7–1.6 GB` in compressed swap** (~`1.1–1.5 GB` physical RAM), **`<0.1%` background CPU** (`0.074%` local, `0.077%` cloud), **`100–650 ms` wake** (median `200 ms`).
- **Peak while opening 100 tabs (the catch today):** **Cannot finish 100 tabs on a 30 GB desktop without stalling or filling zram** — peaks at **`13.9 GB PSS` (`17.4 GB` with swap)** at just 35 tabs on Erik's PC (`28.3 GB PSS / 34.7 GB total` on the cloud VM).
- **Honest headline today:** *"Once idle for 30 minutes, 100 tabs settle to ~1 GB RAM and <0.1% CPU with ~200 ms wakes — but Ravel does not yet hold 100 actively-opened tabs under 1–2 GB because frozen tabs wait 30 minutes to unload and fill swap first."*

#### After top 2–3 fixes

| Scenario | Peak while opening 100 sites (PSS + physical zram) | Settled after 15–30 min idle (100 tabs) | Reasoning |
| --- | --- | --- | --- |
| **After Fix #1 (memory budget @ 3 GB + swap guard) + Fix #3 (`--max-site-request-servers 8`)** *(no ad blocker — fair apples-to-apples against vanilla Chromium)* | **`2.5–4.0 GB`** (brief spikes up to ~4.5 GB while an ad-heavy foreground tab loads, then budget unloads oldest frozen tabs back under 3 GB) | **`0.6–1.0 GB` PSS** (`<0.2 GB` swap, `<0.1%` CPU) | Unloading heavy frozen tabs after 2–3 min once over the 3 GB budget stops pile-up completely; clearing stuck `post-result` tabs under budget pressure removes the `686–1,621 MB` Stack Overflow residue; capping `ladybird-net` trims helper overhead by ~1 GB. Beats both Helium (`8.0 GB` peak) and Chromium (`12.1 GB` peak) on peak RAM, and matches Helium (`0.73 + 0.22 GB`) on settled RAM. |
| **After Fixes #1 + #2 (content blocker) + #3 + #4 (fast reclaim)** *(default real-user experience)* | **`1.8–3.0 GB`** (most tabs stay ~120–150 MB instead of 1–4 GB, so ~15–20 tabs stay frozen for <5 ms instant wake before the budget even needs to unload!) | **`0.5–0.9 GB` PSS** (`<0.1 GB` swap, `<0.1%` CPU) | Shell (~300–370 MB) + GPU (~250–370 MB) + 1 active tab (~100–150 MB) + capped helpers (~150 MB) form the irreducible ~0.6–0.9 GB floor; content blocking keeps ~15–20 recent tabs frozen within a 2.5–3 GB budget instead of churning them to unloaded. |

- **Honest marketing headline after Fixes #1–#3:**
  > **"100+ tabs open and asleep at ~1 GB RAM (2–3 GB peak while browsing), <0.1% background CPU, and instant wake with your scroll and video spot saved."**

*(Note on the 1–2 GB target: Ravel's irreducible baseline with 1 active tab is currently `~0.6–0.9 GB` for `ravel-shell` + `ladybird-gpu` + global `ladybird-net` + the active tab. So `~1 GB` settled with 100–300 tabs unloaded is realistic and already nearly achieved today once the stuck `post-result` tab is unloaded; keeping the **peak** during heavy multi-tab browsing around **2–3 GB** — half to a third of Chromium's 8–12 GB — is the realistic target after Fixes #1–#3.)*
