//! Shared IPC protocol types, runtime/config path resolution, and
//! configuration schema for Ravel (`raveld` and `ravel-cli`).

pub mod auth_read;
pub mod build_info;
pub mod config;
pub mod launchers;
pub mod lightweight;
pub mod paths;
pub mod protocol;
pub mod public_web;
pub mod research;
pub mod rules;
pub mod terminal;

pub use build_info::{
    build_date, build_rev, build_timestamp, build_version, cli_version, format_cli_version,
    format_status_header,
};

pub use config::{
    format_config_warnings, host_matches_automation_allowlist, normalize_automation_domain,
    normalize_automation_upload_folder, normalize_boost_domain, normalize_fallback_domain_pattern,
    normalize_space_automation_key, normalize_vim_hint_chars, slugify_space_name,
    validate_auth_http_url, AppIconVariant, AppearanceConfig, AutomationConfig, AutomationLogins,
    AutomationTrust, AutomationWeb, BoostsConfig, ChromeConfig, ChromeMode, ConfigError,
    ConfigSource, EffectiveSpaceAutomation, EssentialGlowMode, FallbackConfig, LinkOpenPosition,
    LoadedConfig, PaletteConfig, PaletteProviderMode, RavelConfig, ReaderConfig, ReaderFont,
    ReaderTheme, RulesConfig, SidebarPosition, SpaceAutomationConfig, ThemeConfig, ThemeMode,
    VimConfig, WorkspacesConfig, DEFAULT_AUTOMATION_UPLOAD_FOLDERS, DEFAULT_VIM_HINT_CHARS,
};
pub use launchers::{
    discover_launchers, discover_launchers_in_dirs, launcher_adapter_snippet,
    launcher_command_snippet, launcher_display_name, resolve_effective_palette_provider,
    supported_launcher_ids,
};
#[cfg(unix)]
pub use paths::verify_socket_file;
pub use paths::{
    ensure_socket_dir, resolve_automation_socket_path, resolve_automation_socket_path_from,
    resolve_config_path, resolve_config_path_from, resolve_palette_socket_path,
    resolve_palette_socket_path_from, resolve_socket_path, resolve_socket_path_from, PathError,
    APP_DIR_NAME, AUTOMATION_SOCKET_FILE_NAME, CONFIG_FILE_NAME, PALETTE_SOCKET_FILE_NAME,
    SOCKET_DIR_MODE, SOCKET_FILE_MODE, SOCKET_FILE_NAME,
};
pub use protocol::{
    is_allowed_automation_key, is_mutating_automation_action, read_bounded_line, utc_now_iso8601,
    valid_folder_id, valid_folder_name, validate_url, validate_visible_url, write_ndjson_frame,
    AgentResponse, AuthReadResponse, ClickRequest, CloseTabRequest, Command, ConsoleRequest,
    CrashesRequest, CreateFolderRequest, DetectedLauncher, ErrorCode, FillRequest,
    FinishTaskRequest, FrameError, KeyRequest, LeaveForUserRequest, LiveTabsRequest,
    NavigateRequest, OpenFolderTabRequest, OpenRequest, OpenTabRequest, OpenVisibleRequest,
    OpenVisibleResponse, PaletteExecRequest, PaletteItem, PaletteItemKind, PaletteListRequest,
    ProtocolVersionError, ReadFormat, ReadRequest, RequestEnvelope, ResponseEnvelope,
    ResponsePayload, ResponseResult, ScreenshotRequest, ScrollRequest, SleepTabRequest,
    SnapshotElement, SnapshotRequest, SpaceActionRequest, SplitRequest, SwitchSpaceRequest,
    TabInfo, TabMode, TypeRequest, UntrustedContent, UploadRequest, UrlValidationError,
    WaitRequest, MAX_FRAME_BYTES, PROTOCOL_VERSION,
};
pub use public_web::{
    check_public_web_url, check_resolved_addresses, is_public_ip, is_public_ipv4, is_public_ipv6,
    resolve_public_web_url, resolve_public_web_url_with, system_resolve, PublicWebError,
    PublicWebTarget,
};
