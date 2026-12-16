# RAV-58: hardware test matrix on throwaway cloud machines

NullBee: RAV-58 (a sub-feature of RAV-55). Date: 2026-12-15/16. Branch `TheAirick/rav-55-hw-matrix`.
Results below are from matrix run `@@RUN_ID@@` of commit `@@COMMIT@@` (the Ravel build itself is the
same as `main` at `1a2fe34`; this branch only adds scripts).

## Summary in plain words

@@SUMMARY@@

## How to run it

```sh
scripts/matrix/run.sh --list                         # the rows
scripts/matrix/run.sh --estimate                     # cost estimate only (stops if it is above --max-usd, default $25)
scripts/matrix/run.sh                                # the whole matrix, 2 VMs at a time
scripts/matrix/run.sh --rows n2d-zen2-arch           # one row
scripts/matrix/run.sh --rows t4-nixos,l4-ubuntu,p4-ubuntu,v100-ubuntu2204 --parallel 3   # the GPU rows
scripts/matrix/run.sh --clean                        # delete anything left labelled ravel-matrix=1
scripts/matrix/bake-images.sh arch nixos             # (re)make the two images GCP doesn't provide
```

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
- Cells read **PASS**, **FAIL**, **CRASH** (the process died on a signal, e.g. SIGABRT) or
  **SKIP(reason)**. A group cell such as "C++ tests" shows the worst of its steps
  (CRASH > FAIL > SKIP > PASS) and names the steps that didn't pass. A SKIP is never shown as PASS.

### Cost and safety rules the scripts enforce

- Every VM is Spot, with `--max-run-duration=2h`, `--instance-termination-action=DELETE`, and labels
  `ravel-matrix=1`, `ravel-matrix-run=<run id>` and `ravel-matrix-row=<row>`. No service account,
  OS Login off, and the run's own throwaway SSH key only (project keys blocked).
- At most 3 VMs at a time (default 2). The estimate is printed first, and the run refuses to start
  if it is over `--max-usd` (default 25).
- On any exit, including Ctrl-C and TERM, the cleanup stops the row jobs and deletes every VM of
  the run, including ones still being created. Then it deletes anything else labelled
  `ravel-matrix=1` (VMs and unattached disks) and prints the leftovers check, which must say
  "nothing labelled ravel-matrix=1 remains" (otherwise it prints `LEAK`).
- One matrix run or image bake at a time (`~/.cache/ravel/matrix.lock`), so that global sweep never
  deletes another run's VMs.
- The SSH key and the ssh-agent live in a `mktemp -d` directory (mode 700) that is deleted on exit.
  No key, token or IP is written to the repo or the report.
- No firewall, network or IAM changes: the default network's existing SSH and internal rules are enough.
- Two images GCP doesn't provide are baked by `bake-images.sh`: Arch, from the official Arch cloud
  image with its SHA-256 checked, and NixOS, built from `scripts/matrix/images` with the same nixpkgs
  as Ravel. They are labelled `ravel-matrix-image=1`. @@IMAGES@@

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
| `n2d-zen2-arch` | AMD Zen 2 (N2D Rome) | none (vgem + vkms) | Arch | Weston, Sway, KDE, GNOME, Hyprland | AMD, the rolling distro, and the only place every desktop is packaged, including Hyprland. |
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
  runs: wlroots (Sway) picks up a vkms card too, then can't allocate buffers on it and never repaints.
  That made Sway's render check fail in an earlier run, which was a matrix fault, not Ravel's.
- The Arch row also loads **vgem**, a render node with no display, so KWin and Mutter see a DRM
  device. Fedora and Ubuntu rows have none. That difference turned out to matter for KWin (bug 5 below).
- Non-NixOS distros have no `/run/opengl-driver`, which is where the Nix-built shell looks for its GL
  driver (bug 1). After the "as shipped" smoke test, the matrix links Mesa from Ravel's own nixpkgs
  there (`remote/link-gl-drivers.sh`, plus the host's NVIDIA libraries on GPU rows) so the rest of the
  desktop checks can run. Running with `--no-gl-shim` turns this off.

## Results

@@TABLES@@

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
4. **A presentation test failed once on Sapphire Rapids (low, probably timing).**
   `ravel-presentation-tests` › "RAV-47 §6.2 #4: qt-dmabuf organizer steady-state keeps
   overlayCovered=false; wayland-dmabuf picker toggles overlayCovered cleanly" failed on the C3/Fedora
   row in run `1215-2225-f480`. It passed on the other machines and on the builder. The check toggles
   the presentation mode and opens or closes the Space picker with only a single `processEvents()`
   between each step and the assertion, so a slower or busier machine can see the old state.
5. **Under KWin 6.8 with no DRM device, the page never appears (medium).** In a KWin 6.8.4
   session (headless `--virtual`) on a machine with no GPU and no DRM device at all, the shell starts
   and draws the sidebar, and the page loads. But the page never reaches the screen: startup reports
   no "first page on screen" in 30 s, and `--render-check` times out with `pageLoaded=true,
   sceneGraphRendered=false`, meaning the window stopped rendering frames. This happens every time on
   Fedora 45. On Arch it was shown by A/B on the same image (run `1215-2244-d27e`): with only the
   vgem render node present it passes, without it it fails. KWin 5.27 (Ubuntu 24.04), Mutter, Sway
   and Weston are fine in the same no-device setup. Real users get this setup in VMs without
   3D acceleration. The cause could be on KWin's side (software compositing), but the shell should
   still show the page.

## What was skipped, and why

@@SKIPS@@

## Cost

@@COST@@

## Other checks

@@OTHER@@
