Samples: 54 (every 30 s); soak phase from 7.0 min; steady window 17.0–26.5 min of run time.

Each row counts tab-samples of tabs with a renderer in a cgroup scope. Since the RAV-48 soak fix every renderer has its own scope, labelled with the tabs it serves (user.ravel.tabs), so a renderer shared by same-site tabs counts for each of them; with older shells (one scope per tab) it lived in one of their scopes and the others ("riders", no process of their own) are counted in the last column only.


**Per-tab memory by state, whole soak**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 40 | 112.6 | 150.0 | 150.9 | 117.5 | 0.1 | 2 | 0 |
| awake | 50 | 408.2 | 468.4 | 2745.4 | 425.4 | 0.0 | 2 | 0 |
| doze | 120 | 74.2 | 135.0 | 419.8 | 78.2 | 104.9 | 1 | 0 |
| frozen | 483 | 15.7 | 244.5 | 2751.4 | 18.5 | 108.7 | 1 | 0 |
| unloaded | 907 | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | 0 | 0 |

**Per-tab memory by state, steady window**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 20 | 112.7 | 112.7 | 112.7 | 117.5 | 0.1 | 2 | 0 |
| awake | 20 | 423.0 | 436.4 | 456.7 | 440.9 | 0.0 | 2 | 0 |
| doze | 60 | 52.5 | 131.0 | 131.0 | 53.9 | 122.7 | 1 | 0 |
| frozen | 100 | 15.6 | 189.8 | 189.8 | 18.5 | 232.4 | 1 | 0 |
| unloaded | 600 | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | 0 | 0 |

**Every tab at 26.5 min**

| Tab | Site | Space | Kind | Level | State | Private MB | PSS MB | Swapped MB | Processes |
| --- | --- | --- | --- | --- | --- | ---: | ---: | ---: | ---: |
| GNU (home) | gnu.org | Personal | today | unload 5m | active | 112.7 | 117.3 | 0.1 | 2 |
| GitHub Status (always awake) | githubstatus.com | Work | today | always-awake | awake | 407.3 | 424.4 | 0.0 | 2 |
| Lightning map (live) | blitzortung.org | Personal | pinned | doze | doze | 77.3 | 82.2 | 278.7 | 4 |
| Element (chat, doze) | element.io | Personal | essential | doze | doze | 45.4 | 48.8 | 127.7 | 1 |
| Wikimedia live edits | wikimedia.org | Personal | pinned | doze | doze | 23.0 | 24.3 | 80.1 | 1 |
| Stack Overflow | stackoverflow.com | Research | today | unload 5m | frozen | 189.8 | 226.0 | 1799.1 | 28 |
| Probe: essential scroll | 127.0.0.2 | Personal | essential | freeze | frozen | 15.7 | 18.4 | 108.7 | 2 |
| GitHub: Ladybird | github.com | Personal | essential | freeze | frozen | 15.5 | 20.2 | 232.4 | 1 |
| Hacker News | ycombinator.com | Personal | essential | freeze | frozen | 15.4 | 16.7 | 59.2 | 1 |
| Wikipedia | wikipedia.org | Personal | essential | freeze | frozen | 0.1 | 3.3 | 247.2 | 1 |
| Probe: scroll | 127.0.0.4 | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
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
| Probe: paused video | 127.0.0.5 | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (paused) | youtube.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Photopea | photopea.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| r/linux | reddit.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| TodoMVC React | todomvc.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| CNN Lite | cnn.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Excalidraw | excalidraw.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| AP News | apnews.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroup v2 docs | kernel.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Python asyncio | python.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Rust std | rust-lang.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroups | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| MDN JavaScript | mozilla.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ladybird issues | github.com | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Guardian | theguardian.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Linux kernel | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Probe: playing video | 127.0.0.3 | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (playing) | youtube.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| BBC News | bbc.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |

**Whole browser (soak phase)**

Slope after settling: least-squares slope from 27 min to the end (0 samples, 0.0 h).

