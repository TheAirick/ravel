# Upstream issue: Linux GPU seccomp policy kills `ladybird-gpu` on `mincore` during WebGL context creation (RAV-69)

**Filed:** [LadybirdBrowser/ladybird#19067](https://github.com/LadybirdBrowser/ladybird/issues/19067). Until upstream lands a fix, Ravel carries the workaround as
`pins/ladybird-patches/0002-allow-gpu-mincore.patch` (12 lines added in
`Libraries/LibSandbox/Seccomp.cpp`), tested by
`tests/ladybird-regressions/gpu-seccomp-mincore/run.sh`.

## Duplicate check

Searched `LadybirdBrowser/ladybird` issues and PRs on 2026-12-17 for `mincore`, `syscall 27`,
`disallowed syscall unknown (27)`, and `allow_gpu_device_operations` + `webgl`. No open or closed
issue or PR mentions `mincore` in the GPU seccomp policy.

---

## Issue to post

**Title:** LibSandbox: `ladybird-gpu` crashes with SIGSYS (`mincore`) when a page creates a WebGL context on Linux

### Summary

On Linux systems using `libglvnd`, creating a WebGL context (`canvas.getContext("webgl")`) kills
`ladybird-gpu` with `SIGSYS` because `libglvnd`'s `eglGetDisplay()` calls `mincore(2)` (syscall 27
on x86_64) to probe whether the native GBM display pointer passed by ANGLE is readable, and
`mincore` is not in `SeccompPolicy::allow_gpu_device_operations()`.

Because `Application`'s compositor restart counter (`max_compositor_restart_count = 3`) never
decays over a browser session, visiting a few WebGL-using pages (such as YouTube) triggers four
compositor crashes, permanently demotes the session from GPU painting to CPU software painting, and
leaves subsequent WebGL crashes able to hit `VERIFY_NOT_REACHED()` in
`Libraries/LibWebView/Application.cpp`.

### Operating system

Linux

### Distro/package (if Linux)

NixOS (x86_64, Linux 6.18, libglvnd + ANGLE, built from source from the commit below).

### Architecture

x86_64

### Commit hash

`58189a555caa16a1e4999ff916a672d006400c1d` (master, 2026-12-17)

### Steps to reproduce

1. Save the minimal HTML test case below as `webgl-mincore.html`.
2. Run:
   ```sh
   ladybird --headless=text --temporary-profile file:///path/to/webgl-mincore.html
   ```
   (or open `webgl-mincore.html` in a normal browser window).

### Expected behavior

The page creates a WebGL context (or gracefully returns `null` if unavailable) without killing
`ladybird-gpu`.

### Actual behavior

`ladybird-gpu` immediately dies with `SIGSYS` and restarts, and `getContext("webgl")` returns
`null`:

```text
Sandbox violation in .ladybird-gpu-w: disallowed syscall unknown (27), architecture 0xc000003e, ...
ladybird-render(...): Failed to receive message_id: 41
Compositor process died, restarting (1/3)
```

Backtrace of the `SIGSYS` core dump in `ladybird-gpu`:

```text
mincore (libc)
eglGetDisplay (libEGL.so.1 / libglvnd)
rx::FunctionsEGL::initialize (ANGLE libGLESv2)
Compositor::OpenGLContext::create_on_display (Services/Compositor/OpenGLContext.cpp)
Compositor::CanvasHost::create_webgl_context
```

### URL for a reduced test case

N/A

### HTML/SVG/etc. source for a reduced test case

```html
<!doctype html>
<html>
<head><meta charset="utf-8"><title>WebGL mincore repro</title></head>
<body>
<canvas id="c" width="64" height="64"></canvas>
<p id="out">pending</p>
<script>
const gl = document.getElementById("c").getContext("webgl");
document.getElementById("out").textContent = gl ? "WEBGL_OK" : "WEBGL_NULL";
</script>
</body>
</html>
```

### Proposed fix

In `Libraries/LibSandbox/Seccomp.cpp`:

1. Allow `mincore` in `SeccompPolicy::allow_gpu_device_operations()`:
   ```cpp
   SECCOMP_APPEND_ALLOW_SYSCALL_IF_DEFINED(*this, mincore);
   ```
2. Add `CASE_SYSCALL_NAME(mincore)` to `syscall_name()` so any future diagnostics print `mincore`
   instead of `unknown (27)`.

`mincore(2)` only inspects residency for ranges already mapped in the calling process's own address
space and cannot modify memory or open files. Since Linux 5.2 (commit `134fca9063ad`, *"mm/mincore.c:
make mincore() more conservative"*, backported to stable kernels, addressing CVE-2019-5489), for
file mappings the caller neither owns nor can write, the kernel reports every page as resident
rather than revealing page-cache state. Chromium's Linux GPU and baseline seccomp policies
(`IsAllowedAddressSpaceAccess` in `syscall_sets.cc`) likewise allow `mincore`. Returning an errno
instead of allowing `mincore` causes `libglvnd` to treat the GBM display pointer as invalid and
fail WebGL initialization.
