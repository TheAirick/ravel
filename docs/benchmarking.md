# Benchmarking Ravel (Speedometer 3.1)

Ravel's performance yardstick is [Speedometer 3.1](https://browserbench.org/Speedometer3.1/),
run by a small harness under controlled conditions so that two results, taken on the same
machine, can be compared honestly. Use it before and after every performance change.

Everything lives in `scripts/bench/`:

| File | What it is |
| --- | --- |
| `speedometer.sh` | the entry point (a thin wrapper) |
| `speedometer.py` | the harness itself: Python 3, standard library only |

## Quick start

```sh
# Once: fetch the pinned Speedometer 3.1 and a headless weston (binary cache only, no builds).
scripts/bench/speedometer.sh fetch

# Is the machine quiet enough right now?
scripts/bench/speedometer.sh gate

# Ravel vs plain Ladybird at the same engine pin: 10 runs each, alternating,
# waiting up to 2 hours for the machine to be idle.
scripts/bench/speedometer.sh run --browser ravel,ladybird --iterations 10 --wait-idle 7200

# The same, with Helium (Chromium) as the mainstream-engine reference.
scripts/bench/speedometer.sh run --browser ravel,ladybird,helium --iterations 10 --wait-idle 7200

# Compare any two or more results files (the first one is the baseline).
scripts/bench/speedometer.sh compare ~/.local/share/ravel/bench/A.json ~/.local/share/ravel/bench/B.json
```

The Ravel build that gets measured is the **Nix release build of the current checkout**
(`nix eval .#ravel.outPath`). If it isn't in the local store yet, the harness stops and tells
you to build it (`nix build .#ravel`, or build it on a remote builder and `nix copy` it here).
`--ravel-bin PATH` measures any other `ravel-shell`. `--ladybird-bin`, `--helium-bin`,
`--firefox-bin` and `--chromium-bin` do the same for the other browsers.

### Options

