use serde::{Deserialize, Serialize};
use thiserror::Error;

/// Current wire protocol version for local Ravel IPC envelopes.
pub const PROTOCOL_VERSION: u32 = 1;

/// Versioned request envelope sent from clients (such as `ravel`) to `raveld`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct RequestEnvelope {
    pub version: u32,
    pub id: u64,
    pub command: Command,
}

impl RequestEnvelope {
    /// Creates a request envelope pinned to [`PROTOCOL_VERSION`].
    #[must_use]
    pub fn new(id: u64, command: Command) -> Self {
        Self {
            version: PROTOCOL_VERSION,
            id,
            command,
        }
    }

    /// Validates that the envelope uses the supported protocol version.
    pub fn validate_version(&self) -> Result<(), ProtocolVersionError> {
        if self.version == PROTOCOL_VERSION {
            Ok(())
        } else {
            Err(ProtocolVersionError {
                expected: PROTOCOL_VERSION,
                found: self.version,
            })
        }
    }
}

/// Versioned response envelope returned by `raveld`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ResponseEnvelope {
    pub version: u32,
    pub id: u64,
    pub result: ResponseResult,
}

impl ResponseEnvelope {
    /// Creates a successful response envelope.
    #[must_use]
    pub fn ok(id: u64, payload: ResponsePayload) -> Self {
        Self {
            version: PROTOCOL_VERSION,
            id,
            result: ResponseResult::Ok { payload },
        }
    }

    /// Creates an error response envelope.
    #[must_use]
    pub fn error(id: u64, code: ErrorCode, message: impl Into<String>) -> Self {
        Self {
            version: PROTOCOL_VERSION,
            id,
            result: ResponseResult::Error {
                code,
                message: message.into(),
            },
        }
    }
}

/// Supported commands over the local Ravel Unix socket.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum Command {
    Ping,
    Status,
    Open(OpenRequest),
    Read(ReadRequest),
    Snapshot(SnapshotRequest),
}

/// Parameters for opening a URL in a workspace/tab.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct OpenRequest {
    pub url: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub workspace: Option<String>,
    #[serde(default)]
    pub new_tab: bool,
}

/// Output format for the `read` command.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ReadFormat {
    #[default]
    Markdown,
    Text,
}

/// Parameters for reading content from a live tab.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ReadRequest {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tab_id: Option<String>,
    #[serde(default)]
    pub format: ReadFormat,
}

/// Parameters for capturing an accessibility snapshot from a live tab.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct SnapshotRequest {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tab_id: Option<String>,
    #[serde(default)]
    pub interactive_only: bool,
}

/// Outcome body of a [`ResponseEnvelope`].
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "status", rename_all = "snake_case")]
pub enum ResponseResult {
    Ok { payload: ResponsePayload },
    Error { code: ErrorCode, message: String },
}

/// Structured success payloads returned by `raveld`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum ResponsePayload {
    Pong {
        protocol_version: u32,
        daemon_version: String,
    },
    Status {
        running: bool,
        automation_enabled: bool,
        socket_path: String,
        active_workspace: String,
        open_tabs: usize,
    },
    Opened {
        tab_id: String,
        url: String,
        workspace: String,
    },
    Read {
        tab_id: String,
        url: String,
        title: String,
        format: ReadFormat,
        content: String,
    },
    Snapshot {
        tab_id: String,
        url: String,
        nodes: Vec<SnapshotNode>,
    },
}

/// Single node in an accessibility snapshot returned by `snapshot`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SnapshotNode {
    pub ref_id: String,
    pub role: String,
    pub name: String,
    pub interactive: bool,
}

/// Machine-readable error codes returned by `raveld`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ErrorCode {
    AutomationDisabled,
    UnsupportedProtocolVersion,
    InvalidRequest,
    NotImplemented,
    NotFound,
    Internal,
}

/// Error returned when a request envelope carries an unsupported protocol version.
#[derive(Debug, Clone, PartialEq, Eq, Error)]
#[error("unsupported IPC protocol version {found} (expected {expected})")]
pub struct ProtocolVersionError {
    pub expected: u32,
    pub found: u32,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trips_request_envelopes() {
        let cases = vec![
            RequestEnvelope::new(1, Command::Ping),
            RequestEnvelope::new(2, Command::Status),
            RequestEnvelope::new(
                3,
                Command::Open(OpenRequest {
                    url: "https://ravelbrowser.com".to_owned(),
                    workspace: Some("Work".to_owned()),
                    new_tab: true,
                }),
            ),
            RequestEnvelope::new(
                4,
                Command::Read(ReadRequest {
                    tab_id: Some("tab-1".to_owned()),
                    format: ReadFormat::Markdown,
                }),
            ),
            RequestEnvelope::new(
                5,
                Command::Snapshot(SnapshotRequest {
                    tab_id: None,
                    interactive_only: true,
                }),
            ),
        ];

        for req in cases {
            assert!(req.validate_version().is_ok());
            let json = serde_json::to_string(&req).expect("serialize request");
            let decoded: RequestEnvelope =
                serde_json::from_str(&json).expect("deserialize request");
            assert_eq!(req, decoded);
        }
    }

    #[test]
    fn rejects_mismatched_protocol_version() {
        let req = RequestEnvelope {
            version: PROTOCOL_VERSION + 1,
            id: 42,
            command: Command::Ping,
        };
        let err = req.validate_version().expect_err("must reject mismatch");
        assert_eq!(err.expected, PROTOCOL_VERSION);
        assert_eq!(err.found, PROTOCOL_VERSION + 1);
    }

    #[test]
    fn round_trips_response_envelopes() {
        let ok = ResponseEnvelope::ok(
            1,
            ResponsePayload::Pong {
                protocol_version: PROTOCOL_VERSION,
                daemon_version: "0.1.0".to_owned(),
            },
        );
        let ok_json = serde_json::to_string(&ok).expect("serialize ok response");
        let ok_decoded: ResponseEnvelope =
            serde_json::from_str(&ok_json).expect("deserialize ok response");
        assert_eq!(ok, ok_decoded);

        let err = ResponseEnvelope::error(
            2,
            ErrorCode::AutomationDisabled,
            "automation is disabled in config",
        );
        let err_json = serde_json::to_string(&err).expect("serialize err response");
        let err_decoded: ResponseEnvelope =
            serde_json::from_str(&err_json).expect("deserialize err response");
        assert_eq!(err, err_decoded);
    }
}
