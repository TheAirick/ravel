# Temporary Ladybird fixes (the patch queue)

Ravel pins upstream Ladybird and never forks it. Ladybird doesn't take pull requests from
non-maintainers (its `CONTRIBUTING.md`), so when an engine bug hurts Ravel users before upstream
fixes it, the fix can live here **for a while**, as a small patch applied on top of the pinned
source. A patch that only fixes a bug drops away by itself once upstream fixes it. A patch that adds
an API Ravel uses (like `0001-download-request-hook.patch`) doesn't: without it Ravel doesn't build,
so the nightly stops with `build-broke`, and someone moves Ravel to upstream's way and deletes the
patch by hand.

The queue is whatever `NNNN-*.patch` files are in this folder, and each patch's header says why it is there:

```sh
grep -H '^Why:' pins/ladybird-patches/*.patch
```

Background on individual patches:

- `0001-download-request-hook.patch` (RAV-57: the engine asks Ravel before it writes a download a page started, naming the view, so a flood of files can be held behind one prompt). Checked again on 2026-12-23 against Ladybird's newly reworked downloads: the engine still tells the embedder only a file name before it writes, so the patch stays, but smaller. It now notes which page a download is from in one place, just before the engine's own download steps, instead of passing it through every call, so 2 upstream lines change instead of 13.
- `0002-getter-only-message.patch` (RAV-339: the error for setting a property that has only a getter says so, as in every other browser. console.hetzner.com reads that message, and without it never lists servers or load balancers). Only the words of that one error change. It drops away by itself once Ladybird names the reason in its own words.

- `0003-webview-isolated-world-eval.patch` and `0004-webview-prewire-redirect-veto.patch` also add engine hooks that Ravel calls, so like `0001` they don't drop away by themselves. `0003` still needs its header lines (RAV-596), so the command above doesn't show it.

Besides the queue there is the NixOS packaging patch in `pins/patches/`, which is a distro packaging change, not an engine fix.

## Rules

1. **Only for crashes, security problems, or bugs that break real sites badly.** Not for features,
   not for taste, not for speed.
2. **Small.** A few lines that make the bug go away (a limit, a null check, a guard), not a
   rewrite. If the right fix is large, don't patch: report it upstream and wait.
3. **Every patch has an upstream issue** with a reduced test case (Ladybird's `ISSUES.md` and its
   bug report template), filed by Bird. Until it is filed, `Upstream:` says `not filed yet` and the
   draft lives in `docs/upstream/`.
4. **Every patch has a regression test**: a command that passes when the bug is gone and fails
   when it is there. The nightly runs it against the engine built *without* the patch to decide
   whether the patch is still needed, so it must test the bug, not the patch.
5. **Every patch says when to drop it.**

## File format

`NNNN-short-name.patch`, applied in name order (`0001-…`, `0002-…`). The header, before the first
`diff --git`, holds these lines; `patch` and `git apply` ignore them:

```text
Why: Pages with 10,000 nested elements crash the renderer (stack overflow in layout).
Upstream: https://github.com/LadybirdBrowser/ladybird/issues/NNNNN
Test: tests/ladybird-regressions/deep-nesting/run-plain-ladybird.sh --engine "$LADYBIRD_OUT" --cases div-10000
Drop-when: upstream limits how deep layout recurses (the test passes without this patch).

diff --git a/Libraries/LibWeb/... b/Libraries/LibWeb/...
...
```

- `Test:` runs from the root of the bump's checkout with `bash -c`, offscreen
  (`QT_QPA_PLATFORM=offscreen`) in a throwaway `HOME` and XDG tree, with only `PATH`,
  `$LADYBIRD_OUT` (the built `.#ladybird-engine`), `$RAVEL_OUT` (the built `.#ravel`) and
  `$RAVEL_TESTS_OUT` (the built `.#ravel-tests`, for checks that need test fixtures) passed in.
  Exit 0 means the bug is not there.
- **`Test:` must not build or test in the cloud** (no `scripts/cloud-build.sh`, `scripts/cloud-test.sh` or
  ssh to a builder). It runs on this PC, or on the builder when this PC can't have the build. The nightly holds the
  shared builder's lock while patch tests run, so a test that queued for it would wait on its own
  run, up to the test timeout (900 s), while every other Ravel build waits too.
- **A test that can't run must not pass.** If the engine is missing, a page server doesn't start or
  anything else stops the test from showing the bug, exit 77 (or any non-zero code), never 0: a 0
  drops the patch. Exit 77 stops the run with `build-broke` ("its test could not run") instead of
  counting as a failure.
- A header without `Why:`, `Test:` or `Drop-when:` stops the run with `build-broke`.
- Make the diff with `git diff` or `git format-patch` in a Ladybird checkout of the pinned commit
  (paths `a/…` and `b/…`, applied with `-p1`). It must apply with `git apply` exactly, no fuzz.

`flake.nix` applies every `NNNN-*.patch` here, in order, after the NixOS packaging patch
(`pins/patches/`); the nightly's check applies that one first too, so it sees what the build sees. Each
patch file is its own store path, so the engine is rebuilt only when the set of patches or their
contents change. Editing this README changes nothing.

## What the nightly does with them

`scripts/ladybird-nightly.sh` checks every patch against the new upstream source, in order:

| On the new source | Its test without the patch | What happens |
| --- | --- | --- |
| applies cleanly | (not needed) | **kept**; its test also runs with it applied, and a failure there counts as a regression |
| upstream already has the change, or it no longer applies | passes | **dropped** automatically, and the report says so |
| it no longer applies | still fails | the run **stops** with `build-broke`, naming the patch: rebase it by hand |
| it no longer applies | can't run (exit 77) | the run **stops** with `build-broke`: nothing shows the bug is gone |

A run never passes with a patch left out of the build that wasn't dropped by this table.

To see what would happen without building anything:

```sh
scripts/ladybird-nightly.sh --check-patches --source "$(nix flake prefetch --json github:LadybirdBrowser/ladybird/<rev> |
  python3 -c 'import json, sys; print(json.load(sys.stdin)["storePath"])')"
```

Add `--ravel P --engine P` (built without the patches that don't apply) to run their tests, and
`--apply-drops` to delete the dropped ones; `--apply-drops` refuses to run without both.

`tests/ladybird-nightly/patch-queue-e2e.sh` shows all three cases with small fake patches.
