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
When a build is cut, `scripts/changelog.py --release nightly` folds the fragments into a new
`<version>-nightly.<N>` section of `CHANGELOG.md`, bumps `changes/nightly.json`, and deletes the
fragments. Uncut, dev, or dirty builds automatically show `+dev` after the last nightly number.
Use `scripts/changelog.py --check-release` before publishing a nightly build.
The full rules are in AGENTS.md §6.