| Option | Default | Meaning |
| --- | --- | --- |
| `--browser` | (required) | `ravel`, `ladybird`, `helium`, `firefox`, `chromium`, or several comma-separated. Several browsers alternate run by run (A B C, C B A, A B C, …) and each gets its own results file. |
| `--iterations` | 10 | fresh-browser runs per browser |
| `--cpus` | `4-7,12-15` | the CPUs the browser may use (four physical cores and their SMT siblings on an 8-core part) |
| `--out` | `~/.local/share/ravel/bench/<date>-<browser>-<commit>.json` | results file, or a directory for the default names |
| `--display` | `weston` | `weston` (headless weston, GPU compositing), `weston-pixman` (CPU compositing) or `offscreen` (Qt offscreen / the browser's own `--headless`) |
| `--window` | `1280x800` | size of the headless output; the browser fills it |
| `--wait-idle` | 0 | seconds to wait for the idle gate before refusing (0 = refuse at once) |
| `--max-load` | 2.0 | the 1-minute load average must be under this |
| `--max-core-busy` | 25 | each benchmark CPU must be under this % busy (sampled over 2 s) |
| `--busy-pattern` | – | extra regex (process name or command line) that means "busy", repeatable. Env: `RAVEL_BENCH_BUSY_PATTERNS=a,b` |
| `--inner-iterations` | 1 | Speedometer's own `iterationCount` inside each run |
| `--suites` | all | e.g. `TodoMVC-Vue,Editor-TipTap` for a quick focused check |
| `--skip-gate` | off | run even when the machine is busy (the results file says so) |
| `--no-netns` | off | don't isolate the browser's network (see below) |

The thresholds can also be set with `RAVEL_BENCH_CPUS`, `RAVEL_BENCH_MAX_LOAD`,
`RAVEL_BENCH_MAX_CORE_BUSY` and `RAVEL_BENCH_WAIT_IDLE`.

## What "controlled" means here

Desktop benchmarks are noisy. The harness removes the noise it can remove without root, and
writes down the rest so that you can judge a comparison.

**Pinned benchmark, local, offline.**
- Speedometer 3.1 is fetched from its official repository (github.com/WebKit/Speedometer) into
  `~/.cache/ravel/bench/speedometer-3.1/`. It is not copied into this repository.
- The repository has no tags. The official 3.1 release is branch `release/3.1`, commit
  `1386415be8fef2f6b6bbdbe1828872471c5d802a`.
- Before every run the harness checks that the cache is at exactly that commit with no local
  changes, and refuses to run otherwise.
- The harness serves the cache from its own static server on `127.0.0.1`.
- Each browser runs in a private network namespace (`unshare --user --net`) that has only a
  loopback interface. A run cannot reach the network, even for update checks or telemetry.

**Fresh browser, throwaway profile, every run.**
- Each run starts a new browser process with its own temporary `HOME`, `XDG_*` directories and
  `XDG_RUNTIME_DIR`, and deletes them afterwards (`--keep-sandbox` keeps them).
- Ravel runs with `RAVEL_NO_SESSION=1`, so it restores no session and doesn't touch
  `~/.config/ravel`. Plain Ladybird gets a throwaway `--profile-path`, Helium and Chromium a
  throwaway `--user-data-dir`. Nobody's own browser profile is read or written.
- Only `PATH`, `LANG`/`LC_*`, `TZ`, `XDG_DATA_DIRS` and `LIBVA_DRIVERS_PATH` are passed in from
  your environment. No D-Bus session, no `DISPLAY`, and no `WAYLAND_DISPLAY` other than the
  harness's own headless compositor.
- One run is one Speedometer page load with `?startAutomatically&iterationCount=1`. A fresh
  process each run measures run-to-run variation, including process start, instead of hiding it
  inside a single long-lived page.

**Fixed CPUs.**
- Each run is a systemd user scope (`systemd-run --user --scope -p AllowedCPUs=…`), wrapped in
  `taskset -c …`.
- On most desktops the user manager has no `cpuset` controller (check `cgroup.subtree_control`
  of `user@<uid>.service`), so `AllowedCPUs` is accepted but not enforced. `taskset` is what
  actually pins the browser, and every process it starts inherits that pinning. The results
  file records both (`environment.cgroup_cpuset_delegated`).
- The harness pins itself to the *other* CPUs, so serving files and watching the machine never
  run on the benchmark cores.
- Without root, other processes on the machine can still be scheduled on the benchmark CPUs.
  The idle gate and the in-run monitor are there to catch that.

**Idle gate.** The harness won't start unless all of these hold:
- the 1-minute load is under `--max-load`;
- no build is running: `nix`, `nix-build`, `cargo`, `rustc`, `cmake`, `ninja`, `make`,
  compilers and linkers. Compilers and linkers also catch builds inside the nix-daemon
  sandbox;
- no other benchmark is running: the harness holds a lock in `$XDG_RUNTIME_DIR` for the whole
  run and also looks for other benchmark processes;
- every benchmark CPU is under `--max-core-busy`;
- nothing matches your `--busy-pattern`s.

If the gate fails, the harness waits up to `--wait-idle` seconds, then refuses with the reasons
and exits with status 75.

Between runs the harness waits again (up to `--between-wait`, default 30 minutes) while a build
or another benchmark is running. It doesn't check the load average there, because its own
previous run just raised it. During every run, a monitor checks every 2 seconds for builds and
other benchmarks and records anything it finds in that run's `disturbed_by` list.

**Same conditions for every browser.**
- Every browser runs on the same CPUs, in the same compositor, at the same output size.
- With `--browser ravel,ladybird` the runs alternate, so slow drift (temperature, background
  load) hits both browsers equally.
- `compare` warns when two files differ in display, window, CPUs or CPU model.

**Everything is written down.** Each results file records:
- the CPU model and logical CPUs, governor, energy-performance preference, boost, `amd_pstate`
  status, kernel and memory;
- the load before and after the whole benchmark, plus load and the peak load for each run;
- the Ravel commit (and whether `shell/`, `crates/` or the pins have uncommitted changes), the
  Ladybird pin, and the exact Nix store paths measured;
- the compositor and its GPU, each browser's presentation path, the window size and the page's
  real viewport (`innerWidth`/`innerHeight`);
- the network isolation and the thresholds used.

## Display: why headless weston with GPU compositing

The browser never renders on your desktop. The harness starts its own **headless weston**
(`--backend=headless --renderer=gl --shell=kiosk`) at `--window` size in the run's private
runtime directory, and the browser shows up fullscreen there. Weston comes from the Nix binary
cache, the same nixpkgs as the Ravel flake (`speedometer.sh fetch`).

Why this one:
- It is a real Wayland compositor with GPU (GL/EGL) compositing and dma-buf support, so Ravel
  takes the same presentation path it takes on a normal desktop. The harness records
  `qt-dmabuf` for Ravel, and plain Ladybird reports a GPU backing store.
- The kiosk shell makes every browser fullscreen at a fixed output size.
- Nothing else runs in it, and it is invisible.

`--display offscreen` (Qt's offscreen platform) also works, but it is **not equivalent**:
- there is no Wayland surface, so Ravel cannot use its dma-buf path;
- plain Ladybird falls back to CPU "shareable bitmaps".

Scores from different displays are not comparable, which is why `compare` warns about it.
`weston-pixman` keeps Wayland but composites on the CPU.

The GPU is shared with the rest of the desktop. Speedometer is mostly CPU-bound, but heavy GPU
use elsewhere (a game, video) can still add noise.

## Plain Ladybird (the overhead reference)

`--browser ladybird` runs upstream Ladybird's own Qt UI at **the same engine pin Ravel uses**,
from `~/.cache/ravel/gc-roots/ladybird-engine`. The harness checks that this is the engine
`.#ravel` pins.

Two details make it run correctly. Neither changes Ladybird's code:

1. **Helper processes.**
   - Upstream starts `ladybird-hub` and its helpers from the directory of the running
     executable, and strips `LD_LIBRARY_PATH` from their environment.
   - In the flake's `ladybird-engine`, `bin/ladybird` therefore starts the *unwrapped* helpers.
     Those can't find FFmpeg (they `dlopen` it), so WebContent crash-loops.
   - Ravel avoids this by pointing `LADYBIRD_LIBEXEC_DIR` at the wrapped helpers.
   - For plain Ladybird, the harness builds a small cached prefix in
     `~/.cache/ravel/bench/ladybird-shim/<engine>/`. It holds byte-identical copies of the UI
     and hub executables, and symlinks to the engine's wrapped helpers.
2. **First-run welcome tab.**
   - A new Ladybird profile opens `about:welcome` in front of the requested page, so Speedometer
     would run in a background tab where `requestAnimationFrame` is paused and timers are
     throttled.
   - The harness seeds the throwaway profile with `{"firstRunComplete": true}`. `--test-mode`
     would also skip the welcome tab, but it forces CPU painting, so the harness doesn't use it.

## Helium (the Chromium reference)

`--browser helium` runs [Helium](https://helium.computer), a Chromium-based browser, as the
reference for "how fast is a mainstream engine on this machine". It uses `helium` from `PATH`
(on NixOS, `/run/current-system/sw/bin/helium`) or `--helium-bin`. The harness never installs
it, and never opens the Helium profile you browse with (`~/.config/net.imput.helium`).

It runs under exactly the same conditions as Ravel and Ladybird: the same loopback-only network
namespace, the same CPUs, the same headless weston at the same size, a fresh process and a
throwaway profile every run. The flags:

- `--user-data-dir=<sandbox>/helium-profile`, `--no-first-run`, `--no-default-browser-check`;
- `--disable-sync`, `--disable-background-networking`, `--disable-component-update`,
  `--password-store=basic` (there is no network or keyring in the sandbox anyway);
- `--ozone-platform=wayland` and `--window-size` (the kiosk shell makes it fullscreen);
- `--disable-extensions`.

Two details make it a clean run, like Ladybird's welcome tab above:

1. **Onboarding.** A new Helium profile opens Helium's own onboarding page, which
   `--no-first-run` doesn't cover. The harness seeds the throwaway profile's `Preferences` with
   `helium.completed_onboarding = true`.
2. **Bundled uBlock Origin.** Helium ships uBlock Origin as a *component* extension, so
   `--disable-extensions` (and `--disable-component-extensions-with-background-pages`) don't
   stop it. It would inspect every request and inject content scripts into the benchmark's
   frames. The harness seeds the profile with uBlock "turned off by the user" (the same state as
   switching it off in `chrome://extensions`).

After every run the harness reads the profile back and records, in `runs[].extensions`, each
registered extension, whether it was enabled, and whether it left storage behind (an extension
that ran does). If uBlock ran anyway, the run is discarded as a failure. The only other
extensions are Chromium's PDF viewer and Helium's `extstore-fixups`, which only touches the
Chrome Web Store.

Helium's other defaults stay as shipped. That includes its fingerprinting "noise" (canvas,
audio, `hardwareConcurrency`), which is part of the browser people actually run.

**GPU.** Before the first timed run, the harness starts Helium once more, in a separate
throwaway profile, on a tiny probe page that asks WebGL which renderer it got. The answer is
stored in `settings.graphics` (for example `ANGLE (NVIDIA …, OpenGL ES 3.2)`). If it says
SwiftShader or llvmpipe, Helium was rendering on the CPU and the comparison isn't fair.

## Firefox and Chromium

`--browser firefox` and `--browser chromium` work as further reference points when those
browsers are already installed. The harness looks for `firefox`, or for `chromium`,
`chromium-browser` or `google-chrome(-stable)`, on `PATH`, or uses `--firefox-bin` /
`--chromium-bin`. It never installs anything.

Each gets a throwaway profile:
- Firefox: `--no-remote --new-instance --profile`, plus a `user.js` that turns off first-run
  pages and telemetry.
- Chromium: the same flags as Helium, without the Helium-only profile seeding.

Both also run in the loopback-only network namespace.

## How the results get out of the page

The harness doesn't drive the browser at all: no automation socket, no synthetic input, no
test hook in Ravel. When it serves `index.html`, it adds one small `<script type="module">`
that wraps Speedometer's `benchmarkClient.didFinishLastIteration` (and `handleError`). When
Speedometer finishes, that script `POST`s the metrics (the same JSON as Speedometer's own
"Download JSON") to the harness on `127.0.0.1`.

The script does nothing while the benchmark runs. Because it works the same way in every
browser, results are collected identically for Ravel, Ladybird, Firefox and Chromium. Ravel's
own automation socket isn't used: it is opt-in, off by default, behind its own read policies,
and the other browsers don't have it. Using it would mean a different collection path, and
extra live work, for Ravel alone.

## Reading the results

`run` prints, and stores in `summary`:

- **Score**: Speedometer's score, in runs per minute; **higher is better**. Shown as the
  **mean ± the 95% confidence half-width** over the runs (Student's *t*), with the standard
  deviation and the CI as a percentage of the mean.
- **Per suite**: milliseconds per suite (`TodoMVC-Vue`, `Editor-TipTap`, …); **lower is
  better**. `summary.subtests` also has every subtest and its `Sync`/`Async` parts.

`compare A.json B.json [C.json …]` prints one row per metric (Score first, then each suite;
`--all` lists every subtest). Each row shows:
- each file's mean ± its 95% CI half-width;
- the difference from A, in percent;
- a Welch's *t*-test p-value;
- `better` or `worse` when p < 0.05.

Rules of thumb:
- **No `better`/`worse` means no measurable difference.** Treat it as noise, even if the
  percentage looks big. Run more iterations to resolve smaller differences: the CI shrinks
  roughly with √N.
- **Check the CI width first.** If the Score's CI is ±5%, a 2% change can't be seen in that
  data.
- **Check the file before trusting it.** Look at `environment.gate_skipped`,
  `runs[].disturbed_by`, `runs[].peak_load_during` and `failures`. A run that something
  disturbed is a reason to repeat it, not to explain it away.
- **Check that the page was in front.** `runs[].page.visibilityState` should be `visible`.
  `hasFocus` may be `false`, because headless weston has no keyboard (Ravel and Helium report
  `false`, Ladybird `true`). A visible page that lacks focus isn't throttled.
- **Ravel vs Ladybird is the shell's overhead.** The same engine and pin run under different
  UIs. Ravel's page viewport is narrower, because the sidebar takes part of the 1280 px.
  Speedometer runs its workloads in a fixed 800×600 frame, so this doesn't change the work done.
- **Ladybird vs Helium is the engine gap.** Different engines, same machine and conditions. It
  says where LibWeb/LibJS are furthest behind a mainstream engine, not anything about Ravel's
  shell.
- **Only compare like with like:** same machine, display, window and CPUs.

## Smoke check

A quick end-to-end check of the pipeline, ungated, for one browser:

```sh
scripts/bench/speedometer.sh run --browser ravel --iterations 1 --skip-gate
```

A focused check of a single suite:

```sh
scripts/bench/speedometer.sh run --browser ravel,ladybird --iterations 5 --suites TodoMVC-Vue --skip-gate --out /tmp
```

`--skip-gate` results are for checking that things work, not for decisions.

## First baseline (2026-12-15)

Superseded as the reference point by the three-way baseline below; kept for history.

Ravel release build of `607f62b`
(`/nix/store/mhm6rxkb…-ravel-0.1.0`; the measuring commit `01f4670` only adds this harness), and
plain Ladybird at the same pin (`518646bc`, `/nix/store/li4zvml0…-ladybird-wrapped-0-unstable-2026-12-12`).

Conditions:

- **Machine:** AMD Ryzen 7 7800X3D, governor and energy-performance preference `performance`,
  boost on, `amd_pstate` active, kernel 6.18.56.
- **CPUs:** 4–7 and 12–15, pinned with taskset (the cgroup cpuset is not delegated on this
  machine).
- **Display:** headless weston with GL on the RTX 4070 SUPER, 1280×800. Ravel presents through
  `qt-dmabuf`; Ladybird through a GPU backing store.
- **Gate:** passed after 7.5 minutes of waiting (load 1.92).
- **Runs:** 10 runs each, alternating.

| | Score (mean ± 95% CI) | sd |
| --- | --- | --- |
| Ravel | **12.97 ± 0.24** (12.73–13.21) | 0.33 |
| Ladybird | **12.73 ± 0.34** (12.39–13.07) | 0.48 |

What it shows:
- **Overall:** Ravel's shell costs no measurable Speedometer score. Ravel scored 1.8% *higher*,
  but that is within noise (p = 0.21).
- **Per suite:** only TodoMVC-React-Redux differs significantly. It is 9% slower in Ravel
  (99.0 vs 89.9 ms, p = 0.003); worth a look.
- **Disturbance:** one Ladybird run (run 3) overlapped a `nix` command; its score was in line
  with the rest.

Command:

```sh
scripts/bench/speedometer.sh run --browser ravel,ladybird --iterations 10 --wait-idle 7200
```

Files: `~/.local/share/ravel/bench/20261215-100033-{ravel,ladybird}-01f4670.json`.

## Three-way baseline with Helium (2026-12-15)

The current reference point. It uses the same Ravel release build of `607f62b`
(`/nix/store/mhm6rxkb…-ravel-0.1.0`), plain Ladybird at the same pin
(`/nix/store/li4zvml0…-ladybird-wrapped-0-unstable-2026-12-12`), and Helium 0.19.2.1
(Chromium 155.0.8059.39, `/nix/store/j9s0lrkd…-helium-0.19.2.1`). The harness was at
`6c2dbe4`.

Conditions: the same machine, CPUs, display and window as the first baseline. Specifically:
- The gate passed after 3.2 minutes of waiting (load 1.68).
- There were 10 runs per browser, in A B C, C B A order.
- No run failed and no run was disturbed. The highest load during a run was 2.15.
- WebGL in Helium reported `ANGLE (NVIDIA … RTX 4070 SUPER, OpenGL ES 3.2)`, so it rendered on
  the GPU.
- uBlock Origin was off in every Helium run.

| | Score (mean ± 95% CI) | sd |
| --- | --- | --- |
| Ravel | **13.57 ± 0.20** (13.37–13.77) | 0.28 |
| Ladybird | **13.49 ± 0.23** (13.26–13.72) | 0.32 |
| Helium | **30.36 ± 0.25** (30.11–30.61) | 0.35 |

What it shows:
- **Ravel vs Ladybird:** still no measurable shell overhead (Ravel +0.6%, p = 0.57). Two suites
  differ, both in Ravel's favour and both small:
  - NewsSite-Nuxt: 142.6 vs 147.3 ms, p < 0.001;
  - TodoMVC-jQuery: 182.3 vs 187.2 ms, p = 0.017.

  The TodoMVC-React-Redux gap from the first baseline didn't come back (93.7 vs 89.4 ms,
  p = 0.34), so it was most likely noise.
- **Ladybird vs Helium (the engine gap):** Helium scores 2.25× as high (+125%, p < 0.001). Every
  suite is faster in Helium, but the gap isn't even:
  - **Widest (about 2.6–2.8× slower in Ladybird):** TodoMVC-Angular-Complex-DOM,
    TodoMVC-JavaScript-ES5, NewsSite-Nuxt, NewsSite-Next, TodoMVC-Vue,
    TodoMVC-WebComponents and Perf-Dashboard.
  - **Narrowest:** Editor-TipTap (1.4×), Editor-CodeMirror and Charts-chartjs (1.7×), and
    TodoMVC-jQuery (1.9×).
- **Biggest single steps, in milliseconds lost:**
  - Adding 100 to-do items: ES5 +57 ms, Angular +43 ms, ES6-Webpack +32 ms, React-Redux
    +30 ms.
  - The news-site page navigations: NewsSite-Next "World" +48 ms, "US" +35 ms; Nuxt "World",
    "Politics" and "US" about +30 ms each.
  - jQuery "complete all items": +47 ms.
  - Zooming the React Stockcharts SVG: +45 ms.
- **Biggest ratios:** "delete all items" in the TodoMVC apps is 3–4.4× slower (WebComponents
  4.4×, ES5 3.6×, Angular 3.3×, Vue 3.1×). Perf-Dashboard's Render and SelectingRange are
  2.8–2.9× slower.
- **Synchronous vs asynchronous time:** summed over all steps, Ladybird spends 2.2× as long as
  Helium in the synchronous part of each step (the script and DOM work), and 2.5× as long in the
  asynchronous part (style, layout and paint up to the next frame). Rendering after the script
  is slightly further behind than the script itself.

The viewports differ (Ravel 972×800 next to its sidebar, Ladybird 1280×724 under its toolbar,
Helium 1280×800). Speedometer runs its workloads in a fixed 800×600 frame, so this doesn't
change the work done.

Command:

```sh
scripts/bench/speedometer.sh run --browser ravel,ladybird,helium --iterations 10 --wait-idle 7200
scripts/bench/speedometer.sh compare ~/.local/share/ravel/bench/20261215-101349-{ladybird,helium}-6c2dbe4.json --all
```

Files: `~/.local/share/ravel/bench/20261215-101349-{ravel,ladybird,helium}-6c2dbe4.json`.
