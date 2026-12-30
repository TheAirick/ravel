//! Local drafts. Only --open hands a strictly bounded address to the browser.
use super::{handoff, CliError};
use clap::Args;
use serde_json::{json, Value};
use std::env;
use std::fmt::Write;
use std::fs::{self, OpenOptions};
use std::io::Read;
use std::os::unix::fs::OpenOptionsExt;
use std::path::PathBuf;

const NEW_ISSUE: &str = "https://github.com/TheAirick/ravel/issues/new";
const MAX_URL: usize = 6000;

#[derive(Debug, Clone, Args, PartialEq, Eq)]
pub struct Options {
    /// Short description of the problem. Leave out private details.
    #[arg(long)]
    title: Option<String>,
    /// What happened and what you expected.
    #[arg(long)]
    summary: Option<String>,
    /// How to make it happen again.
    #[arg(long)]
    steps: Option<String>,
    /// Add a short description of the newest local crash, without sites or log text.
    #[arg(long)]
    include_latest_crash: bool,
    /// Open the draft on GitHub in the running Ravel browser. You decide whether to post.
    #[arg(long)]
    open: bool,
}

fn encode(text: &str) -> String {
    let mut out = String::new();
    for b in text.bytes() {
        if b.is_ascii_alphanumeric() || b"-._~".contains(&b) {
            out.push(char::from(b));
        } else {
            write!(out, "%{b:02X}").unwrap();
        }
    }
    out
}

// User-written prose only. Never pass a diagnostic, page, or environment
// variable through here to make it shareable. Drop a whole header or assignment
// (including spaced values), and omit paths, URLs, account names and tokens.
fn scrub(raw: &str, accounts: &[String]) -> String {
    raw.lines()
        .map(|line| {
            let lower = line.to_lowercase();
            // Treat a name followed by a colon as a potential header. Its
            // value may include arbitrary whitespace and an unknown scheme.
            if line.contains('=')
                || line.split_whitespace().any(|word| word.ends_with(':'))
                || [
                    "authorization",
                    "bearer",
                    "oauth",
                    "api key",
                    "passphrase",
                    "cookie",
                    "password",
                    "secret",
                    "token",
                    "api-key",
                    "api_key",
                    "private key",
                    "username",
                    "x-auth",
                    "referer:",
                    "user-agent:",
                ]
                .iter()
                .any(|key| lower.contains(key))
            {
                return "[removed]".to_owned();
            }
            line.split_whitespace()
                .map(|word| {
                    let lower = word.to_lowercase();
                    let trimmed = word.trim_end_matches(['.', ',', '!', '?']);
                    if accounts
                        .iter()
                        .any(|name| !name.is_empty() && lower.contains(name))
                        || trimmed.contains(['/', '\\', '@', '?', '#', '%', '.', ':', '$', '_'])
                        || word.chars().any(char::is_control)
                        || lower.starts_with("sk-")
                        || word.as_bytes().windows(20).any(|w| {
                            w.starts_with(b"AKIA")
                                && w[4..]
                                    .iter()
                                    .all(|c| c.is_ascii_uppercase() || c.is_ascii_digit())
                        })
                        || (word.len() >= 24 && word.is_ascii())
                    {
                        "[removed]"
                    } else {
                        word
                    }
                })
                .collect::<Vec<_>>()
                .join(" ")
        })
        .collect::<Vec<_>>()
        .join("\n")
}

// Budget after percent encoding. Always stop at a character boundary.
fn bounded(text: &str, budget: usize) -> String {
    let mut used = 0;
    for (pos, c) in text.char_indices() {
        used += if c.is_ascii_alphanumeric() || "-._~".contains(c) {
            1
        } else {
            3 * c.len_utf8()
        };
        if used > budget {
            return format!("{}…", &text[..pos]);
        }
    }
    text.to_owned()
}

