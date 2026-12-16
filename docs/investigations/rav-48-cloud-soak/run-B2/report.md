Samples: 394 (every 30 s); soak phase from 7.0 min; steady window 158.6–196.5 min of run time.

Each row counts tab-samples of tabs that own a renderer (its processes are in the tab's own cgroup scope). Same-site tabs share one renderer, which lives in one of their scopes; the others ("riders") have no process of their own and are counted in the last column only.


**Per-tab memory by state, whole soak**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 380 | 88.8 | 131.0 | 1826.6 | 90.8 | 0.0 | 1 | 0 |
| awake | 577 | 458.4 | 695.3 | 3057.0 | 465.4 | 11.1 | 2 | 7 |
| doze | 1116 | 45.8 | 164.3 | 247.1 | 48.9 | 105.4 | 1 | 0 |
| frozen | 2661 | 67.5 | 1468.5 | 3220.4 | 70.5 | 93.3 | 1 | 76 |
| unloaded | 11626 | 0.0 | 0.0 | 368.6 | 0.0 | 0.0 | 0 | 0 |

**Per-tab memory by state, steady window**

| State | Tab-samples | Private MB median | p90 | max | PSS MB median | Swapped (zram) MB median | Processes median | Same-site riders |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| active | 76 | 116.8 | 117.0 | 1725.7 | 121.0 | 0.0 | 1 | 0 |
| awake | 114 | 588.8 | 695.4 | 1685.9 | 598.4 | 10.8 | 2 | 2 |
| doze | 219 | 40.4 | 106.2 | 114.7 | 43.5 | 136.4 | 1 | 0 |
| frozen | 403 | 51.6 | 1442.7 | 1687.0 | 55.3 | 125.3 | 1 | 6 |
| unloaded | 2524 | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | 0 | 0 |

**Every tab at 196.5 min**

| Tab | Site | Space | Kind | Level | State | Private MB | PSS MB | Swapped MB | Processes |
| --- | --- | --- | --- | --- | --- | ---: | ---: | ---: | ---: |
| Probe: scroll | 127.0.0.4 | Personal | today | unload 5m | active | 63.5 | 67.2 | 10.6 | 1 |
| GitHub Status (always awake) | githubstatus.com | Work | today | always-awake | awake | 663.2 | 670.8 | 10.0 | 2 |
| GNU (home) | gnu.org | Personal | today | unload 5m | awake | 116.8 | 120.9 | 0.0 | 1 |
| Lightning map (live) | blitzortung.org | Personal | pinned | doze | doze | 106.2 | 112.3 | 140.3 | 3 |
| Element (chat, doze) | element.io | Personal | essential | doze | doze | 40.5 | 43.7 | 138.1 | 1 |
| Wikimedia live edits | wikimedia.org | Personal | pinned | doze | doze | 31.9 | 34.1 | 69.1 | 1 |
| Stack Overflow | stackoverflow.com | Research | today | unload 5m | frozen | 1442.7 | 1489.3 | 464.7 | 27 |
| GitHub: Ladybird | github.com | Personal | essential | freeze | frozen | 131.4 | 135.1 | 125.3 | 1 |
| Linux kernel | wikipedia.org | Personal | pinned | unload 10m | frozen | 66.2 | 70.2 | 214.6 | 1 |
| Probe: essential scroll | 127.0.0.2 | Personal | essential | freeze | frozen | 34.3 | 36.3 | 30.6 | 1 |
| Hacker News | ycombinator.com | Personal | essential | freeze | frozen | 4.3 | 6.2 | 61.0 | 1 |
| Wikipedia | wikipedia.org | Personal | essential | freeze | frozen | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (paused) | youtube.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Probe: paused video | 127.0.0.5 | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Probe: playing video | 127.0.0.3 | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ravel — Start |  | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroups | wikipedia.org | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Nature | nature.com | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| AP News | apnews.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| NPR | npr.org | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ravel — Start |  | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ravel — Start |  | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ars Technica | arstechnica.com | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| OpenStreetMap | openstreetmap.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ravel — Start |  | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| web.dev | web.dev | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| docs.rs tokio | docs.rs | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Verge | theverge.com | Research | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| LWN | lwn.net | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| zram | wikipedia.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| arXiv cs.OS | arxiv.org | Research | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| r/linux | reddit.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Photopea | photopea.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| CNN Lite | cnn.com | Personal | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| TodoMVC React | todomvc.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Excalidraw | excalidraw.com | Work | today | unload 5m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| The Guardian | theguardian.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| YouTube (playing) | youtube.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| cgroup v2 docs | kernel.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Python asyncio | python.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| BBC News | bbc.com | Personal | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Rust std | rust-lang.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| MDN JavaScript | mozilla.org | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |
| Ladybird issues | github.com | Work | pinned | unload 10m | unloaded | 0.0 | 0.0 | 0.0 | 0 |

**Whole browser (soak phase)**

Slope after settling: least-squares slope from 27 min to the end (340 samples, 2.8 h).

The ± is a 95% interval allowing for autocorrelation (residuals as AR(1); n_eff is the effective number of independent samples). A falling trend, such as tabs reaching their unload timers, can hide a smaller leak inside it, so the upper bound is the most growth the data rules out, not a leak floor.

| Measure | min | median | max | slope per hour | slope per hour after settling (± 95%) | n_eff | 95% upper bound per hour | settled start → end |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Total PSS MB | 3409.9 | 4954.2 | 18334.6 | -2041.43 | -1145.6 ± 417.8 | 19 | -727.8 | 6964 → 3950 |
| Total private MB | 3253.2 | 4792.9 | 18037.3 | -2031.58 | -1140.9 ± 415.6 | 19 | -725.3 | 6796 → 3780 |
| Total swapped MB | 1116.2 | 1566.3 | 3848.9 | -76.70 | -28.7 ± 147.6 | 14 | 118.9 | 1211 → 1479 |
| Tabs private MB | 2342.2 | 3813.3 | 14718.6 | -1708.70 | -957.5 ± 364.6 | 18 | -592.9 | 5207 → 2785 |
| Shell PSS MB | 320.8 | 348.8 | 478.2 | -22.83 | -16.2 ± 14.1 | 13 | -2.0 | 421 → 332 |
| Network helper PSS MB | 141.1 | 219.5 | 929.4 | -122.74 | -67.6 ± 36.8 | 10 | -30.8 | 356 → 170 |
| Image decoder PSS MB | 0.0 | 0.0 | 333.3 | -28.00 | -6.2 ± 3.1 | 237 | -3.1 | 30 → 0 |
| GPU process PSS MB | 231.2 | 303.5 | 401.5 | -6.01 | -1.4 ± 17.1 | 14 | 15.7 | 314 → 280 |
| Renderers outside tab scopes PSS MB | 82.3 | 95.8 | 1965.3 | -36.37 | -2.8 ± 8.7 | 161 | 5.9 | 135 → 92 |
| Media helper processes PSS MB | 34.2 | 194.1 | 654.4 | -110.97 | -88.1 ± 58.2 | 14 | -29.8 | 390 → 199 |
| Media helpers outside tab scopes | 5.0 | 10.0 | 31.0 | -3.27 | -2.1 ± 1.5 | 13 | -0.5 | 12 → 10 |
| Renderers' anonymous memory MB | 2422.1 | 3884.8 | 15376.6 | -1740.71 | -960.9 ± 359.3 | 19 | -601.7 | 5331 → 2864 |
| …of which charged to tab scopes MB | 179.6 | 503.1 | 3581.8 | -55.90 | 72.6 ± 86.0 | 35 | 158.7 | 450 → 644 |
| Anonymous memory charged to the shell's cgroup MB | 2751.1 | 4349.0 | 13807.8 | -1882.90 | -1147.0 ± 388.3 | 15 | -758.7 | 5940 → 2986 |
| Processes | 58.0 | 94.0 | 300.0 | -34.36 | -21.2 ± 8.0 | 14 | -13.2 | 105 → 66 |
| Threads | 1151.0 | 1775.0 | 5285.0 | -655.01 | -428.9 ± 190.7 | 11 | -238.2 | 2022 → 1208 |
| CPU % of one core | 0.2 | 1.0 | 76.2 | -0.66 | -0.2 ± 0.8 | 287 | 0.6 | 2 → 1 |
| Shell open files | 530.0 | 802.5 | 2348.0 | -260.98 | -164.3 ± 65.1 | 13 | -99.2 | 888 → 584 |
| Shell pipes | 240.0 | 372.0 | 1124.0 | -127.76 | -80.5 ± 32.1 | 13 | -48.3 | 414 → 264 |
| Shell sockets | 130.0 | 197.5 | 577.0 | -64.43 | -40.4 ± 16.3 | 13 | -24.1 | 218 → 143 |
| Shell deleted/shm files | 91.0 | 133.0 | 448.0 | -42.94 | -25.8 ± 8.5 | 16 | -17.3 | 152 → 106 |
| Shell pidfds | 38.0 | 69.5 | 184.0 | -25.71 | -17.5 ± 7.8 | 10 | -9.7 | 73 → 40 |
| Open files, whole browser | 3578.0 | 5515.5 | 17008.0 | -1960.08 | -1207.5 ± 505.7 | 12 | -701.8 | 6136 → 3885 |
| Shell answer time ms | 1.0 | 1.4 | 6.1 | 0.05 | -0.0 ± 0.2 | 83 | 0.2 | 2 → 1 |

**Waking tabs (palette socket, the launcher path)**

Frozen tabs woken: 27; thaw measured 27 times; median 0.79 ms, p95 16.93 ms, max 45.85 ms; under 50 ms: 27/27. Thaw time is from sending the palette command until the tab's cgroup reports `frozen 0`.

| Run min | Tab | Before | Thaw ms | Command ms | Renderer back ms | Probe | Scroll before → after | Video s before → after | Resume |
| ---: | --- | --- | ---: | ---: | ---: | --- | --- | --- | --- |
| 16.0 | Probe: essential scroll | frozen | 0.63 | 4.3 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 20.0 | Probe: playing video | unloaded | – | 5.2 | 61 | vid-play | 1234 → 1234 | 645.72 → 645.72 | ok |
| 24.0 | Lightning map (live) | doze | – | 9.4 | – |  |  |  |  |
| 25.7 | OpenStreetMap | unloaded | – | 64.8 | 132 |  |  |  |  |
| 28.0 | Probe: playing video | frozen | 0.76 | 5.1 | – | vid-play | 1234 → 1234 | 645.72 → 645.72 | ok |
| 31.7 | cgroups | unloaded | – | 7.0 | 122 |  |  |  |  |
| 32.0 | cgroups | awake | – | 6.9 | – |  |  |  |  |
| 36.0 | OpenStreetMap | frozen | 1.24 | 3.7 | – |  |  |  |  |
| 36.7 | Ars Technica | unloaded | – | 6.7 | 63 |  |  |  |  |
| 40.1 | Probe: playing video | unloaded | – | 9.9 | 70 | vid-play | 1234 → 1234 | 645.72 → 645.72 | ok |
| 44.1 | Wikipedia | frozen | 0.71 | 5.6 | – |  |  |  |  |
| 48.2 | Probe: scroll | unloaded | – | 17.4 | 86 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 50.7 | Nature | unloaded | – | 8.4 | 63 |  |  |  |  |
| 52.1 | Probe: essential scroll | frozen | 0.65 | 3.2 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 53.5 | Wikimedia live edits | doze | – | 3.0 | – |  |  |  |  |
| 56.2 | Stack Overflow | frozen | 3.76 | 10.6 | – |  |  |  |  |
| 60.2 | Probe: playing video | unloaded | – | 8.2 | 74 | vid-play | 1234 → 1234 | 645.72 → 645.72 | ok |
| 64.2 | Element (chat, doze) | doze | – | 2.9 | – |  |  |  |  |
| 68.2 | Probe: essential scroll | frozen | 20.55 | 31.2 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 72.2 | Ravel — Start | unloaded | – | 9.3 | 66 |  |  |  |  |
| 76.2 | Wikipedia | frozen | 0.84 | 4.9 | – |  |  |  |  |
| 80.3 | Probe: paused video | unloaded | – | 4.6 | 60 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 84.3 | Stack Overflow | frozen | 45.85 | 54.3 | – |  |  |  |  |
| 88.3 | Probe: playing video | unloaded | – | 16.6 | 134 | vid-play | 1234 → 1234 | 645.72 → 645.72 | ok |
| 92.3 | Probe: playing video | frozen | 0.71 | 7.2 | – | vid-play | 1234 → 1234 | 645.72 → 645.72 | ok |
| 96.3 | NPR | frozen | 8.47 | 26.5 | – |  |  |  |  |
| 99.6 | Wikipedia | frozen | 0.52 | 3.4 | – |  |  |  |  |
| 100.4 | Probe: scroll | unloaded | – | 4.4 | 61 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 104.3 | Wikimedia live edits | doze | – | 6.8 | – |  |  |  |  |
| 108.4 | Probe: essential scroll | frozen | 0.67 | 8.3 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 112.4 | Nature | unloaded | – | 65.4 | 124 |  |  |  |  |
| 115.4 | Hacker News | frozen | 0.53 | 2.9 | – |  |  |  |  |
| 116.4 | Stack Overflow | frozen | 3.96 | 9.9 | – |  |  |  |  |
| 120.4 | Probe: paused video | unloaded | – | 4.5 | 60 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 124.4 | Hacker News | frozen | 0.63 | 2.6 | – |  |  |  |  |
| 128.5 | Probe: paused video | unloaded | – | 4.2 | 58 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 132.4 | Probe: paused video | frozen | 2.40 | 8.0 | – | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 136.4 | Stack Overflow | frozen | 1.70 | 13.9 | – |  |  |  |  |
| 140.5 | Probe: scroll | unloaded | – | 14.2 | 71 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 142.2 | Probe: scroll | frozen | 0.73 | 7.2 | – | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 144.5 | Lightning map (live) | doze | – | 2.5 | – |  |  |  |  |
| 146.5 | Wikimedia live edits | doze | – | 2.7 | – |  |  |  |  |
| 148.5 | Probe: essential scroll | frozen | 0.82 | 5.1 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 152.5 | YouTube (paused) | unloaded | – | 5.9 | 121 |  |  |  |  |
| 154.2 | Wikipedia | frozen | 0.87 | 5.5 | – |  |  |  |  |
| 156.5 | Probe: essential scroll | frozen | 0.77 | 5.9 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 160.6 | Probe: scroll | unloaded | – | 3.6 | 58 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 164.5 | Stack Overflow | frozen | 1.58 | 7.6 | – |  |  |  |  |
| 168.6 | Probe: paused video | unloaded | – | 12.7 | 72 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 172.6 | Probe: paused video | frozen | 2.03 | 10.3 | – | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 176.6 | Hacker News | frozen | 0.79 | 4.4 | – |  |  |  |  |
| 178.8 | Element (chat, doze) | doze | – | 7.3 | – |  |  |  |  |
| 180.7 | Probe: paused video | unloaded | – | 12.4 | 124 | vid-pause | 2345 → 2345 | 421.0 → 421.0 | ok |
| 184.6 | Lightning map (live) | doze | – | 2.6 | – |  |  |  |  |
| 188.7 | Probe: essential scroll | frozen | 0.65 | 2.7 | – | ess-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 192.7 | Probe: scroll | unloaded | – | 4.7 | 59 | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |
| 192.8 | Linux kernel | unloaded | – | 18.2 | 73 |  |  |  |  |
| 196.7 | Probe: scroll | frozen | 0.64 | 3.1 | – | today-scroll | 4321 → 4321 | 0.0 → 0.0 | ok |

**Agent reads (`ravel read --space automation`)**

38/38 reads returned content; median 2.1 s. Reader peak PSS up to 534 MB; 10 s after each read: at most 0 reader processes left and at most 0 Automation Space tabs.


**Tab churn**

| Action | Count | Succeeded |
| --- | ---: | ---: |
| agent_open_tab | 11 | 0 |
| close_tab | 18 | 0 |
| open_new_tab | 4 | 4 |
| sleep_tab | 5 | 5 |
| switch_space | 6 | 6 |

**Fuzz-like calls:** 45 calls, 0 with an unexpected outcome.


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

16 cloud-test runs overlapped the soak phase, covering 162 of 190 min (86%). Source: activity.csv (run-lock holder every 30 s).

| Cloud-test run | From (run min) | To (run min) |
| --- | ---: | ---: |
| 1daa3c7-20261215-230344-1342470 | 7.0 | 15.3 |
| 3688820-20261215-232455-1346236 | 15.8 | 19.3 |
| d07a526-20261215-232850-1383319 | 19.8 | 23.8 |
| 102ca40-20261215-233301-1384398 | 23.8 | 38.6 |
| 0dad715-20261215-234813-1397811 | 39.1 | 54.5 |
| d00738b-20261216-001157-1420907 | 62.6 | 66.7 |
| fb04d8d-20261216-001552-1429157 | 66.7 | 87.1 |
| f95e674-20261216-003646-1432056 | 87.6 | 102.4 |
| 4a248eb-20261216-005243-1470462 | 103.4 | 118.8 |
| fb04d8d-20261216-010815-1514568 | 118.8 | 127.3 |
| 2d64dcb-20261216-011646-1520778 | 127.3 | 131.3 |
| ee78a45-20261216-013201-1536011 | 142.6 | 146.6 |
| 6cd5995-20261216-013930-1540071 | 150.2 | 167.5 |
| fb92aea-20261216-015710-1574292 | 168.0 | 189.4 |
| 2d64dcb-20261216-021852-1575584 | 189.4 | 193.4 |
| f95e674-20261216-022302-1576047 | 193.9 | 196.4 |

| Measure (soak phase) | With a cloud-test running | Without (other builds may still run) | n with | n without |
| --- | ---: | ---: | ---: | ---: |
| VM load average (1 min) | 6.6 | 12.8 | 324 | 56 |
| VM MemAvailable GB | 20.8 | 21.0 | 324 | 56 |
| CPU used by everything but the soak, % of one core | 118 | 1582 | 325 | 48 |
| Memory PSI some avg10 %, max | 1.08 | 0.92 | 325 | 48 |
| Memory PSI full avg10 %, max | 0.70 | 0.92 | 325 | 48 |
| CPU PSI some avg10 % | 0.0 | 0.8 | 325 | 48 |
| Browser CPU % of one core | 1.0 | 1.1 | 324 | 56 |
| Shell answer time ms | 1.4 | 2.1 | 324 | 56 |
| Shell answer time ms, p95 | 2.4 | 2.4 | 324 | 56 |
| Thaw ms | 0.77 | 1.26 | 21 | 6 |
| Thaw ms, max | 45.85 | 3.76 | 21 | 6 |
| Wake command ms | 5.9 | 8.1 | 50 | 8 |
| Unloaded tab → renderer back ms | 68 | 72 | 20 | 2 |
| Agent read s | 1.8 | 3.4 | 34 | 4 |

Tabs that went to unloaded in the soak phase: 60 (52 while a cloud-test ran). Memory-pressure (PSI) unloads by Ravel among them: 0; the rest are sleep timers, `ravel sleep-tab` or closes by the soak.

Sudden changes in whole-browser PSS (more than 400 MB between two samples): 23, 22 of them while a cloud-test ran.

| Run min | Change MB | Cloud-test running | Soak actions and tab state changes in the same 30 s |
| ---: | ---: | --- | --- |
| 9.5 | -844 | yes | Photopea frozen→unloaded; TodoMVC React frozen→unloaded; Excalidraw frozen→unloaded |
| 10.0 | -537 | yes | agent_open_tab; Probe: paused vide frozen→unloaded |
| 10.5 | -1092 | yes | – |
| 11.0 | -1113 | yes | The Verge frozen→unloaded |
| 11.5 | -1418 | yes | web.dev frozen→unloaded; docs.rs tokio frozen→unloaded; Probe: playing vid frozen→unloaded; YouTube (playing) frozen→unloaded; BBC News frozen→unloaded |
| 12.0 | -1681 | yes | open_new_tab; Probe: scroll frozen→unloaded; Ravel — Start new→awake; Ars Technica frozen→awake; cgroups frozen→unloaded; The Guardian frozen→unloaded; Linux kernel frozen→unloaded |
| 19.5 | +580 | no | agent_read; fuzz; AP News frozen→awake |
| 24.5 | -3491 | yes | agent_read; wake Lightning map (liv; AP News frozen→unloaded |
| 37.0 | +1030 | yes | wake Ars Technica; Ars Technica unloaded→awake |
| 40.5 | -1481 | yes | wake Probe: playing vid; GNU (home) awake→active; Probe: playing vid active→awake |
| 42.0 | -550 | yes | Ars Technica frozen→unloaded |
| 51.0 | +738 | yes | wake Nature; Nature unloaded→awake; Ars Technica unloaded→awake |
| 53.5 | -440 | yes | wake Wikimedia live edi; Wikimedia live edi doze→awake; Probe: essential s awake→frozen; Probe: scroll frozen→unloaded |
| 84.5 | +405 | yes | agent_open_tab; agent_read; wake Stack Overflow; Stack Overflow frozen→awake; Ravel — Start unloaded→awake |
| 96.5 | +1360 | yes | wake NPR; NPR frozen→awake; Stack Overflow frozen→awake |
| 101.5 | -2705 | yes | Probe: scroll awake→frozen; NPR frozen→unloaded |
| 112.5 | +2870 | yes | wake Nature; Nature unloaded→awake; NPR unloaded→awake |
| 113.0 | -479 | yes | – |
| 117.5 | -1664 | yes | Stack Overflow awake→frozen; Nature awake→frozen; NPR frozen→unloaded |
| 152.5 | +604 | yes | wake YouTube (paused); YouTube (paused) unloaded→awake |
| 155.0 | -535 | yes | agent_read |
| 181.5 | +482 | yes | sleep_tab |
| 182.0 | -455 | yes | Probe: paused vide awake→frozen |
