# Helping with Ravel

Thank you for wanting to help. Ravel is a very early preview, made by one person with AI helpers, so a clear problem report is worth as much as code.

## Report a problem

Fill in the [problem form](https://github.com/TheAirick/ravel/issues/new/choose). It asks what happened, how to make it happen again, and which version you have.

- **Security problem?** Please don't open a public issue. Follow [SECURITY.md](SECURITY.md) instead.
- **Problem with a web page?** Ravel shows pages with the [Ladybird](https://ladybird.org) engine, but please report it here first. Report it to Ladybird only if the same thing also happens in Ladybird's own browser, without Ravel, and follow [their guide](https://github.com/LadybirdBrowser/ladybird/blob/master/ISSUES.md). If you can't check that, reporting it here is enough.

## Build Ravel

You need a 64-bit Intel or AMD computer with Linux, and [Nix](https://nixos.org/download/) with [flakes](https://wiki.nixos.org/wiki/Flakes) turned on. Nix brings everything else.

```sh
git clone https://github.com/TheAirick/ravel.git
cd ravel
nix develop
```

The first `nix develop` also builds the Ladybird engine. That often takes 30 to 90 minutes, and longer on a slow computer. After that it is quick until Ravel moves to a newer engine.

Then, in the shell it opens (the first build can take another half hour):

```sh
cmake -S shell -B build/shell -G Ninja
cmake --build build/shell
./build/shell/ravel-shell --temporary-profile
```

`--temporary-profile` keeps your test copy apart from a Ravel you already use: it doesn't read or save your tabs, and it doesn't hand over to a Ravel that is already open.

To check what you built without opening a window:

```sh
QT_QPA_PLATFORM=offscreen ./build/shell/ravel-shell --smoke-test
QT_QPA_PLATFORM=offscreen ctest --test-dir build/shell --output-on-failure
```

While iterating on a shell area (such as Mini Ravel or Split View), you can run a fast partial subset of offscreen checks locally before a full test pass:

```sh
scripts/focused-check.sh mini-ravel
scripts/focused-check.sh split-view
scripts/focused-check.sh mini-ravel split-view
```

This helper verifies the build directory matches this checkout and current SDK, builds `ravel-shell` and `ravel-helper-launcher` once with bounded jobs, and runs only the chosen preset's offscreen checks in fresh private sandboxes. It is a partial check only; see [docs/focused-checks.md](docs/focused-checks.md) for coverage limits and when ready related edits can share one final full cloud test.

### Only changing the Rust code?

The `ravel` command and the background helper (`crates/`) need neither the engine nor Nix, only [Rust](https://rustup.rs) and a C compiler:

```sh
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace
```

## Send a change

1. For anything bigger than a small fix, open an issue first, so you don't spend time on something that won't fit.
2. Make the change on a branch of your own copy (fork), and open a pull request to `main`. Keep it to one subject, and say what changes for the person using Ravel.
3. Leave `CHANGELOG.md` alone. We write the release note.

GitHub then runs a few [quick checks](.github/workflows/checks.yml): formatting, lint, and the tests that don't need the browser. For a first pull request they may wait until we allow them to run. They don't build Ravel, so passing them is a good start, not the whole test.

### What happens to your pull request

- We read it and test it ourselves, with the whole browser. We can't promise when, or that every change will go in.
- We may rework it to fit the rest of Ravel.
- We don't use GitHub's merge button. The `main` branch here is published from our own tested copy, so your change arrives with the next update of `main`. GitHub may then show your pull request as closed instead of merged.
