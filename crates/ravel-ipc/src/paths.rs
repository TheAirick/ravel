use std::env;
use std::ffi::OsStr;
use std::path::PathBuf;
use thiserror::Error;

/// Application directory name under XDG config and runtime directories.
pub const APP_DIR_NAME: &str = "ravel";
/// Local Unix domain socket filename.
pub const SOCKET_FILE_NAME: &str = "socket";
/// Primary user configuration filename.
pub const CONFIG_FILE_NAME: &str = "config.toml";

/// Errors raised when resolving XDG runtime or config paths.
#[derive(Debug, Clone, PartialEq, Eq, Error)]
pub enum PathError {
    #[error("XDG_RUNTIME_DIR is not set or empty; cannot resolve Ravel socket path")]
    MissingRuntimeDir,
    #[error("neither XDG_CONFIG_HOME nor HOME is set; cannot resolve Ravel config path")]
    MissingConfigDir,
}

/// Resolves the Ravel Unix socket path under `$XDG_RUNTIME_DIR/ravel/socket`.
pub fn resolve_socket_path() -> Result<PathBuf, PathError> {
    let runtime_dir = env::var_os("XDG_RUNTIME_DIR");
    resolve_socket_path_from(runtime_dir.as_deref())
}

/// Deterministic helper for resolving the Ravel socket path from an explicit value.
pub fn resolve_socket_path_from(xdg_runtime_dir: Option<&OsStr>) -> Result<PathBuf, PathError> {
    let base = non_empty_path(xdg_runtime_dir).ok_or(PathError::MissingRuntimeDir)?;
    Ok(base.join(APP_DIR_NAME).join(SOCKET_FILE_NAME))
}

/// Resolves the Ravel config file path (`$XDG_CONFIG_HOME/ravel/config.toml`
/// or `$HOME/.config/ravel/config.toml`).
pub fn resolve_config_path() -> Result<PathBuf, PathError> {
    let xdg_config_home = env::var_os("XDG_CONFIG_HOME");
    let home = env::var_os("HOME");
    resolve_config_path_from(xdg_config_home.as_deref(), home.as_deref())
}

/// Deterministic helper for resolving the Ravel config path from explicit env values.
pub fn resolve_config_path_from(
    xdg_config_home: Option<&OsStr>,
    home: Option<&OsStr>,
) -> Result<PathBuf, PathError> {
    if let Some(config_home) = non_empty_path(xdg_config_home) {
        return Ok(config_home.join(APP_DIR_NAME).join(CONFIG_FILE_NAME));
    }

    let home_dir = non_empty_path(home).ok_or(PathError::MissingConfigDir)?;
    Ok(home_dir
        .join(".config")
        .join(APP_DIR_NAME)
        .join(CONFIG_FILE_NAME))
}

fn non_empty_path(value: Option<&OsStr>) -> Option<PathBuf> {
    let raw = value?;
    if raw.is_empty() || raw.to_string_lossy().trim().is_empty() {
        return None;
    }
    Some(PathBuf::from(raw))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn resolves_socket_path_under_xdg_runtime_dir() {
        let path = resolve_socket_path_from(Some(OsStr::new("/run/user/1000")))
            .expect("should resolve socket path");
        assert_eq!(path, PathBuf::from("/run/user/1000/ravel/socket"));
    }

    #[test]
    fn errors_when_xdg_runtime_dir_is_missing_or_blank() {
        assert_eq!(
            resolve_socket_path_from(None),
            Err(PathError::MissingRuntimeDir)
        );
        assert_eq!(
            resolve_socket_path_from(Some(OsStr::new("   "))),
            Err(PathError::MissingRuntimeDir)
        );
    }

    #[test]
    fn resolves_config_path_prefers_xdg_config_home() {
        let path = resolve_config_path_from(
            Some(OsStr::new("/tmp/xdg-config")),
            Some(OsStr::new("/home/alice")),
        )
        .expect("should resolve config path");
        assert_eq!(path, PathBuf::from("/tmp/xdg-config/ravel/config.toml"));
    }

    #[test]
    fn resolves_config_path_falls_back_to_home_dot_config() {
        let path = resolve_config_path_from(None, Some(OsStr::new("/home/alice")))
            .expect("should fall back to HOME");
        assert_eq!(path, PathBuf::from("/home/alice/.config/ravel/config.toml"));
    }

    #[test]
    fn errors_when_both_xdg_config_and_home_missing() {
        assert_eq!(
            resolve_config_path_from(None, None),
            Err(PathError::MissingConfigDir)
        );
    }
}