| Measure | min | median | max | slope per hour | slope per hour after settling | settled start → end |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| Total PSS MB | 2038.0 | 2258.8 | 17006.7 | -39933.95 | – | – |
| Total private MB | 1911.8 | 2143.7 | 16693.3 | -39605.62 | – | – |
| Total swapped MB | 2787.9 | 2989.2 | 8012.7 | -8563.56 | – | – |
| Tabs private MB | 856.2 | 1055.4 | 13596.0 | -34645.63 | – | – |
| Shell PSS MB | 367.6 | 390.3 | 480.2 | -248.48 | – | – |
| Network helper PSS MB | 215.8 | 222.1 | 1339.2 | -2641.14 | – | – |
| Image decoder PSS MB | 17.2 | 17.7 | 207.8 | -267.15 | – | – |
| GPU process PSS MB | 349.2 | 376.5 | 571.6 | -458.97 | – | – |
| Renderers outside tab scopes PSS MB | 0.0 | 0.0 | 0.0 | 0.00 | – | – |
| Media helper processes PSS MB | 105.4 | 110.3 | 609.2 | -1191.17 | – | – |
| Media helpers outside tab scopes | 5.0 | 5.0 | 17.0 | -29.45 | – | – |
| Renderers' anonymous memory MB | 844.9 | 1043.0 | 13604.6 | -34836.32 | – | – |
| …of which charged to tab scopes MB | 491.6 | 702.0 | 11959.9 | -31669.72 | – | – |
| Anonymous memory charged to the shell's cgroup MB | 1326.7 | 1331.0 | 4649.0 | -7548.09 | – | – |
| Processes | 65.0 | 65.0 | 299.0 | -571.96 | – | – |
| Threads | 1185.0 | 1190.0 | 5659.0 | -10851.24 | – | – |
| CPU % of one core | 0.2 | 1.3 | 37.3 | -30.02 | – | – |
| Shell open files | 580.0 | 582.0 | 2518.0 | -4819.07 | – | – |
| Shell pipes | 260.0 | 260.0 | 1188.0 | -2278.76 | – | – |
| Shell sockets | 141.0 | 141.0 | 605.0 | -1139.21 | – | – |
| Shell deleted/shm files | 98.0 | 99.5 | 450.0 | -901.08 | – | – |
| Shell pidfds | 45.0 | 45.0 | 230.0 | -491.38 | – | – |
| Open files, whole browser | 3923.0 | 3945.5 | 18460.0 | -34944.03 | – | – |
| Shell answer time ms | 1.1 | 2.1 | 6.1 | -2.73 | – | – |

**Waking tabs (palette socket, the launcher path)**

Frozen tabs woken: 1; thaw measured 1 times; median 5.61 ms, p95 5.61 ms, max 5.61 ms; under 50 ms: 1/1. Thaw time is from sending the palette command until the tab's cgroup reports `frozen 0`.

| Run min | Tab | Before | Thaw ms | Command ms | Renderer back ms | Probe | Scroll before → after | Video s before → after | Resume |
| ---: | --- | --- | ---: | ---: | ---: | --- | --- | --- | --- |
| 15.9 | GitHub: Ladybird | frozen | 5.61 | 48.8 | – |  |  |  |  |

**Agent reads (`ravel read --space automation`)**

2/2 reads returned content; median 4.0 s. Reader peak PSS up to 509 MB; 10 s after each read: at most 0 reader processes left and at most 0 Automation Space tabs.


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

2 cloud-test runs overlapped the soak phase, covering 20 of 20 min (100%). Source: activity.csv (run-lock holder every 30 s).

| Cloud-test run | From (run min) | To (run min) |
| --- | ---: | ---: |
| 2d64dcb-20261216-041540-1753591 | 7.0 | 9.1 |
| 30d0c27-20261216-042010-1767040 | 9.1 | 26.5 |

| Measure (soak phase) | With a cloud-test running | Without | n with | n without |
| --- | ---: | ---: | ---: | ---: |
| VM load average (1 min) | 16.5 | – | 40 | 0 |
| VM MemAvailable GB | 20.6 | – | 40 | 0 |
| CPU used by everything but the soak, % of one core | 1590 | – | 39 | 0 |
| Memory PSI some avg10 %, max | 5.04 | – | 39 | 0 |
| Memory PSI full avg10 %, max | 3.01 | – | 39 | 0 |
| CPU PSI some avg10 % | 0.6 | – | 39 | 0 |
| Browser CPU % of one core | 1.3 | – | 40 | 0 |
| Shell answer time ms | 2.1 | – | 40 | 0 |
| Shell answer time ms, p95 | 2.4 | – | 40 | 0 |
| Thaw ms | 5.61 | – | 1 | 0 |
| Thaw ms, max | 5.61 | – | 1 | 0 |
| Wake command ms | 48.8 | – | 1 | 0 |
| Unloaded tab → renderer back ms | – | – | 0 | 0 |
| Agent read s | 4.0 | – | 2 | 0 |

Tabs that went to unloaded in the soak phase: 30 (30 while a cloud-test ran). Memory-pressure (PSI) unloads by Ravel among them: 0; the rest are sleep timers, `ravel sleep-tab` or closes by the soak.

Sudden changes in whole-browser PSS (more than 400 MB between two samples): 7, 7 of them while a cloud-test ran.

| Run min | Change MB | Cloud-test running | Soak actions and tab state changes in the same 30 s |
| ---: | ---: | --- | --- |
| 7.5 | -1080 | yes | Stack Overflow awake→frozen; web.dev awake→frozen; docs.rs tokio awake→frozen; NPR awake→frozen; AP News frozen→unloaded |
| 9.5 | -474 | yes | Photopea frozen→unloaded; TodoMVC React frozen→unloaded; Excalidraw frozen→unloaded |
| 10.0 | -1060 | yes | Probe: paused vide frozen→unloaded |
| 10.5 | -2765 | yes | – |
| 11.0 | -3562 | yes | The Verge frozen→unloaded |
| 11.5 | -2842 | yes | web.dev frozen→unloaded; docs.rs tokio frozen→unloaded; NPR frozen→unloaded; Probe: playing vid frozen→unloaded; YouTube (playing) frozen→unloaded; BBC News frozen→unloaded |
| 12.0 | -2052 | yes | Probe: scroll frozen→unloaded; Ars Technica frozen→unloaded; cgroups frozen→unloaded; The Guardian frozen→unloaded; Linux kernel frozen→unloaded |
