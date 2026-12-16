# RAV-58: hardware test matrix on throwaway cloud machines

NullBee: RAV-58 (a sub-feature of RAV-55). Date: 2026-12-15/16. Branch `TheAirick/rav-55-hw-matrix`.
The results below are from the final matrix pass, kept in `~/.cache/ravel/matrix-runs/final-8f368d3/`.
It ran in two invocations into one run directory with the same scripts. Run `1215-2335-10a9` at
`8f368d3` covered every row except the NixOS ones. Run `1216-0015-3ca6` at `17fdade` covered the two
NixOS rows, once their image was baked; between those two commits only this doc and the NixOS image
definition changed. The Ravel build under test is the same in both: `.#ravel` and `.#ravel-tests` of
`main` at `1a2fe34`, because this branch changes scripts only.

## Summary in plain words

- **One real problem for users: the Nix package doesn't start on any non-NixOS desktop.** On
  Ubuntu, Fedora and Arch, under every compositor, the shell from `nix build .#ravel` aborts at
  startup. Qt can't get an OpenGL context because the package looks for its GL driver only where
  NixOS puts it (bug 1). On NixOS everything passes, from the as-shipped smoke test through startup.
  On the other distros the matrix supplies the missing GL driver after the as-shipped check, and then
  the shell runs.
- **With that worked around, Ravel works on every CPU and almost every desktop tried.** The C++
  tests, `--smoke-test`, the `--verify-*` gates and `--verify-resume` pass on Intel Ice Lake
  (AVX-512), Intel Sapphire Rapids (AVX-512 + AMX), AMD Zen 2 and a 2-vCPU/4 GB E2. The exceptions
  are the two timing-sensitive checks below. So the portable engine build from RAV-55 holds up. On
  Weston, Sway, GNOME (Mutter) and Hyprland the shell starts, renders and loads pages. In software
  rendering, cold start to the first sidebar frame takes 0.73–0.81 s on the 4-vCPU machines under
  Weston, Sway and GNOME (warm 0.53–0.59 s). It takes 1.08 s under Hyprland, 1.6 s under KWin 5.27,
  and 1.5 s on the 2-vCPU machine (warm 1.1 s).
- **KDE Plasma 6 (KWin 6.8) without a GPU shows no page** (bug 5). The sidebar draws, but the page
  never reaches the screen, on Fedora and Arch alike. KWin 5.27 on Ubuntu is fine, and so is KWin 6.8
  once any DRM device is present.
- **Two `--verify-*`/C++ checks are flaky on 4-vCPU machines.** `--verify-palette`'s 10 ms p95
  socket-latency limit failed in 5 of the 9 passes on 4-vCPU machines (bug 6), and a presentation test failed in 3 of 9
  (bug 4). Neither fails on the 16-vCPU builder.
- **Test packaging:** `ravel-tests` doesn't carry its own fixture files, so it fails on any machine
  other than the one that built it (bug 2). The matrix works around it and reports it.
