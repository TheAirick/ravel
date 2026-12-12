use clap::{Parser, Subcommand, ValueEnum};
use ravel_ipc::{
    read_bounded_line, resolve_config_path, resolve_socket_path, validate_url, write_ndjson_frame,
    CloseTabRequest, Command, ConfigError, ErrorCode, FrameError, OpenRequest, PathError,
    ProtocolVersionError, RavelConfig, ReadFormat, ReadRequest, RequestEnvelope, ResponseEnvelope,
    ResponsePayload, ResponseResult, SnapshotElement, SnapshotRequest, TabMode, UrlValidationError,
    MAX_FRAME_BYTES, PROTOCOL_VERSION,
};
use serde::Serialize;
use std::io::{self, BufReader, BufWriter, ErrorKind};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::time::Duration;
use thiserror::Error;

const CLIENT_IO_TIMEOUT: Duration = Duration::from_secs(35);

/// Command-line interface for the `ravel` client.
#[derive(Debug, Clone, Parser, PartialEq, Eq)]
#[command(
    name = "ravel",
    version,
    about = "CLI client for Ravel — Composed for Linux"
)]
pub struct CliArgs {
    /// Override path to `config.toml` (defaults to ~/.config/ravel/config.toml).
    #[arg(long, global = true, value_name = "PATH")]
    pub config: Option<PathBuf>,

    /// Override path to the local Unix socket (defaults to $XDG_RUNTIME_DIR/ravel/socket).
    #[arg(long, global = true, value_name = "PATH")]
    pub socket: Option<PathBuf>,

    /// Emit machine-readable JSON output.
    #[arg(long, global = true)]
    pub json: bool,

    #[command(subcommand)]
    pub command: CliCommand,
}

/// Supported `ravel` subcommands.
#[derive(Debug, Clone, Subcommand, PartialEq, Eq)]
pub enum CliCommand {
    /// Inspect local configuration, automation kill switch, and live `raveld` daemon status.
    Status,

    /// Open a URL in `raveld` (offscreen by default, or `--visible` for a live window).
    Open {
        /// Target URL to open (e.g. https://ravelbrowser.com or data:text/html,...).
        url: String,

        /// Open in a visible `ravel-shell` window.
        #[arg(long, conflicts_with = "offscreen")]
        visible: bool,

        /// Open in an offscreen headless tab (default).
        #[arg(long, conflicts_with = "visible")]
        offscreen: bool,

        /// Target Workspace name.
        #[arg(long)]
        workspace: Option<String>,
    },

    /// Read clean structured Markdown from a URL or open tab.
    Read {
        /// Direct URL to read (omit to read an open tab).
        #[arg(conflicts_with = "tab")]
        url: Option<String>,

        /// Open tab ID to read (defaults to most recently opened tab when URL is omitted).
        #[arg(long, value_name = "TAB_ID")]
        tab: Option<String>,

        /// Maximum number of characters to return.
        #[arg(long, value_name = "CHARS")]
        max_chars: Option<usize>,

        /// Desired output format.
        #[arg(long, value_enum, default_value_t = CliReadFormat::Markdown)]
        format: CliReadFormat,
    },

    /// Capture an interactive and landmark DOM snapshot (`@e1`, `@e2`, ...) of a URL or open tab.
    Snapshot {
        /// Direct URL to snapshot (omit to snapshot an open tab).
        #[arg(conflicts_with = "tab")]
        url: Option<String>,

        /// Open tab ID to snapshot (defaults to most recently opened tab when URL is omitted).
        #[arg(long, value_name = "TAB_ID")]
        tab: Option<String>,

        /// Maximum number of snapshot elements to return.
        #[arg(long, value_name = "COUNT")]
        max_elements: Option<usize>,

        /// Only include interactive elements in the snapshot.
        #[arg(long)]
        interactive_only: bool,
    },

    /// List currently tracked tabs in `raveld`.
    Tabs,

    /// Close a tracked tab by ID.
    Close {
        /// Tab ID to close (e.g. `tab_1`).
        tab_id: String,
    },
}

