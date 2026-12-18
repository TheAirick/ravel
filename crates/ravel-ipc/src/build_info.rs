//! Build metadata embedded at compile time (commit short hash and date).

/// Short commit hash for the built source tree, when available.
pub const BUILD_REV: Option<&str> = option_env!("RAVEL_BUILD_REV_EFFECTIVE");

/// Source commit date in UTC `YYYY-MM-DD` format, when available (never 1970/1980).
pub const BUILD_DATE: Option<&str> = option_env!("RAVEL_BUILD_DATE_EFFECTIVE");

/// Source commit timestamp in Unix epoch seconds, when available.
pub const BUILD_TIMESTAMP: Option<&str> = option_env!("RAVEL_BUILD_TIMESTAMP_EFFECTIVE");

/// Version string printed by `--version` (e.g. `0.1.0 (85e5f7e, 2026-12-18)`).
pub const CLI_VERSION: &str = env!("RAVEL_CLI_VERSION");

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
    fn compiled_build_date_never_uses_synthetic_1970_or_1980_epoch() {
        assert!(CLI_VERSION.starts_with(env!("CARGO_PKG_VERSION")));
        if let Some(date) = BUILD_DATE {
            assert_eq!(date.len(), 10, "expected YYYY-MM-DD, got {date}");
            assert!(!date.starts_with("1980"), "unexpected 1980 date: {date}");
            assert!(!date.starts_with("1970"), "unexpected 1970 date: {date}");
        }
    }
}
