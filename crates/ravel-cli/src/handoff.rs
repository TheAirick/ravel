//! Bounded requests to the running browser, independently of automation.
use super::CliError;
use ravel_ipc::{read_bounded_line, write_ndjson_frame, FrameError, MAX_FRAME_BYTES};
use serde::Serialize;
use serde_json::json;
use std::io::{BufReader, ErrorKind};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::time::Duration;

fn default_socket() -> Option<PathBuf> {
    if let Some(path) = std::env::var_os("RAVEL_HANDOFF_SOCKET").filter(|p| !p.is_empty()) {
        return Some(path.into());
    }
    let dir = PathBuf::from(std::env::var("XDG_RUNTIME_DIR").ok()?.trim());
    dir.is_absolute()
        .then(|| dir.join("ravel/shell-handoff.sock"))
}

pub(super) fn request(
    command: &impl Serialize,
    socket: Option<PathBuf>,
    json: bool,
) -> Result<Option<String>, CliError> {
    let missing = || CliError::NotDone {
        report: if json {
            json!({"ok": false, "error": "shell_not_running"}).to_string()
        } else {
            "Ravel is not running. Open the browser first (shell_not_running).".into()
        },
        json,
    };
    let path = socket.or_else(default_socket).ok_or_else(missing)?;
    let mut stream = UnixStream::connect(&path).map_err(|source| match source.kind() {
        ErrorKind::NotFound | ErrorKind::ConnectionRefused => missing(),
        _ => CliError::SocketConnect {
            socket_path: path,
            source,
        },
    })?;
    let timeout = Some(Duration::from_secs(3));
    stream.set_write_timeout(timeout).map_err(FrameError::Io)?;
    stream.set_read_timeout(timeout).map_err(FrameError::Io)?;
    write_ndjson_frame(&mut stream, command, MAX_FRAME_BYTES)?;
    Ok(read_bounded_line(
        &mut BufReader::new(stream),
        MAX_FRAME_BYTES,
    )?)
}