/// CLI flag mirror of [`ReadFormat`].
#[derive(Debug, Clone, Copy, PartialEq, Eq, ValueEnum)]
pub enum CliReadFormat {
    Markdown,
    Text,
}

impl From<CliReadFormat> for ReadFormat {
    fn from(value: CliReadFormat) -> Self {
        match value {
            CliReadFormat::Markdown => Self::Markdown,
            CliReadFormat::Text => Self::Text,
        }
    }
}

/// Structured status summary printed by `ravel status`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct StatusReport {
    pub ok: bool,
    pub cli_version: String,
    pub protocol_version: u32,
    pub config_path: String,
    pub automation_enabled: bool,
    pub default_workspace: String,
    pub socket_path: Option<String>,
    pub daemon_running: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub daemon_version: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub daemon_pid: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub active_tabs: Option<usize>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub shell_connected: Option<bool>,
}

/// Errors returned by `ravel` CLI execution.
#[derive(Debug, Error)]
pub enum CliError {
    #[error(transparent)]
    Path(#[from] PathError),
    #[error(transparent)]
    Config(#[from] ConfigError),
    #[error(transparent)]
    InvalidUrl(#[from] UrlValidationError),
    #[error(transparent)]
    ProtocolVersion(#[from] ProtocolVersionError),
    #[error(transparent)]
    Frame(#[from] FrameError),
    #[error(
        "local automation is disabled by default (automation.enabled = false in {config_path}).\nTo opt in, add:\n\n  [automation]\n  enabled = true\n\nto {config_path} and start `raveld` (or run `raveld --enable-automation` for a one-off session)."
    )]
    AutomationDisabled { config_path: PathBuf },
    #[error(
        "could not connect to raveld at '{socket_path}': daemon is not running.\nStart it with `raveld` (or `raveld --enable-automation` for a one-off session)."
    )]
    DaemonNotRunning { socket_path: PathBuf },
    #[error("failed to connect to raveld at '{socket_path}': {source}")]
    SocketConnect {
        socket_path: PathBuf,
        #[source]
        source: io::Error,
    },
    #[error("raveld returned error ({code:?}): {message}")]
    DaemonError { code: ErrorCode, message: String },
    #[error("raveld closed the connection without sending a response")]
    EmptyResponse,
    #[error("unexpected response payload from raveld")]
    UnexpectedPayload,
    #[error("failed to serialize JSON output: {0}")]
    Json(#[from] serde_json::Error),
}

/// Builds a versioned [`RequestEnvelope`] for any [`CliCommand`].
pub fn build_request_envelope(command: &CliCommand) -> Result<RequestEnvelope, CliError> {
    let ipc_command = match command {
        CliCommand::Status => Command::Status,
        CliCommand::Open {
            url,
            visible,
            offscreen: _,
            workspace,
        } => {
            let normalized = validate_url(url)?;
            let mode = if *visible {
                TabMode::Visible
            } else {
                TabMode::Offscreen
            };
            Command::Open(OpenRequest {
                url: normalized,
                mode,
                workspace: workspace.clone(),
            })
        }
        CliCommand::Read {
            url,
            tab,
            max_chars,
            format,
        } => {
            let normalized = match url {
                Some(raw) => Some(validate_url(raw)?),
                None => None,
            };
            Command::Read(ReadRequest {
                tab_id: tab.clone(),
                url: normalized,
                max_chars: *max_chars,
                format: (*format).into(),
            })
        }
        CliCommand::Snapshot {
            url,
            tab,
            max_elements,
            interactive_only,
        } => {
            let normalized = match url {
                Some(raw) => Some(validate_url(raw)?),
                None => None,
            };
            Command::Snapshot(SnapshotRequest {
                tab_id: tab.clone(),
                url: normalized,
                max_elements: *max_elements,
                interactive_only: *interactive_only,
            })
        }
        CliCommand::Tabs => Command::ListTabs,
        CliCommand::Close { tab_id } => Command::CloseTab(CloseTabRequest {
            tab_id: tab_id.clone(),
        }),
    };

    Ok(RequestEnvelope::new(1, ipc_command))
}

/// Executes a parsed [`CliArgs`] invocation and returns rendered stdout text.
pub fn run(args: CliArgs) -> Result<String, CliError> {
    let config_path = match args.config {
        Some(custom) => custom,
        None => resolve_config_path()?,
    };
    let loaded = RavelConfig::load_from_path(&config_path)?;
    let socket_path_result = match args.socket {
        Some(custom) => Ok(custom),
        None => resolve_socket_path(),
    };

    if matches!(args.command, CliCommand::Status) {
        return run_status(
            &loaded.config,
            &loaded.path,
            socket_path_result.ok().as_deref(),
            args.json,
        );
    }

    let envelope = build_request_envelope(&args.command)?;
    let socket_path = match socket_path_result {
        Ok(path) => path,
        Err(err) => {
            if !loaded.config.automation.enabled {
                return Err(CliError::AutomationDisabled {
                    config_path: loaded.path,
                });
            }
            return Err(CliError::Path(err));
        }
    };

    let response = send_request(
        &socket_path,
        &envelope,
        loaded.config.automation.enabled,
        &loaded.path,
    )?;

    let payload = unwrap_response(response)?;
    if args.json {
        return Ok(serde_json::to_string_pretty(&payload)?);
    }

    format_payload(&payload)
}

fn run_status(
    config: &RavelConfig,
    config_path: &Path,
    socket_path: Option<&Path>,
    json: bool,
) -> Result<String, CliError> {
    let live_status = socket_path.and_then(|path| {
        let req = RequestEnvelope::new(1, Command::Status);
        let resp = send_request_raw(path, &req).ok()?;
        match unwrap_response(resp).ok()? {
            ResponsePayload::Status {
                version,
                daemon_pid,
                active_tabs,
                shell_connected,
                ..
            } => Some((version, daemon_pid, active_tabs, shell_connected)),
            _ => None,
        }
    });

    let report = match live_status {
        Some((version, daemon_pid, active_tabs, shell_connected)) => StatusReport {
            ok: true,
            cli_version: env!("CARGO_PKG_VERSION").to_owned(),
            protocol_version: PROTOCOL_VERSION,
            config_path: config_path.display().to_string(),
            automation_enabled: true,
            default_workspace: config.workspaces.default_workspace.clone(),
            socket_path: socket_path.map(|p| p.display().to_string()),
            daemon_running: true,
            daemon_version: Some(version),
            daemon_pid: Some(daemon_pid),
            active_tabs: Some(active_tabs),
            shell_connected: Some(shell_connected),
        },
        None => StatusReport {
            ok: false,
            cli_version: env!("CARGO_PKG_VERSION").to_owned(),
            protocol_version: PROTOCOL_VERSION,
            config_path: config_path.display().to_string(),
            automation_enabled: config.automation.enabled,
            default_workspace: config.workspaces.default_workspace.clone(),
            socket_path: socket_path.map(|p| p.display().to_string()),
            daemon_running: false,
            daemon_version: None,
            daemon_pid: None,
            active_tabs: None,
            shell_connected: None,
        },
    };

    if json {
        return Ok(serde_json::to_string_pretty(&report)?);
    }

    let socket_display = report
        .socket_path
        .as_deref()
        .unwrap_or("<unset: XDG_RUNTIME_DIR not set or invalid>");

    if report.daemon_running {
        Ok(format!(
            "ravel {} (IPC v{})\ndaemon: running (raveld {}, pid={})\nworkspace: {}\nautomation.enabled: true\nactive_tabs: {}\nshell_connected: {}\nsocket: {}",
            report.cli_version,
            report.protocol_version,
            sanitize_terminal_single_line(report.daemon_version.as_deref().unwrap_or("unknown")),
            report.daemon_pid.unwrap_or(0),
            sanitize_terminal_single_line(&report.default_workspace),
            report.active_tabs.unwrap_or(0),
            report.shell_connected.unwrap_or(false),
            sanitize_terminal_single_line(socket_display),
        ))
    } else if !report.automation_enabled {
        Ok(format!(
            "ravel {} (IPC v{})\ndaemon: not running\nworkspace: {}\nautomation.enabled: false (off by default)\nsocket: {}\nhint: enable `[automation] enabled = true` in {} and start `raveld` (or run `raveld --enable-automation`).",
            report.cli_version,
            report.protocol_version,
            sanitize_terminal_single_line(&report.default_workspace),
            sanitize_terminal_single_line(socket_display),
            sanitize_terminal_single_line(&report.config_path),
        ))
    } else {
        Ok(format!(
            "ravel {} (IPC v{})\ndaemon: not running\nworkspace: {}\nautomation.enabled: true\nsocket: {}\nhint: start the daemon with `raveld`.",
            report.cli_version,
            report.protocol_version,
            sanitize_terminal_single_line(&report.default_workspace),
            sanitize_terminal_single_line(socket_display),
        ))
    }
}

fn send_request(
    socket_path: &Path,
    envelope: &RequestEnvelope,
    config_automation_enabled: bool,
    config_path: &Path,
) -> Result<ResponseEnvelope, CliError> {
    match send_request_raw(socket_path, envelope) {
        Ok(resp) => Ok(resp),
        Err(CliError::SocketConnect { source, .. })
            if matches!(
                source.kind(),
                ErrorKind::NotFound | ErrorKind::ConnectionRefused
            ) =>
        {
            if !config_automation_enabled {
                Err(CliError::AutomationDisabled {
                    config_path: config_path.to_path_buf(),
                })
            } else {
                Err(CliError::DaemonNotRunning {
                    socket_path: socket_path.to_path_buf(),
                })
            }
        }
        Err(other) => Err(other),
    }
}

fn send_request_raw(
    socket_path: &Path,
    envelope: &RequestEnvelope,
) -> Result<ResponseEnvelope, CliError> {
    let stream = UnixStream::connect(socket_path).map_err(|source| CliError::SocketConnect {
        socket_path: socket_path.to_path_buf(),
        source,
    })?;
    let _ = stream.set_read_timeout(Some(CLIENT_IO_TIMEOUT));
    let _ = stream.set_write_timeout(Some(CLIENT_IO_TIMEOUT));

    let write_stream = stream
        .try_clone()
        .map_err(|source| CliError::SocketConnect {
            socket_path: socket_path.to_path_buf(),
            source,
        })?;
    let mut writer = BufWriter::new(write_stream);
    let mut reader = BufReader::new(stream);

    write_ndjson_frame(&mut writer, envelope, MAX_FRAME_BYTES)?;

    let line = read_bounded_line(&mut reader, MAX_FRAME_BYTES)?.ok_or(CliError::EmptyResponse)?;
    let response: ResponseEnvelope = serde_json::from_str(&line)?;
    response.validate_version()?;
    Ok(response)
}

fn unwrap_response(response: ResponseEnvelope) -> Result<ResponsePayload, CliError> {
    match response.result {
        ResponseResult::Ok { payload } => Ok(payload),
        ResponseResult::Error { code, message } => Err(CliError::DaemonError { code, message }),
    }
}

fn format_payload(payload: &ResponsePayload) -> Result<String, CliError> {
    match payload {
        ResponsePayload::Opened {
            tab_id,
            url,
            title,
            mode,
            workspace,
        } => {
            let safe_tab = sanitize_terminal_single_line(tab_id);
            let safe_workspace = sanitize_terminal_single_line(workspace);
            let safe_url = sanitize_terminal_single_line(url);
            let safe_title = sanitize_terminal_single_line(title);
            if safe_title.is_empty() {
                Ok(format!(
                    "{safe_tab} [{}] ({safe_workspace}) {safe_url}",
                    mode.as_str()
                ))
            } else {
                Ok(format!(
                    "{safe_tab} [{}] ({safe_workspace}) {safe_title} — {safe_url}",
                    mode.as_str()
                ))
            }
        }
        ResponsePayload::Read { markdown, .. } => Ok(sanitize_terminal_multiline(markdown)),
        ResponsePayload::Snapshot { elements, .. } => Ok(format_snapshot_elements(elements)),
        ResponsePayload::Tabs { tabs } => {
            if tabs.is_empty() {
                return Ok("(no open tabs)".to_owned());
            }
            let lines: Vec<String> = tabs
                .iter()
                .map(|tab| {
                    let safe_tab = sanitize_terminal_single_line(&tab.tab_id);
                    let safe_workspace = sanitize_terminal_single_line(&tab.workspace);
                    let safe_url = sanitize_terminal_single_line(&tab.url);
                    let safe_title = sanitize_terminal_single_line(&tab.title);
                    if safe_title.is_empty() {
                        format!(
                            "{safe_tab}  [{}]  ({safe_workspace})  {safe_url}",
                            tab.mode.as_str(),
                        )
                    } else {
                        format!(
                            "{safe_tab}  [{}]  ({safe_workspace})  {safe_title} — {safe_url}",
                            tab.mode.as_str(),
                        )
                    }
                })
                .collect();
            Ok(lines.join("\n"))
        }
        ResponsePayload::Closed { tab_id } => {
            Ok(format!("closed {}", sanitize_terminal_single_line(tab_id)))
        }
        _ => Err(CliError::UnexpectedPayload),
    }
}

/// Sanitizes untrusted page text for safe multiline terminal output by stripping
/// ANSI/OSC/CSI escape sequences and all C0 (except `\n` and `\t`), DEL (`0x7F`),
/// and C1 (`0x80..=0x9F`) control characters.
#[must_use]
pub fn sanitize_terminal_multiline(input: &str) -> String {
    sanitize_terminal_text(input, true)
}

/// Sanitizes untrusted page text for safe single-line terminal fields (`title`,
/// `name`, `href`, `value`, `url`), stripping escape sequences and all C0/DEL/C1
/// control characters while folding `\n`, `\r`, and `\t` to spaces.
#[must_use]
pub fn sanitize_terminal_single_line(input: &str) -> String {
    sanitize_terminal_text(input, false)
}

fn sanitize_terminal_text(input: &str, keep_newlines_and_tabs: bool) -> String {
    let mut out = String::with_capacity(input.len());
    let mut chars = input.chars().peekable();

    while let Some(c) = chars.next() {
        match c {
            // 7-bit ESC introducer: strip CSI, OSC, DCS/PM/APC/SOS, or 2-byte ESC sequence.
            '\u{001B}' => match chars.peek().copied() {
                Some('[') => {
                    chars.next();
                    consume_csi_sequence(&mut chars);
                }
                Some(']') | Some('P') | Some('X') | Some('^') | Some('_') => {
                    chars.next();
                    consume_string_escape_sequence(&mut chars);
                }
                Some(next) if (' '..='~').contains(&next) => {
                    chars.next();
                }
                _ => {}
            },
            // 8-bit C1 CSI (`0x9B`)
            '\u{009B}' => {
                consume_csi_sequence(&mut chars);
            }
            // 8-bit C1 DCS (`0x90`), SOS (`0x98`), OSC (`0x9D`), PM (`0x9E`), APC (`0x9F`)
            '\u{0090}' | '\u{0098}' | '\u{009D}' | '\u{009E}' | '\u{009F}' => {
                consume_string_escape_sequence(&mut chars);
            }
            '\n' | '\t' => {
                if keep_newlines_and_tabs {
                    out.push(c);
                } else {
                    out.push(' ');
                }
            }
            '\r' => {
                if !keep_newlines_and_tabs {
                    out.push(' ');
                }
            }
            // Strip all remaining C0, DEL, and C1 control characters.
            '\u{0000}'..='\u{001F}' | '\u{007F}'..='\u{009F}' => {}
            normal => out.push(normal),
        }
    }

    out
}

fn consume_csi_sequence(chars: &mut std::iter::Peekable<std::str::Chars<'_>>) {
    for ch in chars.by_ref() {
        let cp = ch as u32;
        if (0x40..=0x7E).contains(&cp) {
            break;
        }
    }
}

fn consume_string_escape_sequence(chars: &mut std::iter::Peekable<std::str::Chars<'_>>) {
    while let Some(ch) = chars.next() {
        match ch {
            '\u{0007}' | '\u{009C}' => break,
            '\u{001B}' if chars.peek() == Some(&'\\') => {
                chars.next();
                break;
            }
            _ => {}
        }
    }
}

/// Formats snapshot elements into crisp `@e1 [role] "name" (href)` lines,
/// sanitizing untrusted page fields against terminal escape injection.
#[must_use]
pub fn format_snapshot_elements(elements: &[SnapshotElement]) -> String {
    if elements.is_empty() {
        return "(no snapshot elements)".to_owned();
    }
    elements
        .iter()
        .map(|el| {
            let safe_ref = sanitize_terminal_single_line(&el.ref_id);
            let safe_role = sanitize_terminal_single_line(&el.role);
            let safe_name = sanitize_terminal_single_line(&el.name);
            let mut line = format!("{safe_ref} [{safe_role}] \"{safe_name}\"");
            if let Some(ref href) = el.href {
                let safe_href = sanitize_terminal_single_line(href);
                line.push_str(&format!(" ({safe_href})"));
            }
            if let Some(ref value) = el.value {
                let safe_value = sanitize_terminal_single_line(value);
                line.push_str(&format!(" value=\"{safe_value}\""));
            }
            line
        })
        .collect::<Vec<_>>()
        .join("\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn builds_open_request_envelope() {
        let args = CliArgs::try_parse_from([
            "ravel",
            "open",
            "https://ravelbrowser.com",
            "--workspace",
            "Work",
            "--visible",
        ])
        .expect("parse open args");

        let env = build_request_envelope(&args.command).expect("build open envelope");
        assert_eq!(env.version, PROTOCOL_VERSION);
        assert_eq!(
            env.command,
            Command::Open(OpenRequest {
                url: "https://ravelbrowser.com".to_owned(),
                mode: TabMode::Visible,
                workspace: Some("Work".to_owned()),
            })
        );
    }

    #[test]
    fn builds_read_and_snapshot_request_envelopes() {
        let read_args = CliArgs::try_parse_from([
            "ravel",
            "read",
            "--tab",
            "tab_1",
            "--max-chars",
            "500",
            "--format",
            "text",
        ])
        .expect("parse read");
        let read_env = build_request_envelope(&read_args.command).expect("build read");
        assert_eq!(
            read_env.command,
            Command::Read(ReadRequest {
                tab_id: Some("tab_1".to_owned()),
                url: None,
                max_chars: Some(500),
                format: ReadFormat::Text,
            })
        );

        let snap_args = CliArgs::try_parse_from([
            "ravel",
            "snapshot",
            "https://example.com",
            "--max-elements",
            "20",
            "--interactive-only",
        ])
        .expect("parse snapshot");
        let snap_env = build_request_envelope(&snap_args.command).expect("build snapshot");
        assert_eq!(
            snap_env.command,
            Command::Snapshot(SnapshotRequest {
                tab_id: None,
                url: Some("https://example.com".to_owned()),
                max_elements: Some(20),
                interactive_only: true,
            })
        );
    }

    #[test]
    fn status_command_reports_disabled_automation_by_default() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing_cfg = dir.path().join("config.toml");
        let missing_sock = dir.path().join("ravel").join("socket");

        let out = run(CliArgs {
            config: Some(missing_cfg),
            socket: Some(missing_sock),
            json: false,
            command: CliCommand::Status,
        })
        .expect("status should succeed");

        assert!(out.contains("automation.enabled: false"));
        assert!(out.contains("off by default"));
    }

    #[test]
    fn open_command_explains_automation_kill_switch_when_disabled() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing_cfg = dir.path().join("config.toml");
        let missing_sock = dir.path().join("ravel").join("socket");

        let err = run(CliArgs {
            config: Some(missing_cfg),
            socket: Some(missing_sock),
            json: false,
            command: CliCommand::Open {
                url: "https://ravelbrowser.com".to_owned(),
                visible: false,
                offscreen: true,
                workspace: None,
            },
        })
        .expect_err("open must fail cleanly when automation disabled and daemon stopped");

        assert!(matches!(err, CliError::AutomationDisabled { .. }));
        assert!(err.to_string().contains("automation.enabled = false"));
    }

