use std::env;
use std::ffi::OsStr;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use thiserror::Error;

#[cfg(unix)]
use std::fs::DirBuilder;
#[cfg(unix)]
use std::os::unix::fs::{DirBuilderExt, FileTypeExt, MetadataExt, PermissionsExt};

/// Application directory name under XDG config and runtime directories.
pub const APP_DIR_NAME: &str = "ravel";
/// Local Unix domain socket filename.
pub const SOCKET_FILE_NAME: &str = "socket";
/// Local Unix domain socket filename for the sub-10ms OS Palette Provider.
pub const PALETTE_SOCKET_FILE_NAME: &str = "palette.sock";
/// Local Unix domain socket filename for live-shell opt-in signed-in automation reads.
pub const AUTOMATION_SOCKET_FILE_NAME: &str = "automation.sock";
/// Primary user configuration filename.
pub const CONFIG_FILE_NAME: &str = "config.toml";
/// Required permissions for the local Unix socket parent directory (`rwx------`).
pub const SOCKET_DIR_MODE: u32 = 0o700;
/// Required permissions for the local Unix socket file (`rw-------`).
pub const SOCKET_FILE_MODE: u32 = 0o600;

/// Errors raised when resolving or securing XDG runtime or config paths.
#[derive(Debug, Error)]
pub enum PathError {
    #[error("XDG_RUNTIME_DIR is not set or empty; cannot resolve Ravel socket path")]
    MissingRuntimeDir,
    #[error("XDG_RUNTIME_DIR must be an absolute path per the XDG Base Directory specification (got '{0}')")]
    RelativeRuntimeDir(PathBuf),
    #[error("neither XDG_CONFIG_HOME nor HOME is set; cannot resolve Ravel config path")]
    MissingConfigDir,
    #[error("socket path '{0}' must be an absolute path with a valid parent directory")]
    InvalidSocketPath(PathBuf),
    #[error("refusing to use insecure socket path '{path}': {reason}")]
    InsecureSocketPath { path: PathBuf, reason: String },
    #[error("filesystem error at '{path}': {source}")]
    Io {
        path: PathBuf,
        #[source]
        source: io::Error,
    },
}

/// Resolves the Ravel Unix socket path under `$XDG_RUNTIME_DIR/ravel/socket`.
pub fn resolve_socket_path() -> Result<PathBuf, PathError> {
    let runtime_dir = env::var_os("XDG_RUNTIME_DIR");
    resolve_socket_path_from(runtime_dir.as_deref())
}

/// Deterministic helper for resolving the Ravel socket path from an explicit value.
///
/// Rejects unset, blank, or non-absolute `XDG_RUNTIME_DIR` values per the
/// XDG Base Directory Specification.
pub fn resolve_socket_path_from(xdg_runtime_dir: Option<&OsStr>) -> Result<PathBuf, PathError> {
    let base = non_empty_path(xdg_runtime_dir).ok_or(PathError::MissingRuntimeDir)?;
    if !base.is_absolute() {
        return Err(PathError::RelativeRuntimeDir(base));
    }
    Ok(base.join(APP_DIR_NAME).join(SOCKET_FILE_NAME))
}

/// Resolves the Ravel Palette Provider Unix socket path (`$XDG_RUNTIME_DIR/ravel/palette.sock`,
/// respecting `RAVEL_PALETTE_SOCKET` override when set).
pub fn resolve_palette_socket_path() -> Result<PathBuf, PathError> {
    let palette_env = env::var_os("RAVEL_PALETTE_SOCKET");
    let runtime_dir = env::var_os("XDG_RUNTIME_DIR");
    resolve_palette_socket_path_from(palette_env.as_deref(), runtime_dir.as_deref())
}

/// Deterministic helper for resolving the Ravel Palette Provider socket path.
pub fn resolve_palette_socket_path_from(
    palette_socket_env: Option<&OsStr>,
    xdg_runtime_dir: Option<&OsStr>,
) -> Result<PathBuf, PathError> {
    if let Some(custom) = non_empty_path(palette_socket_env) {
        if !custom.is_absolute() {
            return Err(PathError::InvalidSocketPath(custom));
        }
        return Ok(custom);
    }
    let base = non_empty_path(xdg_runtime_dir).ok_or(PathError::MissingRuntimeDir)?;
    if !base.is_absolute() {
        return Err(PathError::RelativeRuntimeDir(base));
    }
    Ok(base.join(APP_DIR_NAME).join(PALETTE_SOCKET_FILE_NAME))
}

