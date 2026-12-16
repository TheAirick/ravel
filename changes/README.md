# Change fragments

Each branch that changes something users can notice adds **one** file to `unreleased/`, named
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

`scripts/changelog.py --check` validates the fragments. When a build is cut,
`scripts/changelog.py --release nightly` folds them into a new section of `CHANGELOG.md` and
deletes them. The full rules are in AGENTS.md §6.
