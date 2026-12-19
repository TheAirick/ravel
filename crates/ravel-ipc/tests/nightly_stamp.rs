#[path = "../build_nightly.rs"]
#[allow(dead_code)]
mod build_nightly;

use std::fs;
use std::path::Path;
use std::process::Command;

fn git_available() -> bool {
    Command::new("git")
        .arg("--version")
        .output()
        .map(|o| o.status.success())
        .unwrap_or(false)
}

fn git(root: &Path, args: &[&str]) {
    let status = Command::new("git")
        .current_dir(root)
        .args(args)
        .status()
        .expect("run git");
    assert!(status.success(), "git {args:?} failed");
}

fn write_cut_state(root: &Path, number: u64, date: &str, human_date: &str) {
    fs::write(
        root.join("changes/nightly.json"),
        format!("{{\n  \"number\": {number},\n  \"date\": \"{date}\"\n}}\n"),
    )
    .expect("write nightly.json");
    fs::write(
        root.join("CHANGELOG.md"),
        format!(
            "# What's new in Ravel\n\n## 0.1.0-nightly.{number} · {human_date} · Ladybird engine of December 12, 2026\n\n### New\n\n- **Update {number}.** Plain details.\n"
        ),
    )
    .expect("write CHANGELOG.md");
}

#[test]
fn missing_counter_returns_none_for_nix_sandbox() {
    let dir = tempfile::tempdir().expect("tempdir");
    let res = build_nightly::resolve_nightly_version(dir.path(), "0.1.0");
    assert_eq!(res.version, None);
    assert!(res.watch_paths.is_empty());
}

#[test]
fn unified_tree_rule_matches_across_cut_merge_nofarg_fragment_and_dirty() {
    if !git_available() {
        return;
    }

    let dir = tempfile::tempdir().expect("tempdir");
    let root = dir.path();
    fs::create_dir_all(root.join("changes/unreleased")).expect("mkdir unreleased");
    fs::write(root.join("changes/unreleased/.gitkeep"), "").expect("write .gitkeep");
    fs::write(root.join("README.md"), "hello\n").expect("write README");
    write_cut_state(root, 6, "2026-12-18", "December 18, 2026");

    git(root, &["init", "-b", "main"]);
    git(root, &["config", "user.email", "test@example.com"]);
    git(root, &["config", "user.name", "Test"]);
    git(root, &["add", "."]);
    git(root, &["commit", "-m", "Release 0.1.0-nightly.6"]);

    // 1. Cut commit -> clean 0.1.0-nightly.6.
    assert_eq!(
        build_nightly::resolve_nightly_version(root, "0.1.0").version,
        Some("0.1.0-nightly.6".to_owned())
    );

    // 2. --no-ff merge of a cut commit -> clean 0.1.0-nightly.7.
    git(root, &["checkout", "-b", "cut-7"]);
    write_cut_state(root, 7, "2026-12-19", "December 19, 2026");
    git(root, &["add", "."]);
    git(root, &["commit", "-m", "Release 0.1.0-nightly.7"]);
    git(root, &["checkout", "main"]);
    git(root, &["merge", "--no-ff", "cut-7", "-m", "Merge cut 7"]);
    assert_eq!(
        build_nightly::resolve_nightly_version(root, "0.1.0").version,
        Some("0.1.0-nightly.7".to_owned())
    );

    // 3. Later commit with no fragment -> clean 0.1.0-nightly.7.
    fs::write(root.join("README.md"), "docs only\n").expect("update README");
    git(root, &["add", "README.md"]);
    git(root, &["commit", "-m", "docs only"]);
    assert_eq!(
        build_nightly::resolve_nightly_version(root, "0.1.0").version,
        Some("0.1.0-nightly.7".to_owned())
    );

    // 4. Dirty working tree -> 0.1.0-nightly.7+dev.
    let dirty = root.join("dirty.txt");
    fs::write(&dirty, "dirty\n").expect("write dirty");
    assert_eq!(
        build_nightly::resolve_nightly_version(root, "0.1.0").version,
        Some("0.1.0-nightly.7+dev".to_owned())
    );
    fs::remove_file(&dirty).expect("remove dirty");

    // 5. Later commit with a fragment -> 0.1.0-nightly.7+dev.
    fs::write(
        root.join("changes/unreleased/RAV-84-next.md"),
        "---\nkind: fixed\n---\nA fix.\n\nDetails here.\n",
    )
    .expect("write fragment");
    git(root, &["add", "."]);
    git(root, &["commit", "-m", "add fragment"]);
    assert_eq!(
        build_nightly::resolve_nightly_version(root, "0.1.0").version,
        Some("0.1.0-nightly.7+dev".to_owned())
    );
}
