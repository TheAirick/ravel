use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use thiserror::Error;

/// Top-level Ravel user configuration (`~/.config/ravel/config.toml`).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct RavelConfig {
    pub chrome: ChromeConfig,
    pub workspaces: WorkspacesConfig,
    pub automation: AutomationConfig,
}

impl RavelConfig {
    /// Parses and validates a [`RavelConfig`] from a TOML string.
    pub fn from_toml_str(input: &str) -> Result<Self, ConfigError> {
        let config: Self = toml::from_str(input)?;
        config.validate()?;
        Ok(config)
    }

    /// Loads a [`RavelConfig`] from `path`.
    ///
    /// If the file does not exist, safe defaults are returned (`automation.enabled = false`).
    pub fn load_from_path(path: &Path) -> Result<LoadedConfig, ConfigError> {
        match fs::read_to_string(path) {
            Ok(raw) => {
                let config = Self::from_toml_str(&raw)?;
                Ok(LoadedConfig {
                    config,
                    path: path.to_path_buf(),
                    source: ConfigSource::File,
                })
            }
            Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(LoadedConfig {
                config: Self::default(),
                path: path.to_path_buf(),
                source: ConfigSource::Defaults,
            }),
            Err(source) => Err(ConfigError::Io {
                path: path.to_path_buf(),
                source,
            }),
        }
    }

    /// Validates invariants across configuration fields.
    pub fn validate(&self) -> Result<(), ConfigError> {
        if self.workspaces.default_workspace.trim().is_empty() {
            return Err(ConfigError::Validation(
                "workspaces.default_workspace must not be empty".to_owned(),
            ));
        }
        Ok(())
    }

    /// Returns true only when both the global kill switch and agent auth opt-in are enabled.
    #[must_use]
    pub fn is_agent_auth_effective(&self) -> bool {
        self.automation.enabled && self.automation.allow_agent_auth
    }
}

/// Browser chrome layout configuration.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ChromeConfig {
    pub mode: ChromeMode,
    pub sidebar_position: SidebarPosition,
}

/// Supported chrome presentation modes.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum ChromeMode {
    #[default]
    Sidebar,
    Compact,
    TopBar,
    None,
}

/// Side of the window where the collapsible sidebar docks.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SidebarPosition {
    #[default]
    Left,
    Right,
}

/// Workspace defaults.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct WorkspacesConfig {
    pub default_workspace: String,
}

impl Default for WorkspacesConfig {
    fn default() -> Self {
        Self {
            default_workspace: "Default".to_owned(),
        }
    }
}

/// Local Unix socket and automation kill switch configuration.
///
/// Defaults strictly to `enabled = false` (no socket, no agent access, zero AI UI).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct AutomationConfig {
    pub enabled: bool,
    pub default_trust: AutomationTrust,
    pub allow_agent_auth: bool,
}

/// Per-workspace automation trust tier.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum AutomationTrust {
    #[default]
    Off,
    ReadOnly,
    FullControl,
}

/// Indicates whether configuration came from disk or built-in defaults.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConfigSource {
    File,
    Defaults,
}

/// Result of loading configuration from a path.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LoadedConfig {
    pub config: RavelConfig,
    pub path: PathBuf,
    pub source: ConfigSource,
}

/// Errors encountered while reading, parsing, or validating configuration.
#[derive(Debug, Error)]
pub enum ConfigError {
    #[error("failed to read config file {path}: {source}")]
    Io {
        path: PathBuf,
        #[source]
        source: io::Error,
    },
    #[error("failed to parse config TOML: {0}")]
    Parse(#[from] toml::de::Error),
    #[error("invalid configuration: {0}")]
    Validation(String),
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn defaults_disable_automation_and_agent_auth() {
        let cfg = RavelConfig::default();
        assert!(!cfg.automation.enabled);
        assert_eq!(cfg.automation.default_trust, AutomationTrust::Off);
        assert!(!cfg.automation.allow_agent_auth);
        assert!(!cfg.is_agent_auth_effective());
        assert_eq!(cfg.chrome.mode, ChromeMode::Sidebar);
        assert_eq!(cfg.workspaces.default_workspace, "Default");
    }

    #[test]
    fn kill_switch_overrides_allow_agent_auth() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = false
            allow_agent_auth = true
            "#,
        )
        .expect("parse valid config");
        assert!(!cfg.automation.enabled);
        assert!(!cfg.is_agent_auth_effective());
    }

    #[test]
    fn loads_defaults_when_file_is_missing() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing = dir.path().join("config.toml");
        let loaded = RavelConfig::load_from_path(&missing).expect("load missing config");
        assert_eq!(loaded.source, ConfigSource::Defaults);
        assert!(!loaded.config.automation.enabled);
    }

    #[test]
    fn parses_custom_config_file() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(
            &path,
            r#"
            [chrome]
            mode = "none"
            sidebar_position = "right"

            [workspaces]
            default_workspace = "Research"

            [automation]
            enabled = true
            default_trust = "read-only"
            allow_agent_auth = false
            "#,
        )
        .expect("write config");

        let loaded = RavelConfig::load_from_path(&path).expect("load config");
        assert_eq!(loaded.source, ConfigSource::File);
        assert_eq!(loaded.config.chrome.mode, ChromeMode::None);
        assert_eq!(
            loaded.config.chrome.sidebar_position,
            SidebarPosition::Right
        );
        assert_eq!(loaded.config.workspaces.default_workspace, "Research");
        assert!(loaded.config.automation.enabled);
        assert_eq!(
            loaded.config.automation.default_trust,
            AutomationTrust::ReadOnly
        );
    }

    #[test]
    fn rejects_empty_default_workspace() {
        let err = RavelConfig::from_toml_str(
            r#"
            [workspaces]
            default_workspace = "   "
            "#,
        )
        .expect_err("must reject blank workspace name");
        assert!(matches!(err, ConfigError::Validation(_)));
    }

    #[test]
    fn rejects_unknown_config_fields_and_typos() {
        let typo_automation = RavelConfig::from_toml_str(
            r#"
            [automation]
            enable = true
            "#,
        )
        .expect_err("must fail fast on typo 'enable' instead of 'enabled'");
        assert!(matches!(typo_automation, ConfigError::Parse(_)));
        assert!(typo_automation.to_string().contains("unknown field"));

        let unknown_section = RavelConfig::from_toml_str(
            r#"
            [automations]
            enabled = true
            "#,
        )
        .expect_err("must reject unknown top-level section");
        assert!(matches!(unknown_section, ConfigError::Parse(_)));

        let typo_chrome = RavelConfig::from_toml_str(
            r#"
            [chrome]
            sidebar = "left"
            "#,
        )
        .expect_err("must reject unknown chrome field");
        assert!(matches!(typo_chrome, ConfigError::Parse(_)));
    }
}