fn latest_crash() -> Option<String> {
    let dir = env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .or_else(|| {
            env::var_os("HOME")
                .map(PathBuf::from)
                .filter(|p| p.is_absolute())
                .map(|p| p.join(".local/share"))
        })?;
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(dir.join("ravel/crash-log.json"))
        .ok()?;
    if !file.metadata().ok()?.is_file() {
        return None;
    }
    let mut bytes = Vec::new();
    file.take(1024 * 1024 + 1).read_to_end(&mut bytes).ok()?;
    if bytes.len() > 1024 * 1024 {
        return None;
    }
    let data: Value = serde_json::from_slice(&bytes).ok()?;
    if data["version"] != 1 {
        return None;
    }
    let entry = data["crashes"].as_array()?.first()?;
    let reason = entry["reason"].as_str()?;
    // Same closed set of descriptions as CrashLogStore::reportSummary.
    if entry["sandboxed"] == true
        || entry["essential"] == true
        || entry["site"].as_str().unwrap_or_default().is_empty()
    {
        return Some("Page crashed".into());
    }
    let mut summary = vec![match reason {
        "ExceededMemoryLimit" => "Page ran out of memory",
        "RejectedIPC" => "Page connection ended",
        _ => "Page crashed",
    }];
    let mut size = 0;
    if let Some(lines) = entry["engine_output"].as_array() {
        for line in lines.iter().filter_map(Value::as_str) {
            size += line.encode_utf16().count();
            if size > 1024 {
                summary.push("Summary shortened. For more, use Copy in Settings > About > Crash log and remove private details before sharing.");
                break;
            }
            let description =
                if line.contains("VERIFICATION FAILED:") || line.contains("ASSERTION FAILED:") {
                    "An internal check failed."
                } else if line.contains("SIGSEGV") || line.contains("Segmentation fault") {
                    "The page tried to use unavailable memory."
                } else if line.contains("panicked at ") || line.contains("UNEXPECTED ERROR:") {
                    "The web engine stopped after an unexpected error."
                } else {
                    continue;
                };
            if !summary.contains(&description) {
                summary.push(description);
            }
        }
    }
    Some(summary.join("\n"))
}

fn system_details() -> String {
    let version = ravel_ipc::build_version();
    let core = version.split(['-', '+']).next().unwrap_or_default();
    let published = version.strip_suffix("+dev").unwrap_or(&version);
    let version = if published == core
        || published
            .strip_prefix(&format!("{core}-nightly."))
            .is_some_and(|n| n.parse::<u64>().is_ok())
    {
        &version
    } else {
        core
    };
    let rev = ravel_ipc::build_rev().filter(|rev| {
        let hash = rev.strip_suffix("-dirty").unwrap_or(rev);
        (7..=40).contains(&hash.len()) && hash.bytes().all(|b| b.is_ascii_hexdigit())
    });
    let build =
        ravel_ipc::format_cli_version(version, rev.as_deref(), ravel_ipc::build_date().as_deref());
    let os = fs::read_to_string("/etc/os-release").unwrap_or_default();
    let field = |key| {
        os.lines()
            .find_map(|line| line.strip_prefix(key))
            .map(|v| v.trim_matches('"'))
            .filter(|v| {
                v.len() <= 40
                    && v.bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
            })
            .unwrap_or("unknown")
    };
    let kernel = fs::read_to_string("/proc/sys/kernel/osrelease").unwrap_or_default();
    let kernel: String = kernel
        .chars()
        .take(32)
        .take_while(|c| c.is_ascii_digit() || *c == '.')
        .collect();
    let present = |key| env::var_os(key).is_some_and(|v| !v.is_empty());
    let display = if present("WAYLAND_DISPLAY") {
        "Wayland"
    } else if present("DISPLAY") {
        "X11"
    } else {
        "unknown"
    };
    let desktop = if present("HYPRLAND_INSTANCE_SIGNATURE") {
        "Hyprland"
    } else if present("SWAYSOCK") {
        "Sway"
    } else if present("NIRI_SOCKET") {
        "niri"
    } else {
        [
            "GNOME", "KDE", "Plasma", "Hyprland", "Sway", "niri", "Xfce", "Cinnamon", "MATE",
            "LXQt", "COSMIC", "Weston", "Unity", "Budgie", "labwc",
        ]
        .into_iter()
        .find(|name| {
            ["XDG_SESSION_DESKTOP", "XDG_CURRENT_DESKTOP"]
                .iter()
                .any(|key| {
                    env::var(key)
                        .unwrap_or_default()
                        .split(':')
                        .any(|v| v.eq_ignore_ascii_case(name))
                })
        })
        .unwrap_or("unknown")
    };
    let gpu = (0..16)
        .find_map(|i| {
            match fs::read_to_string(format!("/sys/class/drm/card{i}/device/vendor"))
                .ok()?
                .trim()
            {
                "0x1002" => Some("AMD"),
                "0x8086" => Some("Intel"),
                "0x10de" => Some("NVIDIA"),
                _ => None,
            }
        })
        .unwrap_or("unknown");
    format!(
        "- Ravel {build}\n- Linux: {} {} (kernel {kernel})\n- Compositor: {desktop} ({display})\n- Graphics: {gpu}",
        field("ID="), field("VERSION_ID=")
    )
}

