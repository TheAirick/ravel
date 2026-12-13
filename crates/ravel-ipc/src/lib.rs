//! Shared IPC protocol types, runtime/config path resolution, and
//! configuration schema for Ravel (`raveld` and `ravel-cli`).

pub mod config;
pub mod launchers;
pub mod paths;
pub mod protocol;

pub use config::{
    host_matches_automation_allowlist, normalize_automation_domain,
    normalize_fallback_domain_pattern, normalize_space_automation_key, slugify_space_name,
    validate_auth_http_url, AutomationConfig, AutomationTrust, ChromeConfig, ChromeMode,
    ConfigError, ConfigSource, EffectiveSpaceAutomation, EssentialGlowMode, FallbackConfig,
    LinkOpenPosition, LoadedConfig, PaletteConfig, PaletteProviderMode, RavelConfig,
    SidebarPosition, SpaceAutomationConfig, ThemeConfig, ThemeMode, WorkspacesConfig,
};
pub use launchers::{
    discover_launchers, discover_launchers_in_dirs, launcher_adapter_snippet,
    launcher_command_snippet, launcher_display_name, resolve_effective_palette_provider,
    supported_launcher_ids,
};
#[cfg(unix)]
pub use paths::verify_socket_file;
pub use paths::{
    ensure_socket_dir, resolve_config_path, resolve_config_path_from, resolve_palette_socket_path,
    resolve_palette_socket_path_from, resolve_socket_path, resolve_socket_path_from, PathError,
    APP_DIR_NAME, CONFIG_FILE_NAME, PALETTE_SOCKET_FILE_NAME, SOCKET_DIR_MODE, SOCKET_FILE_MODE,
    SOCKET_FILE_NAME,
};
pub use protocol::{
    read_bounded_line, validate_url, write_ndjson_frame, CloseTabRequest, Command,
    DetectedLauncher, ErrorCode, FrameError, OpenRequest, PaletteExecRequest, PaletteItem,
    PaletteItemKind, PaletteListRequest, ProtocolVersionError, ReadFormat, ReadRequest,
    RequestEnvelope, ResponseEnvelope, ResponsePayload, ResponseResult, SnapshotElement,
    SnapshotNode, SnapshotRequest, TabInfo, TabMode, UrlValidationError, MAX_FRAME_BYTES,
    PROTOCOL_VERSION,
};