/// Resolves the Ravel live-shell Automation Unix socket path (`$XDG_RUNTIME_DIR/ravel/automation.sock`,
/// respecting `RAVEL_AUTOMATION_SOCKET` override when set).
pub fn resolve_automation_socket_path() -> Result<PathBuf, PathError> {
    let auto_env = env::var_os("RAVEL_AUTOMATION_SOCKET");
    let runtime_dir = env::var_os("XDG_RUNTIME_DIR");
    resolve_automation_socket_path_from(auto_env.as_deref(), runtime_dir.as_deref())
}

/// Deterministic helper for resolving the Ravel live-shell Automation socket path.
pub fn resolve_automation_socket_path_from(
    automation_socket_env: Option<&OsStr>,
    xdg_runtime_dir: Option<&OsStr>,
) -> Result<PathBuf, PathError> {
    if let Some(custom) = non_empty_path(automation_socket_env) {
        if !custom.is_absolute() {
            return Err(PathError::InvalidSocketPath(custom));
        }
        return Ok(custom);
    }
    let base = non_empty_path(xdg_runtime_dir).ok_or(PathError::MissingRuntimeDir)?;
    if !base.is_absolute() {
        return Err(PathError::RelativeRuntimeDir(base));
    }
    Ok(base.join(APP_DIR_NAME).join(AUTOMATION_SOCKET_FILE_NAME))
}

/// Resolves the Ravel config file path (`$XDG_CONFIG_HOME/ravel/config.toml`
/// or `$HOME/.config/ravel/config.toml`). A relative `XDG_CONFIG_HOME` is ignored, as the XDG
/// Base Directory rules say and as the browser does.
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
    if let Some(config_home) = non_empty_path(xdg_config_home).filter(|p| p.is_absolute()) {
        return Ok(config_home.join(APP_DIR_NAME).join(CONFIG_FILE_NAME));
    }

    let home_dir = non_empty_path(home).ok_or(PathError::MissingConfigDir)?;
    Ok(home_dir
        .join(".config")
        .join(APP_DIR_NAME)
        .join(CONFIG_FILE_NAME))
}

/// Ensures the parent directory of `socket_path` exists with strict `0700`
/// permissions and is a real directory owned by the current effective UID.
pub fn ensure_socket_dir(socket_path: &Path) -> Result<PathBuf, PathError> {
    if !socket_path.is_absolute() {
        return Err(PathError::InvalidSocketPath(socket_path.to_path_buf()));
    }

    let Some(parent) = socket_path.parent() else {
        return Err(PathError::InvalidSocketPath(socket_path.to_path_buf()));
    };
    if parent.as_os_str().is_empty() || parent == Path::new("/") {
        return Err(PathError::InvalidSocketPath(socket_path.to_path_buf()));
    }

    match fs::symlink_metadata(parent) {
        Ok(_) => {}
        Err(err) if err.kind() == io::ErrorKind::NotFound => {
            #[cfg(unix)]
            {
                DirBuilder::new()
                    .recursive(true)
                    .mode(SOCKET_DIR_MODE)
                    .create(parent)
                    .map_err(|source| PathError::Io {
                        path: parent.to_path_buf(),
                        source,
                    })?;
            }
            #[cfg(not(unix))]
            {
                fs::create_dir_all(parent).map_err(|source| PathError::Io {
                    path: parent.to_path_buf(),
                    source,
                })?;
            }
        }
        Err(source) => {
            return Err(PathError::Io {
                path: parent.to_path_buf(),
                source,
            });
        }
    }

    let meta = fs::symlink_metadata(parent).map_err(|source| PathError::Io {
        path: parent.to_path_buf(),
        source,
    })?;

    if meta.file_type().is_symlink() {
        return Err(PathError::InsecureSocketPath {
            path: parent.to_path_buf(),
            reason: "socket directory must not be a symlink".to_owned(),
        });
    }
    if !meta.file_type().is_dir() {
        return Err(PathError::InsecureSocketPath {
            path: parent.to_path_buf(),
            reason: "socket parent path exists but is not a directory".to_owned(),
        });
    }

    #[cfg(unix)]
    {
        let expected_uid = current_euid();
        if meta.uid() != expected_uid {
            return Err(PathError::InsecureSocketPath {
                path: parent.to_path_buf(),
                reason: format!(
                    "socket directory is owned by uid {}, expected {}",
                    meta.uid(),
                    expected_uid
                ),
            });
        }

        let mode = meta.mode() & 0o777;
        if mode != SOCKET_DIR_MODE {
            fs::set_permissions(parent, fs::Permissions::from_mode(SOCKET_DIR_MODE)).map_err(
                |source| PathError::Io {
                    path: parent.to_path_buf(),
                    source,
                },
            )?;
            let rechecked = fs::symlink_metadata(parent).map_err(|source| PathError::Io {
                path: parent.to_path_buf(),
                source,
            })?;
            if rechecked.file_type().is_symlink()
                || !rechecked.file_type().is_dir()
                || rechecked.uid() != expected_uid
                || (rechecked.mode() & 0o777) != SOCKET_DIR_MODE
            {
                return Err(PathError::InsecureSocketPath {
                    path: parent.to_path_buf(),
                    reason: format!(
                        "socket directory permissions could not be locked to {:04o}",
                        SOCKET_DIR_MODE
                    ),
                });
            }
        }
    }

    Ok(parent.to_path_buf())
}

