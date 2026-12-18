//! Build metadata resolved from wrapper environment variables with compiled-in git fallback.

use std::env;

/// 1980-01-02T00:00:00Z: rejects 0, 1970, and Nix synthetic SOURCE_DATE_EPOCH (1980-01-01, 315532800/315532801).
const MIN_VALID_BUILD_EPOCH: i64 = 315_619_200;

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

/// Version string printed by `--version` (e.g. `0.1.0 (85e5f7e, 2026-12-18)`).
pub fn cli_version() -> String {
    let rev = build_rev();
    let date = build_date();
    format_cli_version(env!("CARGO_PKG_VERSION"), rev.as_deref(), date.as_deref())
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
}
