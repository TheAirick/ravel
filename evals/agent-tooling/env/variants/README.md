# Tooling Variants (`env/variants/`)

Each subdirectory here is a candidate tooling improvement (for example `v1`, `v2`, `clearer-qt-rules`).

A variant only needs to contain the files it **overrides** on top of `../baseline/`:

- `system_prompt.md` — replaces `baseline/system_prompt.md`
- `system_prompt_append.md` — appends extra instructions to `baseline/system_prompt.md`
- `CLAUDE.md` — replaces `baseline/CLAUDE.md`
- `AGENTS.md` — replaces the frozen `baseline/AGENTS.md`
- `skills/<skill-name>/...` — overlays or adds skill files
- `scripts/<script-path>` — overlays or adds repository scripts
- `tools/<tool-path>` — overlays or adds helper tools placed in the sandbox workspace
- `shims/<binary-name>` — overlays custom executable shims in the sandbox `PATH`
- `env.json` — optional JSON metadata with:
  - `"description"`: plain-English note shown in comparison reports
  - `"env_vars"`: extra default environment variables for the variant
  - `"delete"`: list of relative paths (e.g. `"skills/cua-driver/SKILL.md"`) to remove from baseline

The `repo-live` variant reads `inherit_repo_files` and `inherit_repo_dirs` from the current checkout after loading the baseline. A live `scripts` directory replaces the entire pinned script tree. Repository skills in `.agents/skills` overlay the original global skills. Variant files take precedence over live files, then the harness applies `delete`.

Run the numbered suite from the repository root.

```sh
python3 evals/agent-tooling/harness/run_eval.py --runner codex --variant repo-live --cases '0*,1*,2*' --out /tmp/eval-live
```
