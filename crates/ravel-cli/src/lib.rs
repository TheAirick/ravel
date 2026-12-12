use clap::{Parser, Subcommand, ValueEnum};
use ravel_ipc::{
    resolve_config_path, resolve_socket_path, Command, ConfigError, OpenRequest, PathError,
    RavelConfig, ReadFormat, ReadRequest, RequestEnvelope, SnapshotRequest, PROTOCOL_VERSION,
};
use serde::Serialize;
use std::path::PathBuf;
use thiserror::Error;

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

    /// Emit machine-readable JSON output (or the prepared IPC request envelope).
    #[arg(long, global = true)]
    pub json: bool,

    #[command(subcommand)]
    pub command: CliCommand,
}

/// Supported `ravel` subcommands.
#[derive(Debug, Clone, Subcommand, PartialEq, Eq)]
pub enum CliCommand {
    /// Inspect local daemon configuration, automation kill switch, and socket status.
    Status,

    /// Open a URL in Ravel (stub wired to ravel-ipc OpenRequest).
    Open {
        /// Target URL to open (e.g. https://ravelbrowser.com).
        url: String,

        /// Target Workspace name.
        #[arg(long)]
        workspace: Option<String>,

        /// Force opening in a new tab.
        #[arg(long)]
        new_tab: bool,
    },

    /// Read structured page content from a tab (stub wired to ravel-ipc ReadRequest).
    Read {
        /// Optional tab ID (defaults to active tab).
        #[arg(long)]
        tab: Option<String>,

        /// Desired output format.
        #[arg(long, value_enum, default_value_t = CliReadFormat::Markdown)]
        format: CliReadFormat,
    },

    /// Capture an accessibility snapshot of a tab (stub wired to ravel-ipc SnapshotRequest).
    Snapshot {
        /// Optional tab ID (defaults to active tab).
        #[arg(long)]
        tab: Option<String>,

        /// Only include interactive elements in the snapshot.
        #[arg(long)]
        interactive_only: bool,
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
    pub cli_version: String,
    pub protocol_version: u32,
    pub automation_enabled: bool,
    pub default_workspace: String,
    pub socket_path: Option<String>,
    pub socket_present: bool,
}

/// Errors returned by `ravel` CLI execution.
#[derive(Debug, Error)]
pub enum CliError {
    #[error(transparent)]
    Path(#[from] PathError),
    #[error(transparent)]
    Config(#[from] ConfigError),
    #[error("invalid URL '{0}': expected a non-empty URL")]
    InvalidUrl(String),
    #[error("failed to serialize JSON output: {0}")]
    Json(#[from] serde_json::Error),
}

/// Builds a versioned [`RequestEnvelope`] for any [`CliCommand`].
pub fn build_request_envelope(command: &CliCommand) -> Result<RequestEnvelope, CliError> {
    let ipc_command = match command {
        CliCommand::Status => Command::Status,
        CliCommand::Open {
            url,
            workspace,
            new_tab,
        } => {
            let trimmed = url.trim();
            if trimmed.is_empty() {
                return Err(CliError::InvalidUrl(url.clone()));
            }
            Command::Open(OpenRequest {
                url: trimmed.to_owned(),
                workspace: workspace.clone(),
                new_tab: *new_tab,
            })
        }
        CliCommand::Read { tab, format } => Command::Read(ReadRequest {
            tab_id: tab.clone(),
            format: (*format).into(),
        }),
        CliCommand::Snapshot {
            tab,
            interactive_only,
        } => Command::Snapshot(SnapshotRequest {
            tab_id: tab.clone(),
            interactive_only: *interactive_only,
        }),
    };

    Ok(RequestEnvelope::new(1, ipc_command))
}

/// Executes a parsed [`CliArgs`] invocation and returns rendered output.
pub fn run(args: CliArgs) -> Result<String, CliError> {
    let config_path = match args.config {
        Some(custom) => custom,
        None => resolve_config_path()?,
    };
    let loaded = RavelConfig::load_from_path(&config_path)?;
    let socket_path = resolve_socket_path().ok();
    let socket_present = socket_path.as_deref().is_some_and(std::path::Path::exists);

    match &args.command {
        CliCommand::Status => {
            let report = StatusReport {
                cli_version: env!("CARGO_PKG_VERSION").to_owned(),
                protocol_version: PROTOCOL_VERSION,
                automation_enabled: loaded.config.automation.enabled,
                default_workspace: loaded.config.workspaces.default_workspace,
                socket_path: socket_path.map(|p| p.display().to_string()),
                socket_present,
            };

            if args.json {
                return Ok(serde_json::to_string_pretty(&report)?);
            }

            let socket_display = report
                .socket_path
                .as_deref()
                .unwrap_or("<unset: XDG_RUNTIME_DIR not set>");
            let daemon_state = if !report.automation_enabled {
                "automation disabled (default kill switch)"
            } else if report.socket_present {
                "socket present"
            } else {
                "socket not listening"
            };

            Ok(format!(
                "ravel {} (IPC v{})\nworkspace: {}\nautomation.enabled: {}\nsocket: {} ({})",
                report.cli_version,
                report.protocol_version,
                report.default_workspace,
                report.automation_enabled,
                socket_display,
                daemon_state
            ))
        }
        other => {
            let envelope = build_request_envelope(other)?;
            if args.json {
                return Ok(serde_json::to_string_pretty(&envelope)?);
            }

            let state_note = if !loaded.config.automation.enabled {
                "local automation is disabled (set automation.enabled = true in ~/.config/ravel/config.toml to opt in)"
            } else if !socket_present {
                "raveld socket is not listening yet (Phase 0 IPC transport stub)"
            } else {
                "socket transport dispatch arrives in RAV-2"
            };

            Ok(format!(
                "prepared IPC v{} request ({}): {}\nnote: {}",
                envelope.version,
                command_label(&envelope.command),
                serde_json::to_string(&envelope)?,
                state_note
            ))
        }
    }
}

fn command_label(command: &Command) -> &'static str {
    match command {
        Command::Ping => "ping",
        Command::Status => "status",
        Command::Open(_) => "open",
        Command::Read(_) => "read",
        Command::Snapshot(_) => "snapshot",
    }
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
            "--new-tab",
        ])
        .expect("parse open args");

