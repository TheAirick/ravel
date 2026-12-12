//! Shared IPC protocol types, runtime/config path resolution, and
//! configuration schema for Ravel (`raveld` and `ravel-cli`).

pub mod config;
pub mod paths;
pub mod protocol;

pub use config::{
    AutomationConfig, AutomationTrust, ChromeConfig, ChromeMode, ConfigError, ConfigSource,
    LoadedConfig, RavelConfig, SidebarPosition, WorkspacesConfig,
};
pub use paths::{
    resolve_config_path, resolve_config_path_from, resolve_socket_path, resolve_socket_path_from,
    PathError, APP_DIR_NAME, CONFIG_FILE_NAME, SOCKET_FILE_NAME,
};
pub use protocol::{
    Command, ErrorCode, OpenRequest, ReadFormat, ReadRequest, RequestEnvelope, ResponseEnvelope,
    ResponsePayload, ResponseResult, SnapshotNode, SnapshotRequest, PROTOCOL_VERSION,
};
