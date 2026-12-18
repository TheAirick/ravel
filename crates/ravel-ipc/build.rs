use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

/// 1980-01-02T00:00:00Z: rejects 0, 1970, and Nix synthetic SOURCE_DATE_EPOCH (1980-01-01, 315532800/315532801).
const MIN_VALID_BUILD_EPOCH: i64 = 315_619_200;

fn main() {
    println!("cargo:rerun-if-env-changed=RAVEL_BUILD_TIMESTAMP");
    println!("cargo:rerun-if-env-changed=RAVEL_BUILD_REV");

    let manifest_dir = env::var("CARGO_MANIFEST_DIR").unwrap_or_else(|_| ".".to_owned());
    let manifest_path = Path::new(&manifest_dir);

    let env_ts = env::var("RAVEL_BUILD_TIMESTAMP").unwrap_or_default();
    let env_rev = env::var("RAVEL_BUILD_REV").unwrap_or_default();

    if env_ts.trim().is_empty() || env_rev.trim().is_empty() {
        watch_git_head(manifest_path);
    }

    let raw_ts = if env_ts.trim().is_empty() {
        run_git(manifest_path, &["log", "-1", "--format=%ct"]).unwrap_or_default()
    } else {
        env_ts
    };

    let raw_rev = if env_rev.trim().is_empty() {
        run_git(manifest_path, &["rev-parse", "--short", "HEAD"]).unwrap_or_default()
    } else {
        env_rev
    };

    let parsed_ts = parse_valid_epoch(&raw_ts);
    let date_iso = parsed_ts.map(epoch_seconds_to_utc_date);
    let clean_rev = sanitize_rev(&raw_rev);

    if let (Some(ts), Some(date)) = (parsed_ts, date_iso.as_deref()) {
        println!("cargo:rustc-env=RAVEL_BUILD_TIMESTAMP_EFFECTIVE={ts}");
        println!("cargo:rustc-env=RAVEL_BUILD_DATE_EFFECTIVE={date}");
    }
    if let Some(rev) = clean_rev.as_deref() {
        println!("cargo:rustc-env=RAVEL_BUILD_REV_EFFECTIVE={rev}");
    }

    let pkg_version = env::var("CARGO_PKG_VERSION").unwrap_or_else(|_| "0.0.0".to_owned());
    let cli_version = format_cli_version(&pkg_version, clean_rev.as_deref(), date_iso.as_deref());
    println!("cargo:rustc-env=RAVEL_CLI_VERSION={cli_version}");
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

fn parse_valid_epoch(raw: &str) -> Option<i64> {
    let ts: i64 = raw.trim().parse().ok()?;
    if ts > MIN_VALID_BUILD_EPOCH {
        Some(ts)
    } else {
        None
    }
}

fn sanitize_rev(raw: &str) -> Option<String> {
    let s = raw.trim();
    if !s.is_empty()
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-'))
    {
        Some(s.to_owned())
    } else {
        None
    }
}

fn epoch_seconds_to_utc_date(secs: i64) -> String {
    let days = secs.div_euclid(86_400);
    // Howard Hinnant's civil-from-days algorithm (0 = 1970-01-01).
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = mp + if mp < 10 { 3 } else { -9 };
    let year = y + if m <= 2 { 1 } else { 0 };
    format!("{year:04}-{m:02}-{d:02}")
}

fn format_cli_version(version: &str, rev: Option<&str>, date: Option<&str>) -> String {
    match (rev, date) {
        (Some(r), Some(d)) => format!("{version} ({r}, {d})"),
        (Some(r), None) => format!("{version} ({r})"),
        (None, Some(d)) => format!("{version} ({d})"),
        (None, None) => version.to_owned(),
    }
}