pub(super) fn run(
    options: Options,
    socket: Option<PathBuf>,
    json: bool,
) -> Result<String, CliError> {
    let mut accounts: Vec<String> = ["USER", "LOGNAME", "HOSTNAME"]
        .iter()
        .filter_map(|key| env::var(key).ok())
        .map(|v| v.to_lowercase())
        .collect();
    for host in [
        env::var("HOSTNAME").ok(),
        fs::read_to_string("/proc/sys/kernel/hostname").ok(),
    ]
    .into_iter()
    .flatten()
    {
        let full = host.trim().to_lowercase();
        if let Some((short, _)) = full.split_once('.') {
            accounts.push(short.into());
        }
        accounts.push(full);
    }
    if let Some(home) = env::var_os("HOME").map(PathBuf::from) {
        if let Some(name) = home.file_name() {
            accounts.push(name.to_string_lossy().to_lowercase());
        }
    }
    // A pasted path may refer to another account. Hide its name everywhere
    // in the draft too, even when it appears in a different field.
    for text in [&options.title, &options.summary, &options.steps]
        .into_iter()
        .flatten()
    {
        for path in text.split("/home/").skip(1).take(32) {
            if let Some(name) = path
                .split(['/', ' ', '\n', '\t'])
                .next()
                .filter(|s| !s.is_empty())
            {
                accounts.push(name.to_lowercase());
            }
        }
    }
    let field = |value: Option<String>, default: &str, budget| {
        value
            .filter(|s| !s.trim().is_empty())
            .map(|s| bounded(&scrub(&s, &accounts), budget))
            .unwrap_or_else(|| default.to_owned())
    };
    let crash = options.include_latest_crash.then(latest_crash).flatten();
    let title = field(
        options.title,
        if crash.is_some() {
            "A page crashed"
        } else {
            "Problem with Ravel"
        },
        180,
    )
    .replace('\n', " ");
    let summary = field(
        options.summary,
        "Describe what went wrong and what you expected.",
        1800,
    );
    let steps = field(options.steps, "1. ", 1800);
    let mut body = format!("### What happened\n\n{summary}\n\n### Steps to reproduce\n\n{steps}\n\n### Ravel & system details\n\n{}", system_details());
    if let Some(summary) = crash {
        body.push_str("\n\n### Crash details\n\n");
        body.push_str(&summary);
    }
    let url = format!(
        "{NEW_ISSUE}?title={}&body={}",
        encode(&title),
        encode(&body)
    );
    if url.len() > MAX_URL {
        return Err(CliError::InvalidArgument(
            "The draft is too long to open on GitHub.".into(),
        ));
    }
    if options.open {
        let reply = handoff::request(&json!({"action":"report_problem","url":url}), socket, json)?;
        if !reply
            .and_then(|line| serde_json::from_str::<Value>(&line).ok())
            .is_some_and(|v| v["ok"] == true)
        {
            return Err(CliError::InvalidArgument(
                "Ravel could not open the draft. Try again without --open to print it.".into(),
            ));
        }
    }
    Ok(if json {
        json!({"ok":true,"title":title,"body":body,"url":url,"opened":options.open}).to_string()
    } else {
        format!("{title}\n\n{body}\n\nReview on GitHub before posting:\n{url}")
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{CliArgs, CliCommand};
    use clap::Parser;

    #[test]
    fn only_explicit_flags_read_crashes_or_open_the_browser() {
        for name in ["report-problem", "bug-report"] {
            let parsed = CliArgs::try_parse_from(["ravel", name, "--steps", "Reload"]).unwrap();
            let CliCommand::ReportProblem(options) = parsed.command else {
                panic!()
            };
            assert_eq!(options.steps.as_deref(), Some("Reload"));
            assert!(!options.include_latest_crash && !options.open);
        }
    }

    #[test]
    fn typed_text_omits_accounts_paths_addresses_and_credentials() {
        let text = scrub(
            "Reload /home/mira/Documents MIRA https://inside.test\n?code=123\n#access_token=abc\n\
            Authorization: Bearer def\nCookie: session=ghi\nmail@example.org github_pat_123\n\
            X-Custom-Header: value\nsk-testdata",
            &["mira".into()],
        );
        assert!(text.starts_with("Reload "));
        assert_eq!(text.replace("[removed]", "").trim(), "Reload");
    }

    #[test]
    fn encoding_preserves_unicode_and_cannot_add_parameters() {
        assert_eq!(encode("a+b &x=#😀"), "a%2Bb%20%26x%3D%23%F0%9F%98%80");
        assert_eq!(bounded("😀😀", 12), "😀…");
        assert_eq!(bounded("abc", 3), "abc");
    }
}