/// Verifies that an existing Unix socket file at `socket_path` is a real socket
/// (not a symlink or regular file), owned by the current effective UID, with
/// mode `0600`.
#[cfg(unix)]
pub fn verify_socket_file(socket_path: &Path) -> Result<(), PathError> {
    let meta = fs::symlink_metadata(socket_path).map_err(|source| PathError::Io {
        path: socket_path.to_path_buf(),
        source,
    })?;
    if meta.file_type().is_symlink() || !meta.file_type().is_socket() {
        return Err(PathError::InsecureSocketPath {
            path: socket_path.to_path_buf(),
            reason: "path is not a Unix domain socket".to_owned(),
        });
    }
    let expected_uid = current_euid();
    if meta.uid() != expected_uid {
        return Err(PathError::InsecureSocketPath {
            path: socket_path.to_path_buf(),
            reason: format!(
                "socket is owned by uid {}, expected {}",
                meta.uid(),
                expected_uid
            ),
        });
    }
    let mode = meta.mode() & 0o777;
    if mode != SOCKET_FILE_MODE {
        return Err(PathError::InsecureSocketPath {
            path: socket_path.to_path_buf(),
            reason: format!(
                "socket permissions are {:04o}, expected {:04o}",
                mode, SOCKET_FILE_MODE
            ),
        });
    }
    Ok(())
}

