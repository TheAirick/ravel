use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

pub struct NightlyResolution {
    pub version: Option<String>,
    pub watch_paths: Vec<PathBuf>,
}

/// Resolves `<pkg_version>-nightly.<N>` (or `+dev`) from the repository tree.
/// Returns `version: None` when `changes/nightly.json` is absent (e.g. inside Nix's `ravelRust`
/// sandbox) so bumping the counter never rebuilds Rust crates.
///
/// Clean-release rule (identical to Nix, CMake, and `scripts/changelog.py --check-release`):
///   1. `changes/nightly.json` has integer `number > 0`;
///   2. zero unreleased `.md` fragments in `changes/unreleased/`;
///   3. top `## ` header in `CHANGELOG.md` starts with `## <pkg_version>-nightly.<N> · `;
///   4. git HEAD exists and `git status --porcelain` is empty.
pub fn resolve_nightly_version(repo_root: &Path, pkg_version: &str) -> NightlyResolution {
    let counter_path = repo_root.join("changes").join("nightly.json");
    if !counter_path.is_file() {
        return NightlyResolution {
            version: None,
            watch_paths: Vec::new(),
        };
    }

    let mut watch_paths = vec![counter_path.clone()];
    let unreleased_dir = repo_root.join("changes").join("unreleased");
    if unreleased_dir.exists() {
        watch_paths.push(unreleased_dir.clone());
    }
    let changelog_path = repo_root.join("CHANGELOG.md");
    if changelog_path.exists() {
        watch_paths.push(changelog_path.clone());
    }

    let Some(counter_text) = fs::read_to_string(&counter_path).ok() else {
        return NightlyResolution {
            version: None,
            watch_paths,
        };
    };
    let Some(number) = parse_nightly_number(&counter_text) else {
        return NightlyResolution {
            version: None,
            watch_paths,
        };
    };
    if number == 0 {
        return NightlyResolution {
            version: None,
            watch_paths,
        };
    }

    let base = format!("{pkg_version}-nightly.{number}");
    let has_head = run_git_non_empty(repo_root, &["rev-parse", "HEAD"]).is_some();
    let git_clean = has_head
        && run_git_allow_empty(repo_root, &["status", "--porcelain"])
            .map(|s| s.is_empty())
            .unwrap_or(false);
    let no_unreleased = !has_unreleased_fragments(&unreleased_dir);
    let header_matches = changelog_first_header(&changelog_path)
        .map(|line| line.starts_with(&format!("## {base} · ")))
        .unwrap_or(false);

    let is_clean_nightly = git_clean && no_unreleased && header_matches;
    NightlyResolution {
        version: Some(if is_clean_nightly {
            base
        } else {
            format!("{base}+dev")
        }),
        watch_paths,
    }
}

pub fn parse_nightly_number(json_text: &str) -> Option<u64> {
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

fn run_git_non_empty(cwd: &Path, args: &[&str]) -> Option<String> {
    run_git_allow_empty(cwd, args).filter(|s| !s.is_empty())
}
