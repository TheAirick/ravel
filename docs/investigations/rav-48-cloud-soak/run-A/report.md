Samples: 134 (every 30 s); soak phase from 7.0 min; steady window 57.0–66.5 min of run time.

Each row counts tab-samples of tabs that own a renderer (its processes are in the tab's own cgroup scope). Same-site tabs share one renderer, which lives in one of their scopes; the others ("riders") have no process of their own and are counted in the last column only.


**Per-tab memory by state, whole soak**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 120 | 89.6 | 89.9 | 264.2 | 91.1 | 0.0 | 1 | 0 |
| awake | 159 | 525.1 | 649.7 | 3338.3 | 554.1 | 0.0 | 2 | 3 |
| doze | 358 | 44.4 | 78.1 | 341.0 | 47.0 | 128.2 | 1 | 0 |
| frozen | 919 | 131.3 | 1934.4 | 3590.5 | 133.4 | 59.6 | 1 | 71 |
| unloaded | 3170 | 0.0 | 0.0 | 528.9 | 0.0 | 0.0 | 0 | 0 |

**Per-tab memory by state, steady window**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 20 | 89.5 | 89.6 | 89.6 | 91.1 | 0.0 | 1 | 0 |
| awake | 20 | 647.6 | 649.2 | 651.0 | 669.4 | 0.0 | 2 | 0 |
| doze | 60 | 43.3 | 44.0 | 48.2 | 45.1 | 129.2 | 1 | 0 |
| frozen | 116 | 131.8 | 1934.4 | 1934.4 | 135.4 | 74.2 | 1 | 0 |
| unloaded | 584 | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | 0 | 0 |

**Every tab at 66.5 min**

| Tab | Site | Space | Kind | Level | State | Private MB | PSS MB | Swapped MB | Processes |
| --- | --- | --- | --- | --- | --- | ---: | ---: | ---: | ---: |
| GNU (home) | gnu.org | Personal | today | unload 5m | active | 89.6 | 91.3 | 0.0 | 1 |
| GitHub Status (always awake) | githubstatus.com | Work | today | always-awake | awake | 648.8 | 679.5 | 0.0 | 2 |
| Lightning map (live) | blitzortung.org | Personal | pinned | doze | doze | 43.9 | 48.5 | 210.4 | 3 |
| Element (chat, doze) | element.io | Personal | essential | doze | doze | 43.1 | 45.1 | 129.2 | 1 |
| Wikimedia live edits | wikimedia.org | Personal | pinned | doze | doze | 12.9 | 13.9 | 90.4 | 1 |
| Stack Overflow | stackoverflow.com | Research | today | unload 5m | frozen | 1934.4 | 1956.5 | 84.7 | 27 |
| Wikipedia | wikipedia.org | Personal | essential | freeze | frozen | 257.6 | 265.2 | 74.2 | 1 |
| GitHub: Ladybird | github.com | Personal | essential | freeze | frozen | 131.8 | 135.8 | 133.5 | 1 |
| Hacker News | ycombinator.com | Personal | essential | freeze | frozen | 13.7 | 15.0 | 53.5 | 1 |
| Probe: essential scroll | 127.0.0.2 | Personal | essential | freeze | frozen | 10.3 | 12.4 | 58.6 | 1 |
| Probe: playing video | 127.0.0.3 | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Probe: scroll | 127.0.0.4 | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| AP News | apnews.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Linux kernel | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Probe: paused video | 127.0.0.5 | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ars Technica | arstechnica.com | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| web.dev | web.dev | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| docs.rs tokio | docs.rs | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| NPR | npr.org | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Verge | theverge.com | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| LWN | lwn.net | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| zram | wikipedia.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Nature | nature.com | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| OpenStreetMap | openstreetmap.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| arXiv cs.OS | arxiv.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (paused) | youtube.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Photopea | photopea.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| r/linux | reddit.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| TodoMVC React | todomvc.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| CNN Lite | cnn.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Excalidraw | excalidraw.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroup v2 docs | kernel.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Python asyncio | python.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroups | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Guardian | theguardian.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Rust std | rust-lang.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (playing) | youtube.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| MDN JavaScript | mozilla.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| BBC News | bbc.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ladybird issues | github.com | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |

**Whole browser (soak phase)**

Slope after settling: least-squares slope from 27 min to the end (80 samples, 0.7 h).

The ± is a 95% interval allowing for autocorrelation (residuals as AR(1); n_eff is the effective number of independent samples). A falling trend, such as tabs reaching their unload timers, can hide a smaller leak inside it, so the upper bound is the most growth the data rules out, not a leak floor.

| Measure | min | median | max | slope per hour | slope per hour after settling (± 95%) | n_eff | 95% upper bound per hour | settled start → end |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Total PSS MB | 4071.4 | 5418.6 | 23592.0 | -6504.69 | -2811.7 ± 4883.4 | 6 | 2071.7 | 5479 → 4307 |
| Total private MB | 3941.8 | 5314.8 | 23269.3 | -6503.51 | -2807.3 ± 4932.1 | 5 | 2124.8 | 5351 → 4174 |
| Total swapped MB | 1114.7 | 2069.6 | 7132.1 | -3207.42 | -2296.7 ± 23274.8 | 3 | 20978.1 | 2538 → 1160 |
| Tabs private MB | 3148.6 | 4415.4 | 19131.6 | -5701.43 | -2683.2 ± 4928.2 | 5 | 2245.0 | 4420 → 3251 |
| Shell PSS MB | 214.4 | 273.3 | 498.4 | 19.92 | 22.9 ± 19.2 | 13 | 42.1 | 269 → 280 |
| Network helper PSS MB | 185.2 | 257.5 | 1342.4 | -417.54 | -134.7 ± 225.5 | 5 | 90.8 | 258 → 202 |
| Image decoder PSS MB | 8.4 | 30.1 | 369.3 | -115.84 | -68.0 ± 26.5 | 41 | -41.5 | 52 → 8 |
| GPU process PSS MB | 169.9 | 253.2 | 559.9 | 16.53 | 21.6 ± 30.3 | 11 | 52.0 | 234 → 253 |
| Renderers outside tab scopes PSS MB | 60.0 | 79.7 | 855.1 | -182.39 | -5.0 ± 24.7 | 10 | 19.7 | 90 → 79 |
| Media helper processes PSS MB | 74.1 | 153.6 | 883.9 | -137.42 | 48.6 ± 190.8 | 9 | 239.3 | 86 → 154 |
| Media helpers outside tab scopes | 8.0 | 10.0 | 27.0 | -8.37 | -1.6 ± 3.6 | 11 | 2.0 | 10 → 10 |
| Renderers' anonymous memory MB | 3208.0 | 4462.6 | 19796.9 | -5860.41 | -2680.5 ± 4907.6 | 5 | 2227.1 | 4475 → 3309 |
| …of which charged to tab scopes MB | 703.3 | 887.0 | 4850.5 | -625.38 | 105.9 ± 923.6 | 7 | 1029.5 | 793 → 1057 |
| Anonymous memory charged to the shell's cgroup MB | 2704.5 | 4038.6 | 17442.2 | -5632.41 | -2709.8 ± 6008.7 | 5 | 3299.0 | 4138 → 2862 |
| Processes | 63.0 | 102.0 | 284.0 | -136.39 | -73.4 ± 529.4 | 4 | 456.1 | 106 → 67 |
| Threads | 1176.0 | 2008.5 | 5247.0 | -2602.15 | -1521.3 ± 11310.0 | 4 | 9788.6 | 2009 → 1208 |
| CPU % of one core | 0.2 | 1.0 | 45.5 | -6.17 | -6.9 ± 6.4 | 55 | -0.5 | 1 → 1 |
| Shell open files | 557.0 | 874.0 | 2355.0 | -1088.35 | -577.0 ± 4719.2 | 3 | 4142.2 | 882 → 582 |
| Shell pipes | 254.0 | 410.0 | 1118.0 | -530.27 | -283.9 ± 2088.9 | 4 | 1805.0 | 416 → 266 |
| Shell sockets | 138.0 | 217.0 | 576.0 | -267.67 | -143.8 ± 1059.1 | 4 | 915.3 | 220 → 144 |
| Shell deleted/shm files | 96.0 | 142.5 | 434.0 | -186.09 | -83.0 ± 174.8 | 4 | 91.8 | 144 → 102 |
| Shell pidfds | 39.0 | 72.0 | 191.0 | -102.96 | -65.7 ± 437.5 | 4 | 371.8 | 72 → 40 |
| Open files, whole browser | 3774.0 | 6504.0 | 16991.0 | -8452.77 | -4962.5 ± 36975.0 | 4 | 32012.4 | 6506 → 3917 |
| Shell answer time ms | 1.0 | 2.0 | 7.2 | -0.82 | -0.3 ± 3.5 | 7 | 3.2 | 2 → 2 |

**Waking tabs (palette socket, the launcher path)**

Frozen tabs woken: 6; thaw measured 6 times; median 0.79 ms, p95 3.84 ms, max 4.67 ms; under 50 ms: 6/6. Thaw time is from sending the palette command until the tab's cgroup reports `frozen 0`.

| Run min | Tab | Before | Thaw ms | Command ms | Renderer back ms | Probe | Scroll before → after | Video s before → after | Resume |
| ---: | --- | --- | ---: | ---: | ---: | --- | --- | --- | --- |
| 15.9 | Hacker News | frozen | 4.67 | 60.3 | – |  |  |  |  |
| 19.5 | Probe: paused video | unloaded | – | 15.8 | 70 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 23.0 | Lightning map (live) | doze | – | 4.1 | – |  |  |  |  |
| 26.5 | Probe: essential scroll | frozen | 0.68 | 3.6 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 30.0 | Linux kernel | unloaded | – | 9.0 | 69 |  |  |  |  |
| 33.5 | AP News | frozen | 1.37 | 25.3 | – |  |  |  |  |
| 37.1 | Probe: scroll | unloaded | – | 7.8 | 68 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 40.6 | Wikipedia | frozen | 0.64 | 2.6 | – |  |  |  |  |
| 44.1 | Probe: paused video | unloaded | – | 3.9 | 58 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 47.6 | Probe: essential scroll | frozen | 0.90 | 14.3 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 51.1 | Wikipedia | frozen | 0.62 | 2.5 | – |  |  |  |  |
| 54.7 | Probe: playing video | unloaded | – | 4.1 | 58 | vid-play | 1234 → 1234 | 645.07 → 645.07 | ok |

**Agent reads (`ravel read --space automation`)**

10/10 reads returned content; median 2.3 s. Reader peak PSS up to 574 MB; 10 s after each read: at most 0 reader processes left and at most 0 Automation Space tabs.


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

At the end the shell was running; SIGTERM exit code 0; tab scopes left behind: 0 (0 processes, 0 frozen).


**Sharing the VM with other workers' cloud-tests**

4 cloud-test runs overlapped the soak phase, covering 48 of 60 min (81%). Source: other-tests.csv (cloud-test run directories).

| Cloud-test run | From (run min) | To (run min) |
| --- | ---: | ---: |
| 878447d-20261215-200620-1051298 | 7.7 | 25.4 |
| d29f538-20261215-202448-1069898 | 26.2 | 41.1 |
| fe549aa-20261215-204007-1071823 | 41.4 | 45.3 |
| ecb4f33-20261215-205341-1144565 | 55.0 | 66.5 |

| Measure (soak phase) | With a cloud-test running | Without (other builds may still run) | n with | n without |
| --- | ---: | ---: | ---: | ---: |
| VM load average (1 min) | 17.8 | 1.6 | 96 | 24 |
| VM MemAvailable GB | 18.3 | 26.2 | 96 | 24 |
| Browser CPU % of one core | 1.0 | 1.1 | 96 | 24 |
| Shell answer time ms | 2.1 | 1.2 | 96 | 24 |
| Shell answer time ms, p95 | 2.6 | 2.2 | 96 | 24 |
| Thaw ms | 1.03 | 0.76 | 4 | 2 |
| Thaw ms, max | 4.67 | 0.90 | 4 | 2 |
| Wake command ms | 7.8 | 4.1 | 9 | 3 |
| Unloaded tab → renderer back ms | 69 | 58 | 4 | 1 |
| Agent read s | 1.8 | 2.8 | 8 | 2 |

Tabs that went to unloaded in the soak phase: 35 (34 while a cloud-test ran). Memory-pressure (PSI) unloads by Ravel among them: 0; the rest are sleep timers, `ravel sleep-tab` or closes by the soak.

Sudden changes in whole-browser PSS (more than 400 MB between two samples): 10, 10 of them while a cloud-test ran.

| Run min | Change MB | Cloud-test running | Soak actions and tab state changes in the same 30 s |
| ---: | ---: | --- | --- |
| 8.0 | -1382 | yes | Probe: scroll awake→frozen; Ars Technica awake→frozen; YouTube (paused) frozen→unloaded; r/linux frozen→unloaded; CNN Lite frozen→unloaded; YouTube (playing) frozen→awake |
| 8.5 | -6170 | yes | YouTube (playing) awake→frozen |
| 9.0 | -2160 | yes | agent_read |
| 9.5 | -810 | yes | agent_read; Photopea frozen→unloaded; TodoMVC React frozen→unloaded; Excalidraw frozen→unloaded |
| 10.0 | -995 | yes | Probe: paused vide frozen→unloaded |
| 11.0 | -1373 | yes | The Verge frozen→unloaded |
| 11.5 | -3260 | yes | web.dev frozen→unloaded; docs.rs tokio frozen→unloaded; NPR frozen→unloaded; Probe: playing vid frozen→unloaded; YouTube (playing) frozen→unloaded; BBC News frozen→unloaded |
| 12.0 | -1326 | yes | Probe: scroll frozen→unloaded; Ars Technica frozen→unloaded; cgroups frozen→unloaded; The Guardian frozen→unloaded; Linux kernel frozen→unloaded |
| 33.5 | +798 | yes | wake AP News; AP News frozen→awake |
| 38.5 | -2201 | yes | Probe: scroll awake→frozen; AP News frozen→unloaded |
