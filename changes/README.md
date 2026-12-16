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

`scripts/changelog.py --check` validates the fragments. When a build is cut,
`scripts/changelog.py --release nightly` folds them into a new section of `CHANGELOG.md` and
deletes them. The full rules are in AGENTS.md §6.
