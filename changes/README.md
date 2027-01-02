# Change fragments

Each user-visible change adds **one** file to `unreleased/`, named `RAV-<n>-<slug>.md`:

```markdown
---
kind: new
---
One sentence about what changed for the user.

One or two sentences of detail.
```

`kind` is `new`, `fixed` or `smaller`. Write for everyone: no file names, paths, commit hashes, issue keys, links or code.
Engine updates add `ladybird-<YYYY-MM-DD>.md` instead, with `kind: engine` and one to six `- ` highlights.

Check with `python3 scripts/changelog.py --check`. Cutting a release folds the fragments into `CHANGELOG.md` and deletes
them. Releases after `0.1.0-nightly.17` use plain SemVer (`v0.2.0` onward), but the release tools still make
`-nightly.<N>` versions until RAV-597 is done. Full format and release steps: [AGENTS.md](../AGENTS.md) §6.
Version policy: NullBee Project Brain, `agent_instructions` (`nullbee resume ravel`).
