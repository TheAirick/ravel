use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    let manifest_dir = env::var("CARGO_MANIFEST_DIR").unwrap_or_else(|_| ".".to_owned());
    let manifest_path = Path::new(&manifest_dir);

    watch_git_head(manifest_path);

    if let Some(ts) = run_git(manifest_path, &["log", "-1", "--format=%ct"]) {
        println!("cargo:rustc-env=RAVEL_BUILD_TIMESTAMP_COMPILED={ts}");
    }
    if let Some(rev) = run_git(manifest_path, &["rev-parse", "--short", "HEAD"]) {
        println!("cargo:rustc-env=RAVEL_BUILD_REV_COMPILED={rev}");
    }

    // Only stamp nightly version when building from a checkout that includes changes/nightly.json.
    // Nix's ravelRust derivation excludes changes/ so bumping N never rebuilds Rust crates.
    if let Some(repo_root) = manifest_path.parent().and_then(Path::parent) {
        if let Some(ver) = resolve_compiled_nightly_version(repo_root) {
            println!("cargo:rustc-env=RAVEL_BUILD_VERSION_COMPILED={ver}");
        }
    }
}

fn resolve_compiled_nightly_version(repo_root: &Path) -> Option<String> {
    let counter_path = repo_root.join("changes").join("nightly.json");
    if !counter_path.is_file() {
        return None;
    }
    println!("cargo:rerun-if-changed={}", counter_path.display());

    let unreleased_dir = repo_root.join("changes").join("unreleased");
    if unreleased_dir.exists() {
        println!("cargo:rerun-if-changed={}", unreleased_dir.display());
    }
    let changelog_path = repo_root.join("CHANGELOG.md");
    if changelog_path.exists() {
        println!("cargo:rerun-if-changed={}", changelog_path.display());
    }
    println!("cargo:rerun-if-env-changed=RAVEL_CHANNEL");

    let counter_text = fs::read_to_string(&counter_path).ok()?;
    let number = parse_nightly_number(&counter_text)?;
    if number == 0 {
        return None;
    }
    let pkg_version = env::var("CARGO_PKG_VERSION").unwrap_or_else(|_| "0.1.0".to_owned());
    let base = format!("{pkg_version}-nightly.{number}");

    let is_nightly_channel = env::var("RAVEL_CHANNEL").ok().as_deref() == Some("Nightly");
    let git_clean = run_git_allow_empty(repo_root, &["status", "--porcelain"])
        .map(|s| s.is_empty())
        .unwrap_or(false);
    let head = run_git(repo_root, &["rev-parse", "HEAD"]);
    let counter_commit = run_git(
        repo_root,
        &["log", "-1", "--format=%H", "--", "changes/nightly.json"],
    );
    let counter_matches_head = head.is_some() && head == counter_commit;
    let no_unreleased = !has_unreleased_fragments(&unreleased_dir);
    let header_matches = changelog_first_header(&changelog_path)
        .map(|line| line.starts_with(&format!("## {base} · ")))
        .unwrap_or(false);

    let is_clean_nightly =
        is_nightly_channel && git_clean && counter_matches_head && no_unreleased && header_matches;
    Some(if is_clean_nightly {
        base
    } else {
        format!("{base}+dev")
    })
}

fn parse_nightly_number(json_text: &str) -> Option<u64> {
    let bytes = json_text.as_bytes();
    let needle = b"\"number\"";
    let mut i = 0;
    while i + needle.len() <= bytes.len() {
        if &bytes[i..i + needle.len()] == needle {
            let mut prev = i;
            while prev > 0 && bytes[prev - 1].is_ascii_whitespace() {
                prev -= 1;
            }
            let key_ok = prev > 0 && matches!(bytes[prev - 1], b'{' | b',');
            if key_ok {
                let mut pos = i + needle.len();
                while pos < bytes.len() && bytes[pos].is_ascii_whitespace() {
                    pos += 1;
                }
                if pos >= bytes.len() || bytes[pos] != b':' {
                    return None;
                }
                pos += 1;
                while pos < bytes.len() && bytes[pos].is_ascii_whitespace() {
                    pos += 1;
                }
                let start = pos;
                while pos < bytes.len() && bytes[pos].is_ascii_digit() {
                    pos += 1;
                }
                if pos == start || (pos - start > 1 && bytes[start] == b'0') {
                    return None;
                }
                let mut end = pos;
                while end < bytes.len() && bytes[end].is_ascii_whitespace() {
                    end += 1;
                }
                if end < bytes.len() && !matches!(bytes[end], b',' | b'}') {
                    return None;
                }
                return json_text[start..pos].parse::<u64>().ok();
            }
        }
        i += 1;
    }
    None
}

fn has_unreleased_fragments(unreleased_dir: &Path) -> bool {
    let Ok(entries) = fs::read_dir(unreleased_dir) else {
        return true;
    };
    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(name_str) = name.to_str() else {
            continue;
        };
        if name_str.starts_with('.') || name_str == "README.md" || !name_str.ends_with(".md") {
            continue;
        }
        if entry.file_type().map(|t| t.is_file()).unwrap_or(false) {
            return true;
        }
    }
    false
}

fn changelog_first_header(changelog_path: &Path) -> Option<String> {
    let text = fs::read_to_string(changelog_path).ok()?;
    text.lines()
        .find(|line| line.starts_with("## "))
        .map(str::to_owned)
}

fn run_git_allow_empty(cwd: &Path, args: &[&str]) -> Option<String> {
    let output = Command::new("git")
        .current_dir(cwd)
        .args(args)
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    Some(String::from_utf8(output.stdout).ok()?.trim().to_owned())
}

fn run_git(cwd: &Path, args: &[&str]) -> Option<String> {
    let output = Command::new("git")
        .current_dir(cwd)
        .args(args)
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    let text = String::from_utf8(output.stdout).ok()?;
    let trimmed = text.trim();
    if trimmed.is_empty() {
        None
    } else {
        Some(trimmed.to_owned())
    }
}

fn resolve_git_path(cwd: &Path, rel: &str) -> Option<PathBuf> {
    let p = PathBuf::from(run_git(cwd, &["rev-parse", "--git-path", rel])?);
    Some(if p.is_absolute() { p } else { cwd.join(p) })
}

fn watch_git_head(cwd: &Path) {
    let Some(head_path) = resolve_git_path(cwd, "HEAD") else {
        return;
    };
    if head_path.exists() {
        println!("cargo:rerun-if-changed={}", head_path.display());
        if let Ok(head_text) = fs::read_to_string(&head_path) {
            if let Some(ref_name) = head_text.trim().strip_prefix("ref: ") {
                if let Some(ref_path) = resolve_git_path(cwd, ref_name.trim()) {
                    if ref_path.exists() {
                        println!("cargo:rerun-if-changed={}", ref_path.display());
                    }
                }
            }
        }
    }
    if let Some(packed_refs) = resolve_git_path(cwd, "packed-refs") {
        if packed_refs.exists() {
            println!("cargo:rerun-if-changed={}", packed_refs.display());
        }
    }
}