#[cfg(unix)]
fn current_euid() -> u32 {
    // SAFETY: `geteuid` has no preconditions and cannot fail.
    unsafe { libc::geteuid() }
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
        assert!(matches!(
            resolve_socket_path_from(None),
            Err(PathError::MissingRuntimeDir)
        ));
        assert!(matches!(
            resolve_socket_path_from(Some(OsStr::new("   "))),
            Err(PathError::MissingRuntimeDir)
        ));
    }

    #[test]
    fn ignores_a_relative_xdg_config_home() {
        let home = Some(OsStr::new("/home/me"));
        let resolve = |config: &str| {
            resolve_config_path_from(Some(OsStr::new(config)), home).expect("should resolve")
        };
        for relative in ["some/folder", "./config", "../config", "~/.config"] {
            assert_eq!(
                resolve(relative),
                PathBuf::from("/home/me/.config/ravel/config.toml"),
                "{relative}"
            );
        }
        assert_eq!(resolve("/cfg"), PathBuf::from("/cfg/ravel/config.toml"));
    }

    #[test]
    fn rejects_non_absolute_xdg_runtime_dir() {
        for relative in ["relative/dir", "./run", "../run", "tmp"] {
            let err = resolve_socket_path_from(Some(OsStr::new(relative)))
                .expect_err("must reject relative XDG_RUNTIME_DIR");
            assert!(
                matches!(err, PathError::RelativeRuntimeDir(ref p) if p == Path::new(relative)),
                "unexpected error for '{relative}': {err:?}"
            );
        }
    }

    #[test]
    fn ensures_socket_dir_with_0700_permissions() {
        let tmp = tempfile::tempdir().expect("tempdir");
        let socket_path = tmp.path().join("ravel").join("socket");

        let dir = ensure_socket_dir(&socket_path).expect("ensure socket dir");
        assert_eq!(dir, tmp.path().join("ravel"));

        #[cfg(unix)]
        {
            let meta = fs::symlink_metadata(&dir).expect("stat dir");
            assert!(meta.file_type().is_dir());
            assert_eq!(meta.mode() & 0o777, 0o700);
        }
    }

    #[cfg(unix)]
    #[test]
    fn tightens_overly_permissive_socket_dir_to_0700() {
        let tmp = tempfile::tempdir().expect("tempdir");
        let dir = tmp.path().join("ravel");
        fs::create_dir(&dir).expect("create dir");
        fs::set_permissions(&dir, fs::Permissions::from_mode(0o755)).expect("chmod 0755");

        let socket_path = dir.join("socket");
        ensure_socket_dir(&socket_path).expect("should tighten to 0700");

        let meta = fs::symlink_metadata(&dir).expect("stat dir");
        assert_eq!(meta.mode() & 0o777, 0o700);
    }

    #[cfg(unix)]
    #[test]
    fn rejects_symlink_as_socket_dir() {
        let tmp = tempfile::tempdir().expect("tempdir");
        let real = tmp.path().join("real");
        fs::create_dir(&real).expect("create real dir");
        let link = tmp.path().join("ravel");
        std::os::unix::fs::symlink(&real, &link).expect("create symlink");

        let err = ensure_socket_dir(&link.join("socket")).expect_err("must reject symlink dir");
        assert!(matches!(err, PathError::InsecureSocketPath { .. }));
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
        assert!(matches!(
            resolve_config_path_from(None, None),
            Err(PathError::MissingConfigDir)
        ));
    }

    #[test]
    fn resolves_palette_socket_path_and_env_override() {
        let default_path =
            resolve_palette_socket_path_from(None, Some(OsStr::new("/run/user/1000")))
                .expect("resolve default palette socket");
        assert_eq!(
            default_path,
            PathBuf::from("/run/user/1000/ravel/palette.sock")
        );

        let custom = resolve_palette_socket_path_from(
            Some(OsStr::new("/tmp/custom-palette.sock")),
            Some(OsStr::new("/run/user/1000")),
        )
        .expect("resolve RAVEL_PALETTE_SOCKET override");
        assert_eq!(custom, PathBuf::from("/tmp/custom-palette.sock"));

        let rel_err = resolve_palette_socket_path_from(
            Some(OsStr::new("relative/palette.sock")),
            Some(OsStr::new("/run/user/1000")),
        )
        .expect_err("reject relative RAVEL_PALETTE_SOCKET");
        assert!(matches!(rel_err, PathError::InvalidSocketPath(_)));
    }

    #[test]
    fn resolves_automation_socket_path_and_env_override() {
        let default_path =
            resolve_automation_socket_path_from(None, Some(OsStr::new("/run/user/1000")))
                .expect("resolve default automation socket");
        assert_eq!(
            default_path,
            PathBuf::from("/run/user/1000/ravel/automation.sock")
        );

        let custom = resolve_automation_socket_path_from(
            Some(OsStr::new("/tmp/custom-automation.sock")),
            Some(OsStr::new("/run/user/1000")),
        )
        .expect("resolve RAVEL_AUTOMATION_SOCKET override");
        assert_eq!(custom, PathBuf::from("/tmp/custom-automation.sock"));

        let rel_err = resolve_automation_socket_path_from(
            Some(OsStr::new("relative/automation.sock")),
            Some(OsStr::new("/run/user/1000")),
        )
        .expect_err("reject relative RAVEL_AUTOMATION_SOCKET");
        assert!(matches!(rel_err, PathError::InvalidSocketPath(_)));
    }
}