- **Not covered tonight:** all GPU rows. The project's billing account is free tier, and GCP refuses
  GPUs on free tier. The command to run just those rows is in
  [What was skipped](#what-was-skipped-and-why). The GPU-probe cache can't be checked until
  rav-55-speed-1 is merged.
- **Cost:** the final pass cost **$0.05** in VM time (estimate $3.74). Everything for this task,
  including every development and debugging run, cost about **$0.27**. No VM was left behind: every
  run ended with "nothing labelled ravel-matrix=1 remains", and the list is empty now.

## How to run it

```sh
scripts/matrix/run.sh --list                         # the rows
scripts/matrix/run.sh --estimate                     # cost estimate and the 2 h worst case (stops if the worst case is above --max-usd, default $25)
scripts/matrix/run.sh                                # the whole matrix, 2 VMs at a time
scripts/matrix/run.sh --rows n2d-zen2-arch           # one row
scripts/matrix/run.sh --rows t4-nixos,l4-ubuntu,p4-ubuntu,v100-ubuntu2204 --parallel 3   # the GPU rows
scripts/matrix/run.sh --clean                        # delete every VM and disk of the matrix (any run): only when none is running
scripts/matrix/bake-images.sh arch nixos             # (re)make the two images GCP doesn't provide
scripts/matrix/bake-images.sh --list                 # the baked images
scripts/matrix/bake-images.sh --delete [arch] [nixos]   # delete them (default both); exits 1 if a delete fails
```

- `run.sh` exits 0 when every row passed or only skipped, 1 when any row of this run had a FAIL,
  CRASH or ERROR, 2 on bad arguments, 3 when the worst case is over `--max-usd`, and 4 on a `LEAK`.
- To stop a run, Ctrl-C it, or `kill <pid>` (TERM). A run started in the background from a script
  (`run.sh &`) ignores SIGINT, as bash makes background jobs do, so only TERM stops that one.

- The matrix is `scripts/matrix/matrix.toml`: one row is one throwaway VM. Its header explains every field.
- Ravel is built once, on `runic-builder`, through `scripts/cloud-build.sh` (shared lock). If this
  commit's `.#ravel` and `.#ravel-tests` are already there, nothing is built. No test VM builds anything.
- The builder sends the closure straight to each VM over Google's internal network (`nix-store -qR |
  tar`, through SSH agent forwarding of the run's throwaway key). The VMs don't need Nix.
- Each VM runs the same steps as `scripts/cloud-test.sh`. Those steps now live in
  `scripts/lib/test-steps.sh`, which both scripts use. That covers every C++ test binary, the
  packaged `--smoke-test`, every `--verify-*` gate in AGENTS.md §4 and `--verify-resume` on the
  tests-on shell. Then, for each desktop in the row, the VM starts that compositor headless and runs
  these checks:
  - **smoke test (as shipped)**: the package exactly as built, under the compositor, before any help
    from the matrix.
  - **compositor starts**
  - **graphics info**: `--print-graphics-info`, and with it the GPU path the shell picked.
  - **smoke test (Wayland)**, **render check** (loads a `data:` page) and **pixel check**
    (`--verify-rounded-corners`).
  - **startup cold** and **startup warm**: `scripts/bench/shell_audit.py`, 20 tabs, median of 3, time
    to the first sidebar frame and to the first page on screen.
  - **GPU-probe cache**.
- Results: `~/.cache/ravel/matrix-runs/<run id>/report.md` (the tables below). Each row keeps its
  logs in `rows/<row>/` there: `run.log`, `setup.log`, `row.log`, `sysinfo.env`, `logs/offscreen/*`,
  `logs/<desktop>/*` and the startup JSON.
- Cells read **PASS**, **FAIL**, **CRASH** (the process died on a signal, e.g. SIGABRT),
  **ERROR(reason)** (a fault of the matrix, not of Ravel: the VM couldn't be set up, or the test
  script on the VM died part-way) or **SKIP(reason)**. A group cell such as "C++ tests" shows the
  worst of its steps (ERROR > CRASH > FAIL > SKIP > PASS) and names the steps that didn't pass. A
  SKIP is never shown as PASS.
- If the test script on a VM stops part-way (it exited non-zero, or `row.log` has no end line), the
  row gets **ERROR(test script exited N part-way)** in "host and test setup", and every step it
  never reached shows **SKIP(not run: …)**. The expected offscreen steps come from
  `expected-offscreen.txt`, which the VM writes before it runs any test.
- The report starts with **Build and workarounds**: every invocation into the run directory (run
  id, commit, rows, estimate, actual cost; `invocations.log`), the Ravel store paths, whether test
  fixtures had to be shipped separately (or the scan for them failed, then "ravel-tests closure has
  its fixtures" is SKIP), and whether the GL driver workaround was on. Every desktop cell that ran
  with the matrix's GL driver says "GL driver supplied by the matrix", in both tables.

### Cost and safety rules the scripts enforce

- Every VM is Spot, with `--max-run-duration=2h`, `--instance-termination-action=DELETE`, and labels
  `ravel-matrix=1`, `ravel-matrix-run=<run id>` and `ravel-matrix-row=<row>`. No service account,
  OS Login off, and the run's own throwaway SSH key only (project keys blocked).
- At most 3 VMs at a time (default 2). The estimate (1.25 h per row, plus each VM's external IPv4
  address) and the worst case (every VM running its full 2 h) are printed first, and the run
  refuses to start if the worst case is over `--max-usd` (default 25). Full matrix: $3.76, at most $6.02.
- On any exit, including Ctrl-C and TERM, the cleanup stops the row jobs and deletes every VM of
  this run, including ones still being created, and this run's unattached disks (by label or by the
  `ravel-matrix-<run id>-` name prefix, since boot disks carry no labels). It gives up after 10
  minutes rather than hang. Then the leftovers check lists this run's VMs and disks: it must say
  "nothing of run <id> remains", otherwise it prints `LEAK` and exits 4. A second line counts any
  other VM or disk of the matrix (another run, or a leak for `--clean`), or says "nothing labelled
  ravel-matrix=1 remains". A run never deletes another run's VMs; only `--clean` deletes them all.
- One matrix run or image bake at a time on this machine (`~/.cache/ravel/matrix.lock`). Runs from
  other machines can go on at the same time, since each run cleans up only its own.
- The SSH key and the ssh-agent live in a `mktemp -d` directory (mode 700) that is deleted on exit.
  No key, token or IP is written to the repo or the report.
- No firewall, network or IAM changes: the default network's existing SSH and internal rules are enough.
- Two images GCP doesn't provide are baked by `bake-images.sh`: Arch, from the official Arch cloud
  image with its SHA-256 checked, and NixOS, built from `scripts/matrix/images` with the same nixpkgs
  as Ravel. They are labelled `ravel-matrix-image=1`. They are **kept** (about 2.3 GB of image archive, roughly $0.12 a month), because the GPU
  rerun and any later matrix run need them. `scripts/matrix/bake-images.sh --delete` removes both.
  A bake's cleanup, like a run's, deletes only its own helper VM and disks.

**Ctrl-C proof** (run `1215-2143-093e`, rows n2 and c3): SIGINT went to the run's process group at
21:43:47. At that moment the c3 VM was still `STAGING` (its create call was in flight) and the n2 VM
was waiting for SSH. The run deleted the n2 VM ("deleting VM …-n2-icelake-ubuntu"), swept the c3 VM
as soon as its create returned, printed "leftovers check: nothing labelled ravel-matrix=1 remains"
and exited at 21:46:19. `gcloud compute instances list --filter='labels.ravel-matrix=1'` was empty
afterwards. Every other run since (dev runs, the A/B runs and the full pass) ended with the same
leftovers line.

## The covering set (why these rows)

Erik approved CPUs, NVIDIA GPUs and desktops/distros (no ARM). Each distro, desktop and GPU appears
at least once. Each row pairs one of them with one CPU, so that seven VMs cover everything instead
of the full cross product.

| Row | CPU | GPU | Distro | Desktops | Why this pairing |
| --- | --- | --- | --- | --- | --- |
| `n2-icelake-ubuntu` | Intel Ice Lake (N2), AVX-512 | none | Ubuntu 24.04 LTS | Weston, Sway, KDE, GNOME | The most common distro on an AVX-512 Intel, with all four desktops Ubuntu packages (it has no Hyprland). |
| `c3-sapphire-fedora` | Intel Sapphire Rapids (C3), AVX-512 + AMX | none | Fedora 45 | Weston, Sway, KDE, GNOME, (Hyprland) | The newest Intel CPU, with Fedora's newest KWin and Mutter. Fedora 45 doesn't package Hyprland (SKIP). |
| `n2d-zen2-arch` | AMD Zen 2 (N2D Rome) | none (vkms for Hyprland) | Arch | Weston, Sway, KDE, GNOME, Hyprland | AMD, the rolling distro, and the only place every desktop is packaged, including Hyprland. |
| `e2-lowend-nixos` | E2, 2 vCPU, 4 GB | none | NixOS | Weston, Sway | Stands in for a low-end laptop. NixOS is the one distro where the package's GL path is native. |
| `t4-nixos` | N1 (Skylake-era) | NVIDIA T4 | NixOS | Hyprland, Weston, Sway | Hyprland on a real GPU, and the NVIDIA open kernel module on NixOS. |
| `l4-ubuntu` | G2 (Cascade Lake) | NVIDIA L4 | Ubuntu 24.04 | GNOME, KDE, Weston | The newest NVIDIA GPU, with the big two desktops on a GPU. |
| `p4-ubuntu` | N1 | NVIDIA P4 | Ubuntu 24.04 | Weston, Sway | Pascal, the oldest generation GCP still offers. |
| `v100-ubuntu2204` | N1 | NVIDIA V100 | Ubuntu 22.04 | Weston, GNOME | Volta, and the older Ubuntu LTS (older Mesa and Mutter). |
| `p100` | | NVIDIA P100 | | | Always SKIP: GCP no longer offers the P100 in any zone. |

AMD Zen 3 is covered by `scripts/cloud-test.sh` itself, because `runic-builder` is an AMD EPYC
7B13 (Milan, Zen 3). The full pass on this branch passed there (see
[Other checks](#other-checks)). Cascade Lake is the L4 row's host CPU (G2).

Why some desktops need help to run headless:

- **Hyprland** won't start without a KMS device. Its backend (Aquamarine) gets its buffer allocator
  from a DRM device, even for headless outputs. On a GPU-less VM the matrix loads `vkms`, the kernel's
  virtual display, and runs `seatd` so the test user can open it. It does this only while Hyprland
  runs: wlroots (Sway) picks up any DRM device it finds, vkms or vgem, then fails to allocate buffers
  on it ("gbm_bo_create failed: Permission denied"), and Ravel's render check times out. Two earlier
  runs failed Sway's render check on Arch for this reason. That was a matrix fault, not Ravel's, and
  it's why the GPU-less rows have no DRM device at all, like a real machine without a GPU.
- With the vgem render node loaded, KWin 6.8 behaves differently (bug 5 below).
- Non-NixOS distros have no `/run/opengl-driver`, which is where the Nix-built shell looks for its GL
  driver (bug 1). After the "as shipped" smoke test, the matrix links Mesa from Ravel's own nixpkgs
  there (`remote/link-gl-drivers.sh`, plus the host's NVIDIA libraries on GPU rows) so the rest of the
  desktop checks can run. Running with `--no-gl-shim` turns this off.

## Results

### Combined table

Rows are machines, columns are gate groups. "host and test setup" shows swap/zram (needed by
`--verify-lifecycle` 4b) and the fixtures check from bug 2. Each desktop cell shows the worst of
that desktop's 10 checks, plus the GPU path the shell picked.

| Machine | CPU | Distro | GPU | host and test setup | C++ tests | smoke | offscreen --verify-* gates | --verify-resume | Weston | Sway | KDE (KWin) | GNOME (Mutter) | Hyprland | Cost |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Intel Ice Lake (N2, AVX-512), Ubuntu 24.04 LTS | Intel Ice Lake (AVX-512), 4 vCPU, 15.6 GB | Ubuntu 24.04.5 LTS | none (Mesa software) | **FAIL** 1/2: ravel-tests closure has its fixtures | PASS 17/17 | PASS 1/1 | PASS 18/18 | PASS 1/1 | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **SKIP(not in covering set)** | $0.02 |
| Intel Sapphire Rapids (C3, AVX-512 + AMX), Fedora 45 | Intel Sapphire Rapids (AVX-512, AMX), 4 vCPU, 15.6 GB | Fedora Linux 45 (Cloud Edition) | none (Mesa software) | **FAIL** 1/2: ravel-tests closure has its fixtures | **FAIL** 1/17: presentation | PASS 1/1 | **FAIL** 1/18: palette | PASS 1/1 | **CRASH** 2/10: smoke test (as shipped), pixel check (rounded corners); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 5/10: smoke test (as shipped), render check, pixel check (rounded corners), startup cold, …; qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **SKIP(10/10: not packaged for Fedora 45)** | $0.01 |
| AMD Zen 2 (N2D Rome), Arch Linux | AMD Rome, 4 vCPU, 15.6 GB | Arch Linux | none (Mesa software) | **FAIL** 1/2: ravel-tests closure has its fixtures | PASS 17/17 | PASS 1/1 | **FAIL** 1/18: palette | PASS 1/1 | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 5/10: smoke test (as shipped), render check, pixel check (rounded corners), startup cold, …; qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **CRASH** 1/10: smoke test (as shipped); qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | $0.01 |
| Low-end laptop stand-in (E2, 2 vCPU, 4 GB), NixOS | AMD Rome, 2 vCPU, 3.8 GB | NixOS 27.05 (Axolotl) | none (Mesa software) | **FAIL** 1/2: ravel-tests closure has its fixtures | PASS 17/17 | PASS 1/1 | PASS 18/18 | PASS 1/1 | **SKIP(1/10: not in this build: rav-55-speed-1 not merged)** qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **SKIP(1/10: not in this build: rav-55-speed-1 not merged)** qt-dmabuf, llvmpipe (LLVM 21.1.8, 256 bits) | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | $0.01 |
| NVIDIA T4 (Turing) on N1, NixOS | n1-standard-4 | nixos | nvidia-tesla-t4 | **SKIP(GPUs unavailable to this project: its billing account is free tier ("non-TPU accelerators are not available"); upgrading the billing account lifts it)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(row skipped)** | $0.00 |
| NVIDIA L4 (Ada) on G2, Ubuntu 24.04 LTS | g2-standard-4 | ubuntu | nvidia-l4 (built into G2) | **SKIP(GPUs unavailable to this project: its billing account is free tier ("non-TPU accelerators are not available"); upgrading the billing account lifts it)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | $0.00 |
| NVIDIA P4 (Pascal) on N1, Ubuntu 24.04 LTS | n1-standard-4 | ubuntu | nvidia-tesla-p4 | **SKIP(GPUs unavailable to this project: its billing account is free tier ("non-TPU accelerators are not available"); upgrading the billing account lifts it)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | $0.00 |
| NVIDIA V100 (Volta) on N1, Ubuntu 22.04 LTS | n1-standard-4 | ubuntu | nvidia-tesla-v100 | **SKIP(GPUs unavailable to this project: its billing account is free tier ("non-TPU accelerators are not available"); upgrading the billing account lifts it)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | $0.00 |
| NVIDIA P100 (Pascal) | n1-standard-4 | ubuntu | nvidia-tesla-p100 | **SKIP(no capacity: GCP no longer offers the P100 in any zone (gcloud compute accelerator-types list has none))** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(row skipped)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | **SKIP(not in covering set)** | $0.00 |

### Every offscreen gate

| Machine | host has swap or zram (lifecycle 4b) | ravel-tests closure has its fixtures | actions | app-icon | auth-read | boosts-vim | browser-discovery | config-writer | credentials | essentials | importer | lifecycle | palette | presentation | reader | tabmodel | update-watcher | url | wonder-icons | --smoke-test | settings | lifecycle | sleep-ui | palette | icons | context-actions | autofill | essentials | clipboard | auth-read | private-session | agent-bridge | ricing-onboarding | popouts | tile-folders | import | reader | space-organizer | resume (tests-on shell) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| n2-icelake-ubuntu | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS |
| c3-sapphire-fedora | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS |
| n2d-zen2-arch | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS |
| e2-lowend-nixos | PASS | **FAIL** | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS | PASS |

### Desktops

The first column, "smoke test (as shipped)", is the package exactly as built (bug 1). The other
columns ran with the GL shim on non-NixOS rows. Startup numbers are medians of 3 runs with a 20-tab
session, from exec to the first sidebar frame and to the first page on screen. Every row renders
in software (Mesa llvmpipe), since no GPU row could run.

| Machine · desktop | smoke test (as shipped) | compositor starts | graphics info | smoke test (Wayland) | render check | pixel check (rounded corners) | startup cold | startup warm | GPU-probe cache | compositor stayed up | GPU path the shell picked |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| n2-icelake-ubuntu · Weston | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/weston/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 778 ms, page 922 ms (median of 3) | PASS sidebar 546 ms, page 639 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2-icelake-ubuntu · Sway | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/sway/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 769 ms, page 962 ms (median of 3) | PASS sidebar 545 ms, page 685 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2-icelake-ubuntu · KDE (KWin) | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/kde/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 1620 ms, page 1794 ms (median of 3) | PASS sidebar 1401 ms, page 1520 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2-icelake-ubuntu · GNOME (Mutter) | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/gnome/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 773 ms, page 1058 ms (median of 3) | PASS sidebar 555 ms, page 729 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| c3-sapphire-fedora · Weston | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/weston/smoke-as-shipped.log | PASS | PASS | PASS | PASS | **FAIL** exit 1; log logs/weston/rounded-corners.log | PASS sidebar 742 ms, page 882 ms (median of 3) | PASS sidebar 540 ms, page 602 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| c3-sapphire-fedora · Sway | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/sway/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 730 ms, page 926 ms (median of 3) | PASS sidebar 533 ms, page 622 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| c3-sapphire-fedora · KDE (KWin) | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/kde/smoke-as-shipped.log | PASS | PASS | PASS | **FAIL** exit 1; log logs/kde/render-check.log | **FAIL** exit 1; log logs/kde/rounded-corners.log | **FAIL** no first page frame in 30 s; log logs/kde/startup-cold.log | **FAIL** no first page frame in 30 s; log logs/kde/startup-warm.log | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| c3-sapphire-fedora · GNOME (Mutter) | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/gnome/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 767 ms, page 1292 ms (median of 3) | PASS sidebar 584 ms, page 928 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| c3-sapphire-fedora · Hyprland | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | **SKIP(not packaged for Fedora 45)** | unknown |
| n2d-zen2-arch · Weston | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/weston/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 810 ms, page 953 ms (median of 3) | PASS sidebar 572 ms, page 645 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2d-zen2-arch · Sway | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/sway/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 806 ms, page 1023 ms (median of 3) | PASS sidebar 570 ms, page 716 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2d-zen2-arch · KDE (KWin) | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/kde/smoke-as-shipped.log | PASS | PASS | PASS | **FAIL** exit 1; log logs/kde/render-check.log | **FAIL** exit 1; log logs/kde/rounded-corners.log | **FAIL** no first page frame in 30 s; log logs/kde/startup-cold.log | **FAIL** no first page frame in 30 s; log logs/kde/startup-warm.log | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2d-zen2-arch · GNOME (Mutter) | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/gnome/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 796 ms, page 1347 ms (median of 3) | PASS sidebar 587 ms, page 1038 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| n2d-zen2-arch · Hyprland | **CRASH** exit 134 (SIGABRT): Failed to create RHI (backend 2); log logs/hyprland/smoke-as-shipped.log | PASS | PASS | PASS | PASS | PASS | PASS sidebar 1079 ms, page 1780 ms (median of 3) | PASS sidebar 838 ms, page 1343 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| e2-lowend-nixos · Weston | PASS | PASS | PASS | PASS | PASS | PASS | PASS sidebar 1526 ms, page 2118 ms (median of 3) | PASS sidebar 1099 ms, page 1299 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |
| e2-lowend-nixos · Sway | PASS | PASS | PASS | PASS | PASS | PASS | PASS sidebar 1503 ms, page 2081 ms (median of 3) | PASS sidebar 1067 ms, page 1523 ms (median of 3) | **SKIP(not in this build: rav-55-speed-1 not merged)** | PASS | Qt wayland; presentationMode qt-dmabuf; GL llvmpipe (LLVM 21.1.8, 256 bits) (EGL Mesa Project); EGL dma-buf import supported; presentation GPU <none> |

Earlier passes, kept for comparison: `1215-2225-f480` (first full pass of the CPU rows, where Sway
on Arch failed because of the vkms/vgem harness fault) and `1215-2313-109a` (where Weston on Ubuntu
died once, bug 8). Both are under `~/.cache/ravel/matrix-runs/`.

## Bugs found

The NullBee `report_bug` tool isn't available in this worker's session, so these are listed here
and in the hand-off for Bird to file (project `ravel`, feature `RAV-58`).

1. **The Nix package aborts at startup on every non-NixOS desktop (high).** On Ubuntu 24.04,
   Fedora 45 and Arch, under every compositor tried (Weston, Sway, KWin, Mutter, Hyprland),
   `ravel-shell --smoke-test` from the package dies with SIGABRT before showing anything. Qt prints
   `Failed to create RHI (backend 2)` (the backtrace ends in
   `QSGRenderLoop::handleContextCreationFailure` → `qFatal`). The reason: the Nix-built shell finds
   its GL driver only in `/run/opengl-driver`, which exists on NixOS alone, so it gets no OpenGL
   context. It should fall back to software rendering, or at least say what's missing, instead of
   aborting. `--print-graphics-info` in the same state reports "failed to create temporary
   OpenGL/EGL probe context" and still says `presentationMode wayland-dmabuf`. Once Mesa from Ravel's
   nixpkgs is linked into `/run/opengl-driver` (what the matrix does after the as-shipped check),
   every desktop starts. Anyone installing the flake package on a non-NixOS distro hits this today.
   It's the "smoke test (as shipped)" column.
2. **ravel-tests can't run on any machine except the one that built it (medium, test packaging).**
   Some tests find their fixture files through a source path stored as `QStringLiteral`, which is
   UTF-16 in the binary. Nix's reference scanner only sees ASCII store paths, so that source tree
   (`…-source`, the shell's test data) is not part of the `ravel-tests` closure. Copied to another
   machine, `ravel-config-writer-tests` (44 checks), `ravel-presentation-tests` (25),
   `ravel-tabmodel-tests` (23) and `ravel-wonder-icons-tests` (2) fail. `scripts/cloud-test.sh`
   can't see this, because it builds and tests on the same machine. The matrix finds such paths
   (`lib/utf16-store-refs.py`), ships them as well, and reports the gap as the
   "ravel-tests closure has its fixtures" FAIL in "host and test setup". The real C++ test results
   are then the ones in the table.
3. **A lifecycle test fails whenever a timestamp contains "312" (low, flaky test).**
   `ravel-lifecycle-tests` › `testSandboxedSpaceSavesNoResumePoint` checks
   `!bytes.contains("312")` against the whole saved-session JSON, so it fails whenever any timestamp
   in that JSON happens to contain the digits 312. Seen once on the Fedora/C3 row (epoch ≈
   1797399312). It passed 30 of 30 runs on rerun.
4. **A presentation test is flaky on 4-vCPU machines (low, timing).**
   `ravel-presentation-tests` › "RAV-47 §6.2 #4: qt-dmabuf organizer steady-state keeps
   overlayCovered=false; wayland-dmabuf picker toggles overlayCovered cleanly" failed in 3 of the 9
   offscreen passes on matrix VMs (twice on C3/Fedora, once on N2D/Arch). It hasn't failed on the
   builder. The check switches the presentation mode and opens or closes the Space picker, then
   asserts after a single `processEvents()`, so a slower machine can still see the old state.
5. **Under KWin 6.8 with no DRM device, the page never appears (medium).** In a KWin 6.8.4
   session (headless `--virtual`) on a machine with no GPU and no DRM device at all, the shell starts
   and draws the sidebar, and the page loads. But the page never reaches the screen: startup reports
   no "first page on screen" in 30 s, and `--render-check` times out with `pageLoaded=true,
   sceneGraphRendered=false`, meaning the window stopped rendering frames. This happens every time on
   Fedora 45 and on Arch. An A/B test on the same Arch image (run `1215-2244-d27e`) shows the
   device is what matters: with the vgem render node loaded it passes, without it it fails. KWin 5.27 (Ubuntu 24.04), Mutter, Sway
   and Weston are fine in the same no-device setup. Real users get this setup in VMs without
   3D acceleration. KWin's own log (kept as `logs/kde/compositor.log`) says "Attempting to load the
   OpenGL scene" → "Found no render device!" at start, then keeps running, and the "compositor
   stayed up" check passes. So KWin composites without GL in this setup, and something in that path
   never lets Ravel's page frames through. The cause could be on KWin's side, but Ravel draws its
   own sidebar fine there, so it should be able to show the page too.
6. **`--verify-palette` (an AGENTS.md gate) fails on 4-vCPU machines (medium: a gate that depends on
   machine size).** Check `3.socket-latency-and-exec` requires the Palette socket's p95 latency
   under 10 ms. On the 4-vCPU matrix VMs it measured 12.6–15.8 ms (median 0.4–1.4 ms) and failed in
   5 of their 9 offscreen passes, across all three CPUs (the 2-vCPU E2 passed its one pass). On the 16-vCPU builder it passes. One slow
   request in twenty is enough to fail it. Either the limit or the way it is measured (p95 of a short
   burst, with the event loop polled every 5 ms) needs loosening for ordinary laptops.
7. **The render check sometimes captures a blank page frame (low, probably a race in the check).**
   On Fedora 45 + Weston 15, `--render-check` failed with `hasVariance=false, corner=#1c1c1e` (the
   page frame was all one colour) in 2 of 3 passes: once in the render check, once in the pixel
   check, never both in one pass. The same page renders correctly in the other step and at startup,
   so the check probably takes the first frame after "loaded" before the content is painted.
8. **Weston 13 died once under the render check (unknown cause; not proven to be Ravel's).** On
   Ubuntu 24.04, Weston 13.0.0 exited without a word in its log while `--render-check` ran (1 of 3
   passes), so every later check on that desktop failed with "Connection refused". The matrix now
   detects this: the check during which the compositor died keeps its result, later checks are
   SKIP(compositor exited during …), and "compositor stayed up" FAILs with the exit status and the
   kernel log tail. If a client can crash Weston, that's Weston's bug. It's still worth a look,
   since it happened while Ravel was the only client.

## What was skipped, and why

- **All four GPU rows (T4, L4, P4, V100): SKIP, because the billing account is free tier.** GCP
  refuses to create any VM with a GPU on this project ("non-TPU accelerators are not available"
  while the billing account is in the free tier). The matrix recognises that refusal and records the
  row as SKIP with the reason instead of trying every zone. Erik will decide about upgrading the
  billing account. Afterwards, the GPU rows run on their own with:

  ```sh
  scripts/matrix/run.sh --rows t4-nixos,l4-ubuntu,p4-ubuntu,v100-ubuntu2204 --parallel 3
  ```

  The estimate for that is **$3.32** (1.25 h per row at Spot prices; the real rows here took about
  10 minutes each, so the real cost should be well under $1). The NVIDIA side (host libraries linked
  next to Mesa, `nvidia-drm` modesetting, Hyprland on the GPU's KMS device through seatd) is written
  but has never run on a GPU. Expect some fixing on the first GPU run.
- **P100: SKIP.** GCP no longer offers the P100 in any zone (`gcloud compute accelerator-types list`
  has none), so it's in the matrix only as a SKIP row. K80 was left out as agreed.
- **Hyprland on Fedora 45 and Ubuntu: SKIP / not in the set.** Neither distro packages Hyprland
  (Fedora 45's repositories and Ubuntu 24.04's have no `hyprland`). It runs on Arch (with vkms) and
  is in the T4/NixOS row for the GPU case.
- **GPU-probe cache: SKIP everywhere.** rav-55-speed-1 (the GPU-probe cache, `gpu.json`) isn't
  merged into `main`, so this build has no cache to check. The check is written: two
  `--print-graphics-info` runs in one profile, and the second must say its presentation GPU came
  from the cache. It turns itself on once a build mentions the cache.
- **AMD Zen 3 and Intel Cascade Lake have no CPU row of their own.** Zen 3 is the builder's CPU
  (`scripts/cloud-test.sh` passes there), and Cascade Lake is the G2 (L4) host, which is skipped with
  the GPU rows.

## Cost

| What | Estimate | Actual |
| --- | --- | --- |
| Final pass, all 9 rows (5 skipped before creating anything) | $3.74 (1.25 h per row) | **$0.05** (4 VMs, 7–9.5 min each) |
| Everything for RAV-58: 37 row runs (development, Ctrl-C proof, A/B tests, three passes) | — | $0.22 |
| Image bakes (3 helper VMs, about 10 min each) and one NixOS debug VM | — | about $0.05 |
| Image storage (Arch 0.5 GB + NixOS 1.8 GB archive), kept | — | about $0.12 a month |
| **Total spent** | | **about $0.27** |

VM cost is Spot price × seconds the VM existed (`rows/<row>/meta.env`: `VM_SECONDS`, `USD`), with
2026-12-15 Cloud Billing catalog prices (Americas) in `matrix.toml`, plus disk at $0.10/GB-month.
The builder's time isn't included. It's the shared, already-running `runic-builder`; this task
built only the NixOS image (three times) and Mesa there, through the shared lock, and reused the
existing Ravel build. A rough figure for the GPU rows: estimated $3.32 for all four. At the roughly
10 minutes per row seen here, they'd cost under $0.60.

## Other checks

- **`scripts/cloud-test.sh` still passes on this branch.** Commit `d00738b`, 41 of 41 steps
  PASS, 0 failed, 0 skipped, on `runic-builder` (AMD EPYC 7B13, Zen 3, no AVX-512). The only change
  cloud-test sees is that its steps now live in `scripts/lib/test-steps.sh`, which the matrix shares.
  Its table is the same, except that a step killed by a signal now reads CRASH. Nothing it uses
  changed after `d00738b`.
- **shellcheck** (`-S warning`) is clean on every script in `scripts/matrix/`,
  `scripts/lib/test-steps.sh` and `scripts/cloud-test.sh`.
- **Matrix faults found and fixed along the way** (none of these are Ravel bugs): Sway failing on a
  vkms or vgem card; Hyprland needing a KMS device and a seat; Hyprland's IPC socket path being too
  long; the NixOS image refusing SSH because OS Login's PAM module denies non-OS-Login users; KWin
  logging to the journal instead of its log file; the project's 32-vCPU quota (shared with other
  VMs) being mistaken for "no capacity" (the run now waits for room); and the report repeating a
  skipped row's reason in every cell.

## Fixes from the review of 01c5eef

The independent review found the cloud safety sound and asked for four fixes. Each is proven:

1. **`bake-images.sh --delete` deleted nothing but exited 0.** It passed the whole tab-separated
   `gcloud` line as the image name. Now it reads the name, family and date separately, deletes only
   the families asked for, and exits 1 if any delete fails. Proof: a throwaway image
   `ravel-matrix-throwaway-proof` (family `ravel-matrix-throwaway`, from a 10 GB disk, both deleted
   since). With a stub `gcloud` whose delete fails, `--delete throwaway` printed "could not delete
   image …" and exited 1. For real, it deleted the image and exited 0. `--list` then showed only the
   Arch and NixOS images, untouched.
2. **The fixtures check showed PASS when its scan failed.** The scan script now exits 1 on a
   missing tests build or a failing `nix-store -qR`, and `run.sh` checks its status. A failed scan
   makes "ravel-tests closure has its fixtures" SKIP(could not scan the tests build) and the report
   header says so. Proof: run `1216-0054-55b3` (row e2-lowend-nixos) with `RAVEL_MATRIX_FAULT=scan`,
   a test hook that points the scan at a path that doesn't exist. The cell read SKIP(could not scan
   the tests build), and the four C++ tests that need the fixtures FAILed, as expected without them.
3. **A row whose test script died part-way showed PASS k/k.** `run.sh` now records the script's
   exit status (`ROW_RC` in `meta.env`), and the report treats a non-zero status, or a `row.log`
   with no end line, as described in [How to run it](#how-to-run-it). Proof: in the same run, the
   test script was killed with TERM during the C++ tests (`ROW_RC=143`). The report shows
   ERROR(test script exited 143 part-way) in "host and test setup", 15 PASS and 4 FAIL for the steps
   that ran, and SKIP(not run: test script exited 143 part-way) for the 19 offscreen steps and every
   desktop check it never reached. No cell claims PASS for a step that didn't run, and the run
   printed "some rows did not pass", the exit-1 path. Its VM cost $0.001 and was deleted; the
   leftovers check said "nothing of run 1216-0054-55b3 remains" and "nothing labelled
   ravel-matrix=1 remains".
4. **report.md never marked the GL driver workaround.** It now does, in the header and in every
   desktop cell that used it. Rebuilt from the kept `final-8f368d3` results: 18 cells marked,
   none on the NixOS rows (which have a native GL driver), and the result columns otherwise
   unchanged.

Also done from the review's list: the cleanup sweep stops after 10 minutes; a run cleans up only
its own VMs and disks (only `--clean` sweeps all); the leftovers check also finds unlabelled boot
disks by name; `--max-usd` checks the 2 h worst case, and the estimate counts IPv4 addresses;
a setup failure shows as ERROR, not SKIP; `run.sh` exits 1 when a row didn't pass; costs show 3
decimals; each invocation is appended to `invocations.log` instead of overwriting `run.env`'s
history; `GL_DRIVERS=linked by the matrix` is written only when linking worked; the doc counts and
the SIGINT note above.

The re-check of d94132c found one new bug from fix 3: the trailing newline of
`expected-offscreen.txt` became an empty step, so every row got a blank SKIP(not run) column and
"host and test setup" counted one step too many (the proof above first said 20 offscreen steps; it
is 19). Blank lines are now ignored. Proof: re-rendering the killed-row run gives 19 SKIP(not run)
cells, no blank column and setup "1/3"; a normal e2-lowend-nixos run (`1216-0107-e4fa`, $0.004)
gives setup "1/2" (the fixtures FAIL of bug 2), no blank column and no "not run" cell anywhere, and
its leftovers check said "nothing of run 1216-0107-e4fa remains". That run's presentation test also
failed once on the 2-vCPU machine (bug 4, the first time below 4 vCPUs). Also from the re-check:
`bake-images.sh --delete` now says "no image in family ravel-matrix-NAME" for a family with no
image and exits 1 if listing the images fails, and a bake's run id has a random part like a run's.

Not done:

- Checking the Arch image's `.sig` (today its SHA-256 comes from the same mirror, which proves the
  download is intact but not where it came from).
- Creating the bake helper VM through `gce_create` instead of repeating its Spot, label and
  metadata flags.
- Renaming the branch to carry `rav-58`: a fix builder is building on `rav-55-hw-matrix`, so it
  keeps its name. The commits carry RAV-58.

## Fixes (branch `TheAirick/rav-58-matrix-fixes`)

Proof run: `1216-0136-e888` at `ee78a45` (the fixes plus the review fixes `d94132c`), rows
n2-icelake-ubuntu, c3-sapphire-fedora, n2d-zen2-arch and e2-lowend-nixos, with
`--no-gl-shim --repeat-flaky 10`. Every desktop check ran the package as built. Its report
(`~/.cache/ravel/matrix-runs/1216-0136-e888/report.md`) was rebuilt after `e19051a` (below). It cost
**$0.067** (estimate $0.43). The leftovers check said "nothing labelled ravel-matrix=1 remains", and
`gcloud compute instances list` / `disks list` filtered on that label are empty. That is the only
matrix run this fix needed. `scripts/cloud-test.sh` on `ee78a45`: 0 steps failed, 0 skipped.

### What changed in the matrix

| Check | Before (`final-8f368d3`, GL shim on) | After (`1216-0136-e888`, no shim) |
| --- | --- | --- |
| smoke test (as shipped), Ubuntu/Fedora/Arch, every desktop | CRASH (SIGABRT, `Failed to create RHI`) on all 13 | PASS on all 13 |
| KDE (KWin 6.8) on Fedora and Arch: render check, pixel check, startup | FAIL (no page in 30 s) | PASS; startup page 931 ms (Fedora), 1113 ms (Arch) |
| ravel-tests closure has its fixtures | FAIL on all 4 rows | PASS on all 4 rows |
| `ravel-lifecycle-tests`, 10 more runs | (failed once in 9 passes) | 10/10 on all 4 rows |
| `ravel-presentation-tests`, 10 more runs | (failed 3 in 9 passes on 4 vCPU) | 10/10 on the three 4-vCPU rows; 4/10 on the 2-vCPU E2 (new bug 9) |
| render check + pixel check, 10 more runs each | (blank frame in 2 of 3 on Fedora/Weston) | 10/10 and 10/10 on all 4 rows |
| `--verify-palette` | FAIL on 2 rows (bug 6, not in scope) | PASS on all 4 (still timing-dependent) |
| Weston 13 (Ubuntu) | died once (bug 8) | died once more, SIGSEGV in kiosk-shell (below) |

### Per bug

1. **Nix package aborts on non-NixOS (fixed).** Cause: nixpkgs' libglvnd looks for EGL vendors only
   in `/run/opengl-driver`, which exists only on NixOS, and a Nix-glibc process can't load the
   host's Mesa or NVIDIA driver anyway. So Qt got no OpenGL and `qFatal`'d. Fix: the package carries
   nixpkgs' Mesa (`RAVEL_FALLBACK_GL_DRIVER_DIR`, `flake.nix`). `ravel-shell` points GL/EGL/GBM/VA/Vulkan
   at it **only when `/run/opengl-driver` is missing** and the user hasn't chosen an EGL vendor
   themselves. The GL-only variables are set for Ravel alone and removed again for every host
   program Ravel starts (`config/HostEnvironment.h`: xdg-open, the file manager, the restart after
   an update). If OpenGL still can't start, the shell switches Qt Quick to its software renderer and
   says so in one line. If the window's renderer fails later, it prints what failed and
   `QT_QUICK_BACKEND=software`, then exits 1 instead of aborting. `--print-graphics-info` now shows
   `Graphics drivers: system|bundled|user (…)` and `Qt Quick renderer: OpenGL|software`.
   Cost: the `.#ravel` closure grows from 1.7 GiB to 2.5 GiB (Mesa 272 MiB + LLVM 550 MiB on disk,
   about 154 MiB compressed to download). On NixOS it is downloaded but never loaded.
2. **ravel-tests lacks its fixtures (fixed).** Cause: the fixture path is a UTF-16 `QStringLiteral`,
   invisible to Nix's reference scanner. Fix: `ravel-tests` also writes the path as ASCII to
   `share/ravel-tests/test-data-path`, so the source tree is in its closure.
3. **Lifecycle test fails when a timestamp contains "312" (fixed).** Cause: a substring search over
   the whole JSON. Fix: walk the JSON and flag only a `resume` key/value or a number equal to 312 or
   1800. A positive control (the same Space with shared logins must save `resume` = 312) proves the
   walk still sees a resume point.
4. **Presentation §6.2 #4 flaky (fixed).** Cause: it asserted `overlayCovered` after one
   `processEvents()`. Fix: wait up to 3 s for the expected value, then require it to hold for 150 ms.
   Locally, under a CPU hog on one core, the old build failed this check 1 in 6 times and the new one 0 in 6.
5. **KWin 6.8 with no render device shows nothing (KWin's, not Ravel's; matrix fixed).** Cause: KWin
   6.8 composites only with OpenGL. With no DRM node and no `/dev/udmabuf`, `Compositor::start()`
   logs "Found no render device!" … "We are going to quit KWin now", calls `qApp->quit()` before its
   event loop runs (a no-op), keeps accepting clients and never paints or sends a frame callback.
   Repro: `docs/investigations/rav-58-kwin-repro/run.sh` (nixpkgs KWin 6.8.4 `--virtual` in bwrap). A
   100-line wl_shm client gets 0 frame callbacks in 5 s with no device, and about 300 with
   `/dev/udmabuf`. No client can be shown, so Ravel has nothing to fall back to. A real Plasma session
   always has its KMS device. Fix in the matrix: KWin 6+ on a row without a DRM render node gets
   udmabuf loaded (or its mode opened) and put back afterwards. KWin's log on both rows now reads
   "Chose /dev/udmabuf as the primary GPU … OpenGL compositing has been successfully initialized".
7. **Render check sometimes captured a blank page frame (fixed).** Cause: the check took the first
   frame after "loaded", before the page content was painted. Fix: if the frame has no content yet,
   keep polling (and asking for updates) for up to 5 s; the result line reports
   `waitedForContentMs`. A frame that is still blank after 5 s still fails.
8. **Weston 13 crash (not fixed, out of scope; new evidence).** It happened again on Ubuntu 24.04
   during "startup cold". The kernel log (`logs/weston/dmesg-after-compositor-exit.log`) has
   `weston: segfault at ffffffffffffff80 … error 5 in kiosk-shell.so[+0x3c50]`: a read through a NULL
   list link minus 0x80 (`container_of` on an empty or freed list) inside Weston's kiosk shell, while
   Ravel windows open and close. That points at Weston 13's kiosk-shell, not at Ravel.

New, found by this run:

9. **Two presentation checks are flaky on a shared-core 2-vCPU machine (low, timing; not fixed).**
   On e2-lowend-nixos, "Bug #3: clicking dividerPinnedToggle again expands Pinned section" and
   "Bug #6: default unset Tab Group folder icon renders crisp Theme.iconPrimary" failed in 7 of 11
   runs, never on the 4-vCPU rows. It isn't this branch: they run before the one test this branch
   changed, and no QML or model code changed. Locally, the old (`1a2fe34`) and new Nix builds both
   pass them every time on one core, even with a CPU hog, but a slower debug build fails them too.
   Bug #3's mechanism is in the test: collapsing Pinned removes rows and moves the divider through
   ListView's transitions, and the test clicks the second time at the old scene position after one
   `processEvents()`, so on a slow machine the click misses. It should look up the toggle again and
   wait for `pinnedCollapsed` to change.

Also fixed: `e19051a` (in `scripts/matrix/lib/matrix.py`, from `d94132c`): `expected-offscreen.txt`'s
trailing newline made an expected step named "" that no row records, so every row showed
"host and test setup" as SKIP(1/3: missing from the results) plus an untitled column. It now reads
PASS 2/2.

### NixOS is unchanged

`--print-graphics-info`, same Weston 16 headless setup, old package `3d0iidkj…` (main `1a2fe34`) vs
new `djf5r89c…`:

| Where | Before | After |
| --- | --- | --- |
| e2-lowend-nixos matrix row (NixOS 27.05) | EGL Mesa, GL llvmpipe (LLVM 21.1.8), qt-dmabuf, GPU device llvmpipe | identical, plus `Graphics drivers: system (/run/opengl-driver)`, `Qt Quick renderer: OpenGL` |
| Erik's NixOS PC (private headless Weston, throwaway HOME) | EGL Mesa, GL llvmpipe, qt-dmabuf, GPU device RTX 4070 SUPER / NVIDIA 595.104.02; smoke exit 0 | identical, plus `Graphics drivers: system (/run/opengl-driver)`; smoke exit 0 |
| runic-builder (Debian 12, no `/run/opengl-driver`) | "failed to create temporary OpenGL/EGL probe context", qsg-texture; Wayland smoke **exit 134** | `Graphics drivers: bundled (…mesa-26.3.2)`, EGL Mesa, GL llvmpipe, qt-dmabuf; smoke exit 0 |

## Fixes from the review of ee78a45 / 8cfdf0e

The review approved bugs 2, 3, 4, 5 and 7 and the NixOS behaviour, and asked for two fixes plus
some nice-to-haves. Branch tip after this: `800777c` + this doc. It is merged with local main `fb92aea`.

1. **`.#ravel` stays lean; `.#ravel-portable` ships Mesa** (`50ddfcd`).
   - **The problem:** the bundled Mesa (mesa-26.3.2 + llvm-21.1.8-lib) was in `.#ravel`, which
     NixOS and RunicOS install and never load it from.
   - **The fix:** `ravel-shell` now reads the fallback tree at run time from
     `RAVEL_FALLBACK_GL_DRIVER_DIR`, then removes it from its environment. A Ravel restarted through
     the wrapper after an update therefore picks up the new package's Mesa. The compile-time define
     is gone.
   - `.#ravel-portable` is `.#ravel` plus a binary wrapper (`--inherit-argv0`) that sets the
     variable to `pkgs.mesa`.
   - `packages.default` stays `.#ravel`. README and packaging/README tell other distros to install
     `ravel-portable`.

   Closure sizes (on runic-builder):

   | Package | Bytes | Size |
   | --- | --- | --- |
   | main `fb92aea`'s base `.#ravel` (`3d0iidkj`) | 1,805,327,584 | 1.68 GiB |
   | `.#ravel` (`nnyjcnq6`) | 1,808,598,936 | 1.68 GiB |
   | `.#ravel-portable` (`vik5nnnf`) | 2,671,282,608 | 2.49 GiB |

   - Lean `.#ravel` has no mesa-26.3.2 and no llvm-21 in its closure.
   - Lean `.#ravel` is +3.1 MiB over the base, which is new code from main.
   - `.#ravel-portable` is +823 MiB over lean `.#ravel`: llvm-21.1.8-lib 599 MiB plus Mesa.

   Plain `.#ravel` on a distro other than NixOS still never aborts. On runic-builder (Debian 12,
   private Weston) it prints "no OpenGL driver could be loaded (graphics drivers: none), so Ravel
   draws in software … on other distros install ravel-portable (from the same flake) or start Ravel
   through nixGL for GPU drawing". It shows `Qt Quick renderer: software` and the smoke test exits 0.
   `.#ravel-portable` there shows `Graphics drivers: bundled (…mesa-26.3.2)`, GL llvmpipe and
   qt-dmabuf, and the smoke test exits 0.
2. **No host program gets Ravel's GL variables** (`00d57c6`).
   - **The problem:** stdin_json "Send To" actions and the password-manager CLIs went through
     `posix_spawn(environ)`. Main's new rules-editor launch used Qt directly.
   - **The fix:** all three now use `HostEnvironment` (`Envp` for posix_spawn).
   - **New test, part 1 (ravel-actions-tests):** with Ravel's GL variables set, four launch paths
     each start a stub that dumps its environment: a stdin_json action, a detached action, Open
     Actions Folder via xdg-open, and `HostEnvironment::startDetached`. Each dump must contain none
     of the GL variables, the user's own `XDG_DATA_DIRS`, and the rest of the environment.
   - **New test, part 2:** a source scan lists every process launch in `shell/src` and `shell/qml`
     and fails on any that bypasses `HostEnvironment`.
   - `ravel-credentials-tests` checks `runSubprocess` the same way.
   - **Negative controls:** with `environ` put back, the tests fail with 12 and 8 failures.
3. **Nice-to-haves done:**
   - **NVIDIA:** with NVIDIA's proprietary driver loaded off NixOS, Ravel prints one notice line, and
     `--print-graphics-info` adds a "Graphics note:" line.
   - **Vulkan isolation:** the bundled Vulkan is isolated with `VK_DRIVER_FILES`/`VK_ICD_FILENAMES`
     (only the bundled ICDs) and `VK_LOADER_LAYERS_DISABLE=~implicit~`, for Ravel only.
   - **Report:** report.md marks KDE cells where the matrix gave KWin `/dev/udmabuf`
     ("udmabuf given").
   - **KWin repro:** `kwin-repro/run.sh` now exits non-zero unless the bug reproduces. Run on this
     PC: A 0 callbacks, B 297, exit 0.
   - **Matrix packages:** the matrix ships `.#ravel` to NixOS rows and `.#ravel-portable` to the
     others, and the report says which.

Checks:

- **NixOS is unchanged** (Erik's PC, private headless Weston, throwaway HOME):
  - Main's package and the lean `.#ravel` give the same `--print-graphics-info` (EGL Mesa, llvmpipe,
    qt-dmabuf, GPU device RTX 4070 SUPER / NVIDIA 595.104.02), apart from the two added lines
    (`Graphics drivers: system (/run/opengl-driver)`).
  - Smoke test exits 0 with both.
- **Matrix run `1216-0245-d7f3`** (`--no-gl-shim`): cost **$0.036**. The leftovers check said
  "nothing labelled ravel-matrix=1 remains", and `gcloud` instances and disks with that label are
  empty.
  - **n2-icelake-ubuntu with `.#ravel-portable`:**
    - smoke test (as shipped) PASS on Weston, Sway, KDE and GNOME;
    - render check, pixel check and startup PASS on Sway, KDE and GNOME;
    - graphics info shows "bundled (…mesa-26.3.2)" and C++ tests pass 19/19.
    - Weston 13 died again during the render check (the same `kiosk-shell.so+0x3c50` segfault, bug 8).
    - `--verify-settings` check 22 (RAV-48 rules page, from main) read "9 rules · 3 problems" where
      it expects 2. It passed 22/22 here in both lean and portable mode (6 runs on one core), on
      the builder and on the NixOS row; unexplained, for the RAV-48 owner.
  - **e2-lowend-nixos with `.#ravel`:**
    - every desktop check PASS, graphics info "system (/run/opengl-driver)";
    - presentation Bug #3/#6 failed again (bug 9);
    - two new gates from main failed on this slow shared-core VM: `--verify-motion`
      sidebar-dock with 200 tabs (p95 2.9 ms against a 2.0 ms limit) and `--verify-crash` check 2.
- **`scripts/cloud-test.sh` on `800777c`:** 2 steps failed.
  - **`cargo test`:** a doctest saw a stale `ravel_ipc` in the builder's shared cargo-target dir.
    `cargo test --workspace` in the same run's source with a fresh target dir passes everything,
    and so does `cargo test -p ravel-cli --doc` locally; no Rust changed on this branch.
  - **`--verify-palette` 3.socket-latency (bug 6, p95 12.2 ms against a 10 ms limit):** A/B on the
    loaded builder, alternating the previous build (`djf5r89c`, passed before) and this one, fails
    check 3 in 4 of 5 runs for each. When the builder was quiet, both passed (p95 8.0 and 5.9 ms).
  - Every other step passed, including the new actions and credentials tests and the packaged smoke
    test.

Not done (for Backlog):

- an NVIDIA pass-through (nix-gl-host style, probed in a child process first);
- the wrapper variables from wrapQtApps (`QT_PLUGIN_PATH`, `QML(2)_IMPORT_PATH`, `FONTCONFIG_FILE`,
  `LADYBIRD_*`), which still reach host programs; this predates this branch.

## Fixes from the re-check of 593a4a7

The re-check left one must-fix and asked for the umask 002 problem and three cheap nice-to-haves.

1. **`openUrl` never uses Qt's launcher while Ravel's GL variables are set** (`c78daf2`).
   - **The problem:** `HostEnvironment::openUrl` fell back to `QDesktopServices::openUrl` when
     `xdg-open` was missing. Qt's generic launcher then started firefox or google-chrome itself,
     with Ravel's GL and Vulkan variables.
   - **The fix:** while `changed()` is true it tries `xdg-open`, then `gio open` (both with the host
     environment), then the desktop portal over D-Bus (`OpenURI` for URLs, `OpenFile` with an
     `O_PATH` descriptor for local files and folders), and otherwise returns false. The callers
     already pass a false on.
   - **New test (ravel-actions-tests):** one stub per step: an `xdg-open` stub, a `gio` stub, a
     stand-in portal on a private `dbus-daemon` (it records the OpenURI URL and the file behind the
     OpenFile descriptor), and no portal (false). Every step checks that no `firefox`,
     `google-chrome`, `mozilla`, `netscape` or `opera` stub ran.
   - Headless, Qt's offscreen platform has no launcher at all, so a browser stub can't show the
     old fallback. The test therefore also counts calls to the one function that reaches
     `QDesktopServices`, and it must stay at 0.
   - **Negative controls:** with the `QDesktopServices` fallback put back, step 4 fails; with the
     portal step taken out, the three step-3 checks fail.
2. **A umask 002 rules file is accepted in the user's private group** (`1ce5496`).
   - **The problem:** Ubuntu's umask 002 makes `rules.toml` 0664. `fileIsSafeForRun` refused any
     group-writable file, so Settings showed an extra "run hooks in this file will be ignored"
     problem, and `--verify-settings` check 22 failed on the Ubuntu row.
   - **The fix, as OpenSSH decides for `~/.ssh`:** group write is fine when the group is the
     user's private group: named like the user, the user's primary group, with no members but the
     user. This applies to the file and to the folders around it.
   - **Still refused:** shared groups (NixOS's `users`, which is everyone's primary group, or any
     group with another member), unknown groups, and world write.
   - **Tests (ravel-rules-tests):**
     - a umask 022 file is safe;
     - a real umask 002 file is safe exactly when its group is the user's private group;
     - the same holds for a group-writable folder;
     - pure checks of a private group (no members, or only the user), a shared group, NixOS's
       `users`, a group that isn't the primary one, and an unknown group.
3. **Nice-to-haves:**
   - **Optimus** (`7dd2a17`): the GL probe reads `GL_RENDERER`. The NVIDIA note is shown only when
     drawing really falls to the CPU: no context, or llvmpipe, softpipe or swrast. On an Optimus
     laptop the bundled Mesa drives the Intel or AMD GPU, so the note no longer shows there. The
     ravel-portable hint is shown whenever the lean package finds no driver.
   - **Scan rules** (`a22070b`): the launch scan also refuses `new QProcess`,
     `make_unique`/`make_shared<QProcess>`, `QProcess::execute` and `startCommand(`.
   - **Comment:** `use_gl_driver_tree` says that a new variable must also go into the test's
     `kRavelOnlyGlVariables`.

Checks:

- **Local:** ctest 21/21, `--smoke-test`, `--verify-settings` and `--verify-context-actions` pass,
  and so does `nix flake check --no-build`. The new actions and rules tests passed 5 and 3 runs on
  one core.
- **Non-NixOS simulation on Erik's PC** (bwrap, no `/run/opengl-driver`, no `/dev/dri`, private
  Weston):

  | Package | NVIDIA module | Renderer | NVIDIA note | Smoke test |
  | --- | --- | --- | --- | --- |
  | `.#ravel-portable` | visible | llvmpipe | shown | exit 0 |
  | `.#ravel-portable` | hidden | llvmpipe | not shown | exit 0 |
  | lean `.#ravel` | visible | none (software renderer) | shown, plus the ravel-portable hint | exit 0 |

- **`scripts/cloud-test.sh` on `7dd2a17`:** 0 steps failed, 0 skipped.
  - Every C++ test passed, including the new D-Bus portal test, which ran with the packaged
    `dbus-daemon`.
  - `--verify-settings` passed 22/22, and every other gate passed too, including
    `--verify-palette` (p95 6.7 ms), `--verify-crash` and `--verify-motion`.
  - `cargo test --workspace` passed 159 tests.
- **Matrix, n2-icelake-ubuntu with `.#ravel-portable`** (`--no-gl-shim`, `--max-usd 0.25`):
  - **Guard:** run.sh's `--max-usd` checks the 2 h worst case ($0.25 for this row). A local guard
    sent TERM 40 min after the VM appeared, which bounds the spend at $0.083.
  - **First try, `1216-0452-edc3`:** ERROR before any test ran, $0.007. The cloud builder went down
    (`TERMINATED`) while it was copying the closure to the VM, so its ssh timed out.
  - **Second try, `1216-0651-047a`:** $0.030, so this round's Spot spend is **$0.037**. Both runs'
    leftovers checks were empty, and `gcloud` instances and disks labelled `ravel-matrix=1` list
    nothing.
  - **Passed:**
    - `--verify-settings` **22/22** (check 22 failed on this row before the umask fix);
    - the offscreen gates 20/20, `--verify-resume`, the smoke test, and the new actions tests;
    - ravel-rules-tests took the real private-group path: "a umask 002 file is safe exactly when
      its group (1002) is the user's private group (it is)";
    - the smoke test as shipped, render check, pixel check and startup on Weston, Sway, KDE and
      GNOME, all with `.#ravel-portable`'s Mesa (llvmpipe, qt-dmabuf). Weston didn't crash this
      time.
  - **One C++ failure, a timing check:** ravel-rules-tests "reload: a renamed-over save is live
    in 314 ms (< 300)" (RAV-48's hot-reload test, on the 4-vCPU VM). That save holds no run rule,
    so the changed `fileIsSafeForRun` isn't on its path. The same row passed it in `1216-0245-d7f3`.
