Samples: 193 (every 30 s); soak phase from 9.5 min; steady window 78.7–96.0 min of run time.

Each row counts tab-samples of tabs that own a renderer (its processes are in the tab's own cgroup scope). Same-site tabs share one renderer, which lives in one of their scopes; the others ("riders") have no process of their own and are counted in the last column only.


**Per-tab memory by state, whole soak**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 174 | 120.8 | 127.7 | 623.0 | 123.7 | 0.0 | 1 | 0 |
| awake | 291 | 405.1 | 677.8 | 2477.2 | 415.0 | 0.0 | 2 | 13 |
| doze | 513 | 59.9 | 185.1 | 260.9 | 60.9 | 85.4 | 1 | 0 |
| frozen | 1539 | 149.4 | 1945.8 | 2916.7 | 151.6 | 66.0 | 1 | 101 |
| unloaded | 4622 | 0.0 | 0.0 | 222.7 | 0.0 | 0.0 | 0 | 0 |

**Per-tab memory by state, steady window**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 35 | 86.7 | 87.0 | 87.1 | 89.0 | 0.0 | 1 | 0 |
| awake | 57 | 341.7 | 407.9 | 845.5 | 354.0 | 3.9 | 2 | 0 |
| doze | 103 | 41.7 | 112.0 | 112.0 | 43.6 | 135.1 | 1 | 0 |
| frozen | 257 | 189.6 | 1945.6 | 1945.8 | 194.0 | 69.5 | 1 | 4 |
| unloaded | 1023 | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | 0 | 0 |

**Every tab at 96.0 min**

| Tab | Site | Space | Kind | Level | State | Private MB | PSS MB | Swapped MB | Processes |
| --- | --- | --- | --- | --- | --- | ---: | ---: | ---: | ---: |
| GNU (home) | gnu.org | Personal | today | unload 5m | active | 85.5 | 88.5 | 0.0 | 1 |
| GitHub Status (always awake) | githubstatus.com | Work | today | always-awake | awake | 345.8 | 355.7 | 12.7 | 2 |
| Lightning map (live) | blitzortung.org | Personal | pinned | doze | doze | 94.9 | 97.6 | 165.5 | 3 |
| Element (chat, doze) | element.io | Personal | essential | doze | doze | 37.4 | 39.3 | 137.7 | 1 |
| Wikimedia live edits | wikimedia.org | Personal | pinned | doze | doze | 32.4 | 33.5 | 71.4 | 1 |
| NPR | npr.org | Research | today | unload 5m | frozen | 1945.6 | 1971.6 | 679.3 | 41 |
| Stack Overflow | stackoverflow.com | Research | today | unload 5m | frozen | 1441.0 | 1465.7 | 485.0 | 27 |
| Wikipedia | wikipedia.org | Personal | essential | freeze | frozen | 226.0 | 230.1 | 25.3 | 1 |
| GitHub: Ladybird | github.com | Personal | essential | freeze | frozen | 189.6 | 194.0 | 88.1 | 1 |
| Ravel — Start |  | Personal | today | unload 5m | frozen | 69.5 | 74.7 | 4.2 | 1 |
| Probe: paused video | 127.0.0.5 | Work | today | unload 5m | frozen | 64.7 | 70.3 | 7.1 | 1 |
| Probe: essential scroll | 127.0.0.2 | Personal | essential | freeze | frozen | 4.6 | 5.6 | 62.4 | 1 |
| Hacker News | ycombinator.com | Personal | essential | freeze | frozen | 3.6 | 4.5 | 69.5 | 1 |
| cgroup v2 docs | kernel.org | Work | pinned | unload 10m | frozen | 3.3 | 9.2 | 105.3 | 1 |
| Probe: scroll | 127.0.0.4 | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ravel — Start |  | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| CNN Lite | cnn.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ladybird issues | github.com | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| r/linux | reddit.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| zram | wikipedia.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (paused) | youtube.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| docs.rs tokio | docs.rs | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (playing) | youtube.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Python asyncio | python.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Probe: playing video | 127.0.0.3 | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroups | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| arXiv cs.OS | arxiv.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Rust std | rust-lang.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| AP News | apnews.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ars Technica | arstechnica.com | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| OpenStreetMap | openstreetmap.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ravel — Start |  | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| web.dev | web.dev | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Guardian | theguardian.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Verge | theverge.com | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| BBC News | bbc.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Linux kernel | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| LWN | lwn.net | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Nature | nature.com | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Photopea | photopea.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| TodoMVC React | todomvc.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Excalidraw | excalidraw.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| MDN JavaScript | mozilla.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |

**Whole browser (soak phase)**

Slope after settling: least-squares slope from 30 min to the end (134 samples, 1.1 h).

The ± is a 95% interval allowing for autocorrelation (residuals as AR(1); n_eff is the effective number of independent samples). A falling trend, such as tabs reaching their unload timers, can hide a smaller leak inside it, so the upper bound is the most growth the data rules out, not a leak floor.

| Measure | min | median | max | slope per hour | slope per hour after settling (± 95%) | n_eff | 95% upper bound per hour | settled start → end |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Total PSS MB | 5445.5 | 7174.9 | 17249.3 | -3253.12 | -1865.0 ± 2848.1 | 6 | 983.1 | 7074 → 5748 |
| Total private MB | 5300.4 | 7011.0 | 17037.7 | -3242.99 | -1852.4 ± 2840.8 | 6 | 988.4 | 6915 → 5591 |
| Total swapped MB | 1844.3 | 2118.2 | 4582.2 | -543.85 | 315.7 ± 413.4 | 10 | 729.1 | 1982 → 2324 |
| Tabs private MB | 4408.4 | 5613.8 | 13957.7 | -2679.55 | -1403.8 ± 2156.3 | 7 | 752.5 | 5544 → 4555 |
| Shell PSS MB | 266.3 | 314.5 | 346.7 | -0.27 | -26.3 ± 52.7 | 8 | 26.3 | 304 → 272 |
| Network helper PSS MB | 254.8 | 387.0 | 916.6 | -263.67 | -150.7 ± 387.1 | 4 | 236.3 | 385 → 268 |
| Image decoder PSS MB | 8.9 | 10.6 | 350.1 | -16.38 | -7.0 ± 10.8 | 105 | 3.8 | 11 → 9 |
| GPU process PSS MB | 227.0 | 324.8 | 400.1 | -68.12 | -88.0 ± 123.8 | 5 | 35.8 | 332 → 276 |
| Renderers outside tab scopes PSS MB | 78.5 | 88.9 | 798.1 | -77.44 | 5.5 ± 63.6 | 17 | 69.2 | 89 → 83 |
| Media helper processes PSS MB | 99.5 | 301.9 | 533.7 | -121.67 | -184.8 ± 286.1 | 7 | 101.2 | 322 → 184 |
| Media helpers outside tab scopes | 10.0 | 12.0 | 25.0 | -1.78 | -0.3 ± 5.1 | 8 | 4.8 | 12 → 12 |
| Renderers' anonymous memory MB | 4473.1 | 5689.9 | 14437.9 | -2755.46 | -1403.2 ± 2212.4 | 7 | 809.3 | 5623 → 4624 |
| …of which charged to tab scopes MB | 190.4 | 527.7 | 3307.2 | -415.69 | -325.2 ± 1323.5 | 7 | 998.3 | 472 → 241 |
| Anonymous memory charged to the shell's cgroup MB | 4675.3 | 6095.5 | 12785.9 | -2794.24 | -1548.2 ± 1308.0 | 7 | -240.2 | 6096 → 4950 |
| Processes | 107.0 | 116.0 | 286.0 | -37.48 | -3.0 ± 16.1 | 10 | 13.1 | 114 → 114 |
| Threads | 2129.0 | 2220.5 | 5250.0 | -788.25 | -59.3 ± 305.0 | 8 | 245.7 | 2215 → 2211 |
| CPU % of one core | 0.3 | 1.1 | 81.3 | -4.22 | -2.1 ± 3.1 | 75 | 0.9 | 1 → 1 |
| Shell open files | 905.0 | 971.5 | 2297.0 | -305.71 | -25.4 ± 169.4 | 9 | 144.0 | 964 → 959 |
| Shell pipes | 426.0 | 456.0 | 1098.0 | -151.00 | -12.7 ± 74.4 | 8 | 61.7 | 452 → 450 |
| Shell sockets | 224.0 | 239.0 | 562.0 | -75.91 | -6.2 ± 38.9 | 8 | 32.7 | 237 → 236 |
| Shell deleted/shm files | 145.0 | 163.0 | 407.0 | -46.44 | -3.3 ± 49.7 | 9 | 46.4 | 162 → 160 |
| Shell pidfds | 80.0 | 83.0 | 191.0 | -32.18 | -2.7 ± 10.9 | 7 | 8.2 | 83 → 83 |
| Open files, whole browser | 6377.0 | 6755.5 | 16733.0 | -2588.11 | -268.5 ± 901.2 | 9 | 632.7 | 6756 → 6654 |
| Shell answer time ms | 1.0 | 1.3 | 8.1 | 0.07 | 0.0 ± 0.8 | 60 | 0.8 | 1 → 2 |

**Waking tabs (palette socket, the launcher path)**

Frozen tabs woken: 10; thaw measured 10 times; median 0.74 ms, p95 32.64 ms, max 34.39 ms; under 50 ms: 10/10. Thaw time is from sending the palette command until the tab's cgroup reports `frozen 0`.

| Run min | Tab | Before | Thaw ms | Command ms | Renderer back ms | Probe | Scroll before → after | Video s before → after | Resume |
| ---: | --- | --- | ---: | ---: | ---: | --- | --- | --- | --- |
| 18.4 | Hacker News | frozen | 0.70 | 4.3 | – |  |  |  |  |
| 22.5 | Probe: playing video | unloaded | – | 6.0 | 63 | vid-play | 1234 → 1234 | 645.68 → 645.7 | ok |
| 26.7 | Lightning map (live) | doze | – | 4.3 | – |  |  |  |  |
| 28.2 | OpenStreetMap | unloaded | – | 12.5 | 68 |  |  |  |  |
| 30.7 | Probe: playing video | frozen | 0.62 | 3.4 | – | vid-play | 1234 → 1234 | 645.7 → 645.7 | ok |
| 34.1 | cgroups | unloaded | – | 23.5 | 103 |  |  |  |  |
| 34.7 | cgroups | awake | – | 5.4 | – |  |  |  |  |
| 38.7 | OpenStreetMap | frozen | 34.39 | 38.3 | – |  |  |  |  |
| 39.0 | Ars Technica | unloaded | – | 16.3 | 80 |  |  |  |  |
| 42.8 | Probe: playing video | unloaded | – | 9.5 | 70 | vid-play | 1234 → 1234 | 645.7 → 645.7 | ok |
| 46.8 | GitHub: Ladybird | frozen | 0.65 | 3.5 | – |  |  |  |  |
| 50.8 | Probe: paused video | unloaded | – | 4.9 | 60 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 52.9 | arXiv cs.OS | unloaded | – | 9.3 | 65 |  |  |  |  |
| 54.8 | Probe: essential scroll | frozen | 0.53 | 3.3 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 55.8 | Wikimedia live edits | doze | – | 3.8 | – |  |  |  |  |
| 58.8 | GitHub: Ladybird | frozen | 0.60 | 3.6 | – |  |  |  |  |
| 62.9 | Probe: scroll | unloaded | – | 4.3 | 59 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 66.8 | Wikimedia live edits | doze | – | 4.3 | – |  |  |  |  |
| 68.1 | zram | unloaded | – | 8.9 | 66 |  |  |  |  |
| 70.9 | Probe: paused video | frozen | 30.50 | 34.1 | – | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 74.9 | Ravel — Start | unloaded | – | 19.0 | 84 |  |  |  |  |
| 78.9 | Wikipedia | frozen | 0.78 | 12.8 | – |  |  |  |  |
| 81.0 | Element (chat, doze) | doze | – | 9.2 | – |  |  |  |  |
| 83.0 | Probe: scroll | unloaded | – | 5.2 | 62 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 83.8 | cgroup v2 docs | unloaded | – | 9.2 | 64 |  |  |  |  |
| 87.0 | Hacker News | frozen | 1.12 | 7.0 | – |  |  |  |  |
| 91.0 | Probe: paused video | unloaded | – | 18.1 | 78 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 95.0 | Probe: paused video | frozen | 2.32 | 11.9 | – | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |

**Agent reads (`ravel read --space automation`)**

17/17 reads returned content; median 2.6 s. Reader peak PSS up to 534 MB; 10 s after each read: at most 0 reader processes left and at most 0 Automation Space tabs.


**Tab churn**

| Action | Count | Succeeded |
| --- | ---: | ---: |
| agent_open_tab | 3 | 0 |
| close_tab | 5 | 0 |
| open_new_tab | 3 | 3 |
| sleep_tab | 2 | 1 |
| switch_space | 2 | 2 |

**Fuzz-like calls:** 22 calls, 0 with an unexpected outcome.


**Crashes, hangs and other problems**

| Kind | Count |
| --- | ---: |
| shell_crash | 0 |
| shell_hang | 0 |
| palette_unresponsive | 0 |
| freezer_unavailable | 0 |
| unloaded_tab_has_processes | 0 |
| sampler_error | 0 |
| stale_scopes_after_crash | 0 |
| shell log lines that look like a crash | 0 |
| memory guard: waits before opening a tab / pauses of wakes, reads and churn | 2 / 0 |

**Sharing the VM with other workers' cloud-tests**

11 cloud-test runs overlapped the soak phase, covering 78 of 86 min (91%). Source: activity.csv (run-lock holder every 30 s).

| Cloud-test run | From (run min) | To (run min) |
| --- | ---: | ---: |
| 9869821-20261215-210910-1156335 | 11.0 | 20.1 |
| 3d656f8-20261215-212732-1157457 | 20.1 | 24.1 |
| d29f538-20261215-213126-1160086 | 24.1 | 28.1 |
| defd522-20261215-213521-1163016 | 28.2 | 32.2 |
| cdd712a-20261215-213931-1170188 | 32.2 | 48.0 |
| 878447d-20261215-215531-1287588 | 48.6 | 54.6 |
| 9869821-20261215-220728-1259945 | 60.1 | 65.7 |
| 59a380f-20261215-221312-1264903 | 66.2 | 70.2 |
| stale-check-touch | 70.2 | 70.7 |
| 3688820-20261215-221755-1304142 | 70.7 | 86.1 |
| 102ca40-20261215-223324-1305329 | 86.1 | 96.0 |

| Measure (soak phase) | With a cloud-test running | Without (other builds may still run) | n with | n without |
| --- | ---: | ---: | ---: | ---: |
| VM load average (1 min) | 4.0 | 1.8 | 158 | 16 |
| VM MemAvailable GB | 21.2 | 23.8 | 158 | 16 |
| CPU used by everything but the soak, % of one core | 127 | 138 | 157 | 11 |
| Memory PSI some avg10 %, max | 2.11 | 0.18 | 157 | 11 |
| Memory PSI full avg10 %, max | 2.11 | 0.18 | 157 | 11 |
| CPU PSI some avg10 % | 0.0 | 0.2 | 157 | 11 |
| Browser CPU % of one core | 1.1 | 1.0 | 158 | 16 |
| Shell answer time ms | 1.4 | 1.2 | 158 | 16 |
| Shell answer time ms, p95 | 2.5 | 3.3 | 158 | 16 |
| Thaw ms | 0.95 | 0.56 | 8 | 2 |
| Thaw ms, max | 34.39 | 0.60 | 8 | 2 |
| Wake command ms | 9.2 | 3.6 | 25 | 3 |
| Unloaded tab → renderer back ms | 66 | – | 13 | 0 |
| Agent read s | 2.3 | 2.6 | 16 | 1 |

Tabs that went to unloaded in the soak phase: 53 (47 while a cloud-test ran). Memory-pressure (PSI) unloads by Ravel among them: 0; the rest are sleep timers, `ravel sleep-tab` or closes by the soak.

Sudden changes in whole-browser PSS (more than 400 MB between two samples): 21, 18 of them while a cloud-test ran.

| Run min | Change MB | Cloud-test running | Soak actions and tab state changes in the same 30 s |
| ---: | ---: | --- | --- |
| 10.0 | -1404 | no | Stack Overflow awake→frozen; web.dev awake→frozen; docs.rs tokio awake→frozen; Photopea frozen→unloaded |
| 11.5 | -2512 | yes | agent_read; The Verge frozen→unloaded; Probe: playing vid frozen→unloaded; YouTube (playing) frozen→unloaded; BBC News frozen→unloaded |
| 12.0 | -2562 | yes | agent_read; cgroups frozen→unloaded; The Guardian frozen→unloaded; Linux kernel frozen→unloaded |
| 14.0 | -468 | yes | web.dev frozen→unloaded; docs.rs tokio frozen→unloaded; Python asyncio frozen→unloaded; Rust std frozen→unloaded; MDN JavaScript frozen→unloaded |
| 14.5 | -532 | yes | open_new_tab; Probe: scroll frozen→unloaded; Ravel — Start new→awake; Ars Technica frozen→awake; cgroup v2 docs frozen→unloaded |
| 22.0 | +720 | yes | fuzz; AP News frozen→awake |
| 23.0 | +411 | yes | wake Probe: playing vid; GNU (home) awake→active; Probe: playing vid active→awake; AP News awake→frozen |
| 27.0 | -2461 | yes | agent_read; wake Lightning map (liv; GNU (home) awake→active; Lightning map (liv active→awake; AP News frozen→unloaded |
| 39.0 | +690 | yes | wake Ars Technica; wake OpenStreetMap; Ars Technica unloaded→active; OpenStreetMap frozen→awake; GNU (home) active→awake |
| 39.5 | +492 | yes | wake Ars Technica; GNU (home) awake→active; Ars Technica active→awake |
| 44.5 | -739 | yes | Ars Technica frozen→unloaded |
| 53.0 | +544 | yes | wake arXiv cs.OS; Probe: playing vid frozen→unloaded; arXiv cs.OS unloaded→awake; Ars Technica unloaded→awake |
| 55.5 | -425 | no | – |
| 66.0 | +2199 | no | fuzz; CNN Lite unloaded→awake; GitHub: Ladybird frozen→awake; Wikipedia frozen→awake; r/linux unloaded→awake; Ladybird issues unloaded→awake; YouTube (paused) unloaded→awake; Python asyncio unloaded→awake; YouTube (playi |
| 68.5 | -699 | yes | wake zram; GNU (home) awake→active; zram active→awake |
| 71.5 | -441 | yes | agent_read; YouTube (playing) awake→frozen |
| 72.0 | -1113 | yes | agent_read; close_tab; GitHub: Ladybird awake→frozen; Probe: paused vide awake→frozen; Ladybird issues awake→frozen |
| 76.0 | -504 | yes | Ravel — Start awake→frozen; Probe: paused vide frozen→unloaded; YouTube (playing) frozen→unloaded; Python asyncio frozen→unloaded; arXiv cs.OS frozen→unloaded; Rust std frozen→unloaded |
| 81.0 | +544 | yes | wake Element (chat, doz; Element (chat, doz doze→awake; Ladybird issues frozen→unloaded |
| 81.5 | -493 | yes | wake Element (chat, doz |
| 88.0 | -438 | yes | sleep_tab; Hacker News awake→frozen; Probe: scroll frozen→unloaded |
