# Change fragments

Each user-visible change adds **one** file to `unreleased/` (usually one per branch), named
`RAV-<n>-<slug>.md`, holding its own release-note entry:

```markdown
---
kind: new
---
One sentence about what changed for the user.

One or two sentences of detail.
```

`kind` is `new`, `fixed` or `smaller`. Write for everyone: no file names, paths, commit hashes,
issue keys, links or code. The headline is made bold for you.

Engine updates (the nightly Ladybird bump) add `ladybird-<YYYY-MM-DD>.md` instead, with the new
pin's date, `kind: engine` and one to six plain-English highlights from the Ladybird team:

```markdown
---
kind: engine
---
- Pages with large tables scroll more smoothly.
```

`scripts/changelog.py --check` validates the fragments, `changes/nightly.json`, and `CHANGELOG.md`.
Once per install to Erik's PC, Bird runs `scripts/cut-nightly.sh` on local `main` to fold the
fragments into a new `<version>-nightly.<N>` section of `CHANGELOG.md`, bump `changes/nightly.json`,
delete the fragments, and commit `"Release <version>-nightly.<N>"`. The nightly Ladybird bump job
does not cut because it installs nothing.
Everywhere (Nix, CMake, Cargo, and `scripts/changelog.py --check-release`), a tree is a clean
nightly release iff `changes/nightly.json` gives `N > 0`, there are no unreleased fragments, the
top `CHANGELOG.md` header matches `N`, and the git tree is clean; otherwise builds carry `+dev`
(shown as `(test build)` in Settings → About). The full rules are in AGENTS.md §6.
