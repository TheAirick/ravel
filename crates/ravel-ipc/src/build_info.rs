//! Build metadata resolved from wrapper environment variables with compiled-in git fallback.

use std::env;

/// 1980-01-02T00:00:00Z: rejects 0, 1970, and Nix synthetic SOURCE_DATE_EPOCH (1980-01-01, 315532800/315532801).
const MIN_VALID_BUILD_EPOCH: i64 = 315_619_200;

const COMPILED_BUILD_VERSION: Option<&str> = option_env!("RAVEL_BUILD_VERSION_COMPILED");
const COMPILED_BUILD_TIMESTAMP: Option<&str> = option_env!("RAVEL_BUILD_TIMESTAMP_COMPILED");
const COMPILED_BUILD_REV: Option<&str> = option_env!("RAVEL_BUILD_REV_COMPILED");

/// Parses a Unix epoch timestamp in seconds, rejecting synthetic 1970/1980 epochs.
pub fn parse_valid_epoch(raw: &str) -> Option<i64> {
    let ts: i64 = raw.trim().parse().ok()?;
    if ts > MIN_VALID_BUILD_EPOCH {
        Some(ts)
    } else {
        None
    }
}

/// Converts Unix epoch seconds to a UTC `YYYY-MM-DD` date string.
pub fn epoch_seconds_to_utc_date(secs: i64) -> String {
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

/// Validates and trims a SemVer version string (with optional prerelease and `+build` metadata).
pub fn sanitize_version(raw: &str) -> Option<String> {
    let s = raw.trim();
    if s.is_empty() || s.len() > 64 {
        return None;
    }
    let (core_and_pre, build) = match s.split_once('+') {
        Some((left, right)) => {
            if right.contains('+') || !is_valid_dot_ident(right) {
                return None;
            }
            (left, Some(right))
        }
        None => (s, None),
    };
    let _ = build;
    let (core, pre) = match core_and_pre.split_once('-') {
        Some((left, right)) => {
            if !is_valid_dot_ident(right) {
                return None;
            }
            (left, Some(right))
        }
        None => (core_and_pre, None),
    };
    let _ = pre;
    let mut parts = core.split('.');
    let major = parts.next()?;
    let minor = parts.next()?;
    let patch = parts.next()?;
    if parts.next().is_some() {
        return None;
    }
    if !is_valid_semver_uint(major) || !is_valid_semver_uint(minor) || !is_valid_semver_uint(patch)
    {
        return None;
    }
    Some(s.to_owned())
}

fn is_valid_semver_uint(part: &str) -> bool {
    !part.is_empty()
        && part.bytes().all(|b| b.is_ascii_digit())
        && (part.len() == 1 || !part.starts_with('0'))
}

fn is_valid_dot_ident(text: &str) -> bool {
    !text.is_empty()
        && text.split('.').all(|seg| {
            !seg.is_empty() && seg.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
        })
}

/// Resolves display version from runtime env override, else compiled stamp, else base package version.
/// An explicit non-empty invalid runtime override falls back to `base` without leaking `compiled`.
pub fn resolve_version(runtime_env: Option<&str>, compiled: Option<&str>, base: &str) -> String {
    if let Some(raw) = runtime_env.map(str::trim).filter(|s| !s.is_empty()) {
        return sanitize_version(raw).unwrap_or_else(|| base.to_owned());
    }
    compiled
        .and_then(sanitize_version)
        .unwrap_or_else(|| base.to_owned())
}

/// Display version string (e.g. `0.1.0-nightly.6` or `0.1.0-nightly.5+dev`).
pub fn build_version() -> String {
    let env_val = env::var("RAVEL_BUILD_VERSION").ok();
    resolve_version(
        env_val.as_deref(),
        COMPILED_BUILD_VERSION,
        env!("CARGO_PKG_VERSION"),
    )
}

/// Validates and trims a short build revision token (alphanumeric plus `.`, `_`, `-`).
pub fn sanitize_rev(raw: &str) -> Option<String> {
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

/// Resolves timestamp from an explicit non-empty runtime env override, else compiled fallback.
pub fn resolve_timestamp(runtime_env: Option<&str>, compiled: Option<&str>) -> Option<i64> {
    if let Some(raw) = runtime_env.map(str::trim).filter(|s| !s.is_empty()) {
        return parse_valid_epoch(raw);
    }
    compiled.and_then(parse_valid_epoch)
}

/// Resolves build revision from an explicit non-empty runtime env override, else compiled fallback.
pub fn resolve_rev(runtime_env: Option<&str>, compiled: Option<&str>) -> Option<String> {
    if let Some(raw) = runtime_env.map(str::trim).filter(|s| !s.is_empty()) {
        return sanitize_rev(raw);
    }
    compiled.and_then(sanitize_rev)
}

/// Source commit timestamp in Unix epoch seconds, when available.
pub fn build_timestamp() -> Option<i64> {
    let env_val = env::var("RAVEL_BUILD_TIMESTAMP").ok();
    resolve_timestamp(env_val.as_deref(), COMPILED_BUILD_TIMESTAMP)
}

/// Source commit date in UTC `YYYY-MM-DD` format, when available (never 1970/1980).
pub fn build_date() -> Option<String> {
    build_timestamp().map(epoch_seconds_to_utc_date)
}

/// Short commit hash for the built source tree, when available.
pub fn build_rev() -> Option<String> {
    let env_val = env::var("RAVEL_BUILD_REV").ok();
    resolve_rev(env_val.as_deref(), COMPILED_BUILD_REV)
}

/// Version string printed by `--version` (e.g. `0.1.0-nightly.6 (85e5f7e, 2026-12-18)`).
pub fn cli_version() -> String {
    let version = build_version();
    let rev = build_rev();
    let date = build_date();
    format_cli_version(&version, rev.as_deref(), date.as_deref())
}

/// Formats `<version> (<rev>, <date>)`, omitting missing pieces cleanly.
pub fn format_cli_version(version: &str, rev: Option<&str>, date: Option<&str>) -> String {
    let rev = rev.map(str::trim).filter(|s| !s.is_empty());
    let date = date.map(str::trim).filter(|s| !s.is_empty());
    match (rev, date) {
        (Some(r), Some(d)) => format!("{version} ({r}, {d})"),
        (Some(r), None) => format!("{version} ({r})"),
        (None, Some(d)) => format!("{version} ({d})"),
        (None, None) => version.to_owned(),
    }
}

/// Formats the first line of `ravel status`, including build hash/date when known.
pub fn format_status_header(
    version: &str,
    rev: Option<&str>,
    date: Option<&str>,
    protocol_version: u32,
) -> String {
    let rev = rev.map(str::trim).filter(|s| !s.is_empty());
    let date = date.map(str::trim).filter(|s| !s.is_empty());
    let meta = match (rev, date) {
        (Some(r), Some(d)) => format!("{r}, {d}; "),
        (Some(r), None) => format!("{r}; "),
        (None, Some(d)) => format!("{d}; "),
        (None, None) => String::new(),
    };
    format!("ravel {version} ({meta}IPC v{protocol_version})")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_valid_epoch_rejects_missing_1970_and_1980() {
        assert_eq!(parse_valid_epoch("1797636600"), Some(1_797_636_600));
        assert_eq!(parse_valid_epoch("  1797636600 \n"), Some(1_797_636_600));
        assert_eq!(parse_valid_epoch(""), None);
        assert_eq!(parse_valid_epoch("unknown"), None);
        assert_eq!(parse_valid_epoch("-1"), None);
        assert_eq!(parse_valid_epoch("0"), None);
        assert_eq!(parse_valid_epoch("1"), None);
        assert_eq!(parse_valid_epoch("315532800"), None);
        assert_eq!(parse_valid_epoch("315532801"), None);
    }

    #[test]
    fn epoch_seconds_to_utc_date_formats_late_utc_day_consistently() {
        // 2026-12-18 23:30:00 UTC -> must always be 2026-12-18 in UTC
        assert_eq!(epoch_seconds_to_utc_date(1_797_636_600), "2026-12-18");
        assert_eq!(epoch_seconds_to_utc_date(1_797_552_000), "2026-12-18");
    }

    #[test]
    fn resolve_prefers_runtime_env_and_does_not_fallback_on_invalid_runtime_override() {
        assert_eq!(
            resolve_timestamp(Some("1797636600"), Some("1797500000")),
            Some(1_797_636_600)
        );
        assert_eq!(
            resolve_timestamp(Some("315532800"), Some("1797500000")),
            None
        );
        assert_eq!(
            resolve_timestamp(Some("  "), Some("1797500000")),
            Some(1_797_500_000)
        );
        assert_eq!(
            resolve_timestamp(None, Some("1797500000")),
            Some(1_797_500_000)
        );

        assert_eq!(
            resolve_rev(Some("9b4e10b-dirty"), Some("85e5f7e")).as_deref(),
            Some("9b4e10b-dirty")
        );
        assert_eq!(resolve_rev(Some("bad\nrev"), Some("85e5f7e")), None);
        assert_eq!(
            resolve_rev(Some(""), Some("85e5f7e")).as_deref(),
            Some("85e5f7e")
        );
    }

    #[test]
    fn format_cli_version_handles_present_and_missing_metadata() {
        assert_eq!(
            format_cli_version("0.1.0", Some("85e5f7e"), Some("2026-12-18")),
            "0.1.0 (85e5f7e, 2026-12-18)"
        );
        assert_eq!(
            format_cli_version("0.1.0", None, Some("2026-12-18")),
            "0.1.0 (2026-12-18)"
        );
        assert_eq!(
            format_cli_version("0.1.0", Some("85e5f7e"), None),
            "0.1.0 (85e5f7e)"
        );
        assert_eq!(format_cli_version("0.1.0", None, None), "0.1.0");
    }

    #[test]
    fn format_status_header_handles_present_and_missing_metadata() {
        assert_eq!(
            format_status_header("0.1.0", Some("85e5f7e"), Some("2026-12-18"), 1),
            "ravel 0.1.0 (85e5f7e, 2026-12-18; IPC v1)"
        );
        assert_eq!(
            format_status_header("0.1.0", None, Some("2026-12-18"), 1),
            "ravel 0.1.0 (2026-12-18; IPC v1)"
        );
        assert_eq!(
            format_status_header("0.1.0", Some("85e5f7e"), None, 1),
            "ravel 0.1.0 (85e5f7e; IPC v1)"
        );
        assert_eq!(
            format_status_header("0.1.0", None, None, 1),
            "ravel 0.1.0 (IPC v1)"
        );
    }

    #[test]
    fn resolved_build_date_never_uses_synthetic_1970_or_1980_epoch() {
        assert!(cli_version().starts_with(env!("CARGO_PKG_VERSION")));
        if let Some(date) = build_date() {
            assert_eq!(date.len(), 10, "expected YYYY-MM-DD, got {date}");
            assert!(!date.starts_with("1980"), "unexpected 1980 date: {date}");
            assert!(!date.starts_with("1970"), "unexpected 1970 date: {date}");
        }
    }

    #[test]
    fn sanitize_version_validates_semver_with_prerelease_and_build_metadata() {
        for good in [
            "0.1.0",
            "0.1.0-nightly.6",
            "0.1.0-nightly.12+dev",
            "1.2.3-rc.1+build.4",
            "  0.1.0-nightly.5+dev \n",
        ] {
            assert_eq!(
                sanitize_version(good).as_deref(),
                Some(good.trim()),
                "expected valid version: {good:?}"
            );
        }
        for bad in [
            "",
            "not-a-version",
            "0.1",
            "0.1.0-",
            "0.1.0+",
            "0.1.0-nightly..6",
            "0.1.0\nbad",
            "0.1.0;rm",
            "0.1.0-nightly.12+dev..1",
            "01.1.0",
        ] {
            assert_eq!(
                sanitize_version(bad),
                None,
                "expected invalid version: {bad:?}"
            );
        }
    }

    #[test]
    fn resolve_version_prefers_runtime_env_and_falls_back_cleanly() {
        assert_eq!(
            resolve_version(
                Some("0.1.0-nightly.12"),
                Some("0.1.0-nightly.5+dev"),
                "0.1.0"
            ),
            "0.1.0-nightly.12"
        );
        assert_eq!(
            resolve_version(
                Some("0.1.0-nightly.12+dev"),
                Some("0.1.0-nightly.5+dev"),
                "0.1.0"
            ),
            "0.1.0-nightly.12+dev"
        );
        assert_eq!(
            resolve_version(Some("bad\nver"), Some("0.1.0-nightly.5+dev"), "0.1.0"),
            "0.1.0"
        );
        assert_eq!(
            resolve_version(Some("   "), Some("0.1.0-nightly.5+dev"), "0.1.0"),
            "0.1.0-nightly.5+dev"
        );
        assert_eq!(resolve_version(None, None, "0.1.0"), "0.1.0");
    }

    #[test]
    fn format_helpers_accept_nightly_and_dev_versions() {
        assert_eq!(
            format_cli_version("0.1.0-nightly.12", Some("85e5f7e"), Some("2026-12-18")),
            "0.1.0-nightly.12 (85e5f7e, 2026-12-18)"
        );
        assert_eq!(
            format_cli_version("0.1.0-nightly.12+dev", Some("85e5f7e"), Some("2026-12-18")),
            "0.1.0-nightly.12+dev (85e5f7e, 2026-12-18)"
        );
        assert_eq!(
            format_status_header(
                "0.1.0-nightly.12+dev",
                Some("85e5f7e"),
                Some("2026-12-18"),
                1
            ),
            "ravel 0.1.0-nightly.12+dev (85e5f7e, 2026-12-18; IPC v1)"
        );
    }
}