        let env = build_request_envelope(&args.command).expect("build open envelope");
        assert_eq!(env.version, PROTOCOL_VERSION);
        assert_eq!(
            env.command,
            Command::Open(OpenRequest {
                url: "https://ravelbrowser.com".to_owned(),
                workspace: Some("Work".to_owned()),
                new_tab: true,
            })
        );
    }

    #[test]
    fn builds_read_and_snapshot_request_envelopes() {
        let read_args =
            CliArgs::try_parse_from(["ravel", "read", "--tab", "t1", "--format", "text"])
                .expect("parse read");
        let read_env = build_request_envelope(&read_args.command).expect("build read");
        assert_eq!(
            read_env.command,
            Command::Read(ReadRequest {
                tab_id: Some("t1".to_owned()),
                format: ReadFormat::Text,
            })
        );

        let snap_args =
            CliArgs::try_parse_from(["ravel", "snapshot", "--interactive-only"]).expect("parse");
        let snap_env = build_request_envelope(&snap_args.command).expect("build snapshot");
        assert_eq!(
            snap_env.command,
            Command::Snapshot(SnapshotRequest {
                tab_id: None,
                interactive_only: true,
            })
        );
    }

    #[test]
    fn status_command_reports_disabled_automation_by_default() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing_cfg = dir.path().join("config.toml");

        let out = run(CliArgs {
            config: Some(missing_cfg),
            json: false,
            command: CliCommand::Status,
        })
        .expect("status should succeed");

        assert!(out.contains("automation.enabled: false"));
        assert!(out.contains("automation disabled"));
    }

    #[test]
    fn open_command_emits_valid_ipc_json_envelope() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing_cfg = dir.path().join("config.toml");

        let out = run(CliArgs {
            config: Some(missing_cfg),
            json: true,
            command: CliCommand::Open {
                url: "https://ravelbrowser.com".to_owned(),
                workspace: None,
                new_tab: false,
            },
        })
        .expect("open --json should succeed");

        let parsed: RequestEnvelope =
            serde_json::from_str(&out).expect("must deserialize back to RequestEnvelope");
        assert_eq!(parsed.version, PROTOCOL_VERSION);
        assert!(matches!(parsed.command, Command::Open(_)));
    }
}