    #[test]
    fn formats_snapshot_elements_readably() {
        let formatted = format_snapshot_elements(&[
            SnapshotElement {
                ref_id: "@e1".to_owned(),
                role: "button".to_owned(),
                tag: "button".to_owned(),
                name: "Launch".to_owned(),
                href: None,
                value: None,
                interactive: true,
            },
            SnapshotElement {
                ref_id: "@e2".to_owned(),
                role: "link".to_owned(),
                tag: "a".to_owned(),
                name: "Docs".to_owned(),
                href: Some("https://example.com/".to_owned()),
                value: None,
                interactive: true,
            },
        ]);
        assert_eq!(
            formatted,
            "@e1 [button] \"Launch\"\n@e2 [link] \"Docs\" (https://example.com/)"
        );
    }

    #[test]
    fn sanitizes_ansi_csi_and_osc52_from_plain_read_and_snapshot_output() {
        let hostile_markdown = concat!(
            "# \x1b[31mDanger\x1b[0m\n\n",
            "Copy \x1b]52;c;SGVsbG8=\x07this\x1b]52;c;V29ybGQ=\x1b\\ safely.\n",
            "\tIndented \u{009B}32mC1\u{009B}0m \x00\x07\x7fline"
        );
        let read_out = format_payload(&ResponsePayload::Read {
            tab_id: Some("tab_1".to_owned()),
            url: "https://example.com/".to_owned(),
            title: "Doc".to_owned(),
            markdown: hostile_markdown.to_owned(),
            truncated: false,
        })
        .expect("format read");

        assert_eq!(
            read_out,
            "# Danger\n\nCopy this safely.\n\tIndented C1 line"
        );
        assert!(!read_out.as_bytes().contains(&0x1b));
        assert!(!read_out.as_bytes().contains(&0x07));
        assert!(!read_out.chars().any(|c| {
            (c <= '\u{001F}' && c != '\n' && c != '\t')
                || c == '\u{007F}'
                || ('\u{0080}'..='\u{009F}').contains(&c)
        }));

        let snap_out = format_payload(&ResponsePayload::Snapshot {
            tab_id: Some("tab_1".to_owned()),
            url: "https://example.com/".to_owned(),
            title: "Snap\x1b]52;c;eA==\x07".to_owned(),
            elements: vec![
                SnapshotElement {
                    ref_id: "@e1".to_owned(),
                    role: "button".to_owned(),
                    tag: "button".to_owned(),
                    name: "\x1b[31mClick\x1b[0m\nNow".to_owned(),
                    href: None,
                    value: Some("\x1b]52;c;SGk=\x07val\u{009D}osc\u{009C}ue".to_owned()),
                    interactive: true,
                },
                SnapshotElement {
                    ref_id: "@e2".to_owned(),
                    role: "link".to_owned(),
                    tag: "a".to_owned(),
                    name: "Docs\x07".to_owned(),
                    href: Some("https://example.com/\x1b[1mpath\x1b[0m".to_owned()),
                    value: None,
                    interactive: true,
                },
            ],
            truncated: false,
        })
        .expect("format snapshot");

        assert_eq!(
            snap_out,
            "@e1 [button] \"Click Now\" value=\"value\"\n@e2 [link] \"Docs\" (https://example.com/path)"
        );
        assert!(!snap_out.as_bytes().contains(&0x1b));
        assert!(!snap_out.as_bytes().contains(&0x07));
        assert!(!snap_out.chars().any(|c| {
            (c <= '\u{001F}' && c != '\n')
                || c == '\u{007F}'
                || ('\u{0080}'..='\u{009F}').contains(&c)
        }));

        let opened_out = format_payload(&ResponsePayload::Opened {
            tab_id: "tab_1".to_owned(),
            url: "https://example.com/\x1b]52;c;YWI=\x07".to_owned(),
            title: "\x1b[31mEvil\x1b[0m\r\nTitle".to_owned(),
            mode: TabMode::Offscreen,
            workspace: "Default".to_owned(),
        })
        .expect("format opened");
        assert_eq!(
            opened_out,
            "tab_1 [offscreen] (Default) Evil  Title — https://example.com/"
        );
        assert!(!opened_out
            .chars()
            .any(|c| c <= '\u{001F}' || ('\u{007F}'..='\u{009F}').contains(&c)));
    }
}
