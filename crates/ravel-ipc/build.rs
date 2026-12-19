#[path = "build_nightly.rs"]
mod build_nightly;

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
        let pkg_version = env::var("CARGO_PKG_VERSION").unwrap_or_else(|_| "0.1.0".to_owned());
        let res = build_nightly::resolve_nightly_version(repo_root, &pkg_version);
        for path in res.watch_paths {
            println!("cargo:rerun-if-changed={}", path.display());
        }
        if let Some(ver) = res.version {
            println!("cargo:rustc-env=RAVEL_BUILD_VERSION_COMPILED={ver}");
        }
    }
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
