//! Shared IPC protocol types, runtime/config path resolution, and
//! configuration schema for Ravel (`raveld` and `ravel-cli`).

pub mod config;
pub mod paths;
pub mod protocol;

pub use config::{
    normalize_fallback_domain_pattern, AutomationConfig, AutomationTrust, ChromeConfig, ChromeMode,
    ConfigError, ConfigSource, EssentialGlowMode, FallbackConfig, LinkOpenPosition, LoadedConfig,
    PaletteConfig, PaletteProviderMode, RavelConfig, SidebarPosition, ThemeConfig, ThemeMode,
    WorkspacesConfig,
};
#[cfg(unix)]
pub use paths::verify_socket_file;
pub use paths::{
    ensure_socket_dir, resolve_config_path, resolve_config_path_from, resolve_socket_path,
    resolve_socket_path_from, PathError, APP_DIR_NAME, CONFIG_FILE_NAME, SOCKET_DIR_MODE,
    SOCKET_FILE_MODE, SOCKET_FILE_NAME,
};
pub use protocol::{
    read_bounded_line, validate_url, write_ndjson_frame, CloseTabRequest, Command, ErrorCode,
    FrameError, OpenRequest, ProtocolVersionError, ReadFormat, ReadRequest, RequestEnvelope,
    ResponseEnvelope, ResponsePayload, ResponseResult, SnapshotElement, SnapshotNode,
    SnapshotRequest, TabInfo, TabMode, UrlValidationError, MAX_FRAME_BYTES, PROTOCOL_VERSION,
};
