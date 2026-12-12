use clap::Parser;
use ravel_ipc::{
    resolve_config_path, resolve_socket_path, ConfigError, ConfigSource, LoadedConfig, PathError,
    RavelConfig,
};
use std::path::PathBuf;
use thiserror::Error;

/// Command-line interface for the Ravel core daemon (`raveld`).
#[derive(Debug, Clone, Parser, PartialEq, Eq)]
#[command(
    name = "raveld",
    version,
    about = "Ravel core browser daemon (state, lifecycle, and opt-in local IPC)"
)]
pub struct DaemonArgs {
    /// Override path to `config.toml` (defaults to ~/.config/ravel/config.toml).
    #[arg(long, value_name = "PATH")]
    pub config: Option<PathBuf>,

    /// Load and validate configuration, print a summary, and exit.
    #[arg(long, conflicts_with = "print_socket_path")]
    pub check_config: bool,

    /// Print the resolved local Unix socket path ($XDG_RUNTIME_DIR/ravel/socket) and exit.
    #[arg(long, conflicts_with = "check_config")]
    pub print_socket_path: bool,
}

/// Errors returned by `raveld` startup or one-shot inspection commands.
#[derive(Debug, Error)]
pub enum DaemonError {
    #[error(transparent)]
    Path(#[from] PathError),
    #[error(transparent)]
    Config(#[from] ConfigError),
}

/// Loads configuration from an explicit override or the default XDG config path.
pub fn load_config(override_path: Option<PathBuf>) -> Result<LoadedConfig, DaemonError> {
    let path = match override_path {
        Some(custom) => custom,
        None => resolve_config_path()?,
    };
    Ok(RavelConfig::load_from_path(&path)?)
}

/// Executes `raveld` according to parsed [`DaemonArgs`] and returns output text.
pub fn run(args: DaemonArgs) -> Result<String, DaemonError> {
    if args.print_socket_path {
        let socket_path = resolve_socket_path()?;
        return Ok(socket_path.display().to_string());
    }

    let loaded = load_config(args.config)?;

    if args.check_config {
        let socket_display = match resolve_socket_path() {
            Ok(path) => path.display().to_string(),
            Err(_) => "<unset: XDG_RUNTIME_DIR not set>".to_owned(),
        };
        return Ok(format_config_summary(&loaded, &socket_display));
    }

    let socket_note = if loaded.config.automation.enabled {
        let socket_path = resolve_socket_path()?;
        format!(
            "automation enabled (socket target: {}; listener wiring lands in Phase 0)",
            socket_path.display()
        )
    } else {
        "automation disabled (default kill switch; no Unix socket bound)".to_owned()
    };

    Ok(format!(
        "raveld {} ready — workspace='{}', chrome={:?}, {}",
        env!("CARGO_PKG_VERSION"),
        loaded.config.workspaces.default_workspace,
        loaded.config.chrome.mode,
        socket_note
    ))
}

fn format_config_summary(loaded: &LoadedConfig, socket_display: &str) -> String {
    let source = match loaded.source {
        ConfigSource::File => "file",
        ConfigSource::Defaults => "defaults (file not found)",
    };
    format!(
        "config: ok\nsource: {source}\npath: {}\nchrome.mode: {:?}\nworkspaces.default_workspace: {}\nautomation.enabled: {}\nautomation.default_trust: {:?}\nautomation.allow_agent_auth: {}\nsocket_path: {socket_display}",
        loaded.path.display(),
        loaded.config.chrome.mode,
        loaded.config.workspaces.default_workspace,
        loaded.config.automation.enabled,
        loaded.config.automation.default_trust,
        loaded.config.automation.allow_agent_auth,
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    #[test]
    fn parses_cli_flags() {
        let check = DaemonArgs::try_parse_from(["raveld", "--check-config"]).expect("parse check");
        assert!(check.check_config);
        assert!(!check.print_socket_path);

        let socket =
            DaemonArgs::try_parse_from(["raveld", "--print-socket-path"]).expect("parse socket");
        assert!(socket.print_socket_path);
        assert!(!socket.check_config);
    }

    #[test]
    fn check_config_uses_safe_defaults_for_missing_file() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing = dir.path().join("config.toml");

        let output = run(DaemonArgs {
            config: Some(missing),
            check_config: true,
            print_socket_path: false,
        })
        .expect("check-config should succeed on missing file");

        assert!(output.contains("config: ok"));
        assert!(output.contains("defaults (file not found)"));
        assert!(output.contains("automation.enabled: false"));
    }

    #[test]
    fn check_config_reads_custom_file() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(
            &path,
            r#"
            [workspaces]
            default_workspace = "Personal"

            [automation]
            enabled = true
            "#,
        )
        .expect("write config");

        let output = run(DaemonArgs {
            config: Some(path),
            check_config: true,
            print_socket_path: false,
        })
        .expect("check-config should parse custom file");

        assert!(output.contains("source: file"));
        assert!(output.contains("workspaces.default_workspace: Personal"));
        assert!(output.contains("automation.enabled: true"));
    }

    #[test]
    fn check_config_fails_on_invalid_toml() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(&path, "[automation\nenabled = true").expect("write invalid toml");

        let err = run(DaemonArgs {
            config: Some(path),
            check_config: true,
            print_socket_path: false,
        })
        .expect_err("invalid TOML must fail");

        assert!(matches!(err, DaemonError::Config(ConfigError::Parse(_))));
    }
}
