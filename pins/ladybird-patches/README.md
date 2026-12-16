# Temporary Ladybird fixes (the patch queue)

Ravel pins upstream Ladybird and never forks it. Ladybird doesn't take pull requests from
non-maintainers (its `CONTRIBUTING.md`), so when an engine bug hurts Ravel users before upstream
fixes it, the fix can live here **for a while**, as a small patch applied on top of the pinned
source. Each patch drops away by itself once upstream fixes the bug.

Today the queue is empty: the engine is plain upstream Ladybird (plus the NixOS packaging patch in
`pins/patches/`, which is a distro packaging change, not an engine fix).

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

- `Test:` runs from the repository root with `bash -c`. `$LADYBIRD_OUT` is the built
  `.#ladybird-engine` and `$RAVEL_OUT` the built `.#ravel`. Exit 0 means the bug is not there.
- Make the diff with `git diff` or `git format-patch` in a Ladybird checkout of the pinned commit
  (paths `a/…` and `b/…`, applied with `-p1`). It must apply with `git apply` exactly, no fuzz.

`flake.nix` applies every `NNNN-*.patch` here, in order, after the NixOS packaging patch. Each
patch file is its own store path, so the engine is rebuilt only when the set of patches or their
contents change. Editing this README changes nothing.

## What the nightly does with them

`scripts/ladybird-nightly.sh` checks every patch against the new upstream source, in order:

| On the new source | Its test without the patch | What happens |
| --- | --- | --- |
| applies cleanly | (not needed) | **kept**; its test also runs with it applied, and a failure there counts as a regression |
| upstream already has the change, or it no longer applies | passes | **dropped** automatically, and the report says so |
| it no longer applies | still fails | the run **stops** with `build-broke`, naming the patch: rebase it by hand |

To see what would happen without building anything:

```sh
scripts/ladybird-nightly.sh --check-patches --source "$(nix flake prefetch --json github:LadybirdBrowser/ladybird/<rev> | jq -r .storePath)"
```

`tests/ladybird-nightly/patch-queue-e2e.sh` shows all three cases with small fake patches.
