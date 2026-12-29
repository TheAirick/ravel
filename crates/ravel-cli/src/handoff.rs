//! Bounded requests to the running browser, independently of automation.
use super::CliError;
use ravel_ipc::{read_bounded_line, write_ndjson_frame, FrameError, MAX_FRAME_BYTES};
use serde::Serialize;
use serde_json::json;
use std::io::{self, BufRead, BufReader, ErrorKind};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::time::Duration;

fn default_socket() -> Option<PathBuf> {
    if let Some(path) = std::env::var_os("RAVEL_HANDOFF_SOCKET").filter(|p| !p.is_empty()) {
        return Some(path.into());
    }
    let dir = PathBuf::from(std::env::var("XDG_RUNTIME_DIR").ok()?.trim());
    dir.is_absolute()
        .then(|| dir.join("ravel/shell-handoff.sock"))
}

/// Checks whether the handoff listener is now gone without blocking on a full backlog.
/// Only `ENOENT` and `ECONNREFUSED` prove the browser stopped; a live listener (including
/// `EAGAIN`/`EINPROGRESS` when busy) or any other error returns `false` so real failures
/// are never masked as `shell_not_running`.
fn socket_stopped(path: &Path) -> bool {
    let bytes = path.as_os_str().as_bytes();
    let mut addr: libc::sockaddr_un = unsafe { std::mem::zeroed() };
    if bytes.is_empty() || bytes.contains(&0) || bytes.len() >= addr.sun_path.len() {
        return false;
    }
    addr.sun_family = libc::AF_UNIX as libc::sa_family_t;
    unsafe {
        std::ptr::copy_nonoverlapping(
            bytes.as_ptr(),
            addr.sun_path.as_mut_ptr().cast::<u8>(),
            bytes.len(),
        );
    }
    let fd = unsafe {
        libc::socket(
            libc::AF_UNIX,
            libc::SOCK_STREAM | libc::SOCK_NONBLOCK | libc::SOCK_CLOEXEC,
            0,
        )
    };
    if fd < 0 {
        return false;
    }
    let fd = unsafe { OwnedFd::from_raw_fd(fd) };
    let addr_len =
        (std::mem::offset_of!(libc::sockaddr_un, sun_path) + bytes.len() + 1) as libc::socklen_t;
    loop {
        let rc = unsafe {
            libc::connect(
                fd.as_raw_fd(),
                (&raw const addr).cast::<libc::sockaddr>(),
                addr_len,
            )
        };
        if rc == 0 {
            return false;
        }
        match io::Error::last_os_error().kind() {
            ErrorKind::Interrupted => continue,
            ErrorKind::NotFound | ErrorKind::ConnectionRefused => return true,
            _ => return false,
        }
    }
}

fn is_peer_shutdown_io(err: &io::Error, path: &Path) -> bool {
    matches!(
        err.kind(),
        ErrorKind::ConnectionReset | ErrorKind::BrokenPipe
    ) && socket_stopped(path)
}

fn shell_not_running(json: bool) -> CliError {
    CliError::NotDone {
        report: if json {
            json!({"ok": false, "error": "shell_not_running"}).to_string()
        } else {
            "Ravel is not running. Open the browser first (shell_not_running).".into()
        },
        json,
    }
}

pub(super) fn request(
    command: &impl Serialize,
    socket: Option<PathBuf>,
    json: bool,
) -> Result<Option<String>, CliError> {
    let missing = || shell_not_running(json);
    let path = socket.or_else(default_socket).ok_or_else(missing)?;
    let stream = UnixStream::connect(&path).map_err(|source| match source.kind() {
        ErrorKind::NotFound | ErrorKind::ConnectionRefused => missing(),
        _ => CliError::SocketConnect {
            socket_path: path.clone(),
            source,
        },
    })?;
    exchange(stream, &path, command, json)
}

fn exchange(
    mut stream: UnixStream,
    path: &Path,
    command: &impl Serialize,
    json: bool,
) -> Result<Option<String>, CliError> {
    let timeout = Some(Duration::from_secs(3));
    stream.set_write_timeout(timeout).map_err(FrameError::Io)?;
    stream.set_read_timeout(timeout).map_err(FrameError::Io)?;
    if let Err(err) = write_ndjson_frame(&mut stream, command, MAX_FRAME_BYTES) {
        return Err(match err {
            FrameError::Io(ref io_err) if is_peer_shutdown_io(io_err, path) => {
                shell_not_running(json)
            }
            other => other.into(),
        });
    }
    // If the browser closes its listening socket while our connection is still queued
    // (or drops an unread connection during shutdown), Linux resets the peer before any
    // response byte is sent. Map that initial reset to `shell_not_running` only when the
    // socket is actually gone or refusing connections — never while a live peer is still
    // listening or after any response bytes have arrived.
    let mut reader = BufReader::new(stream);
    loop {
        match reader.fill_buf() {
            Ok(_) => break,
            Err(ref io_err) if io_err.kind() == ErrorKind::Interrupted => continue,
            Err(ref io_err) if is_peer_shutdown_io(io_err, path) => {
                return Err(shell_not_running(json));
            }
            Err(io_err) => return Err(FrameError::Io(io_err).into()),
        }
    }
    Ok(read_bounded_line(&mut reader, MAX_FRAME_BYTES)?)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;
    use std::os::unix::net::UnixListener;
    use std::thread;

    fn wait_readable(fd: &impl AsRawFd) {
        let mut pfd = libc::pollfd {
            fd: fd.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        loop {
            let rc = unsafe { libc::poll(&raw mut pfd, 1, 3000) };
            if rc > 0 {
                return;
            }
            assert!(
                rc < 0 && io::Error::last_os_error().kind() == ErrorKind::Interrupted,
                "poll timed out or failed: rc={rc}"
            );
        }
    }

    fn assert_shell_not_running_json(err: CliError) {
        match err {
            CliError::NotDone { report, json: true } => {
                assert_eq!(
                    serde_json::from_str::<serde_json::Value>(&report).unwrap(),
                    json!({"ok": false, "error": "shell_not_running"})
                );
            }
            other => panic!("expected shell_not_running NotDone, got {other:?}"),
        }
    }

    #[test]
    fn queued_connection_closed_before_write_reports_shell_not_running() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell-handoff.sock");
        let listener = UnixListener::bind(&path).unwrap();
        let stream = UnixStream::connect(&path).unwrap();
        drop(listener);
        let err = exchange(stream, &path, &json!({"action": "pip_status"}), true).unwrap_err();
        assert_shell_not_running_json(err);
    }

    #[test]
    fn unread_connection_reset_on_stopped_listener_reports_shell_not_running() {
        for unlink in [false, true] {
            let dir = tempfile::tempdir().unwrap();
            let path = dir.path().join("shell-handoff.sock");
            let listener = UnixListener::bind(&path).unwrap();
            let server_path = path.clone();
            let server = thread::spawn(move || {
                let (client, _) = listener.accept().unwrap();
                wait_readable(&client);
                // Shut down the listener before closing so a sibling thread's in-flight
                // fork/exec cannot keep it listening past drop(listener).
                unsafe {
                    libc::shutdown(listener.as_raw_fd(), libc::SHUT_RDWR);
                }
                drop(listener);
                if unlink {
                    std::fs::remove_file(&server_path).unwrap();
                }
                // Closing without reading sends ECONNRESET to the waiting client.
                drop(client);
            });
            let err = request(&json!({"action": "pip_status"}), Some(path), true).unwrap_err();
            server.join().unwrap();
            assert_shell_not_running_json(err);
        }
    }

    #[test]
    fn live_server_reset_is_never_masked_as_shell_not_running() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell-handoff.sock");
        let listener = UnixListener::bind(&path).unwrap();
        let server = thread::spawn(move || {
            let (client, _) = listener.accept().unwrap();
            wait_readable(&client);
            // Drop the client without reading while keeping the listener alive.
            drop(client);
            listener
        });
        let err = request(&json!({"action": "pip_status"}), Some(path), true).unwrap_err();
        let _listener = server.join().unwrap();
        match err {
            CliError::Frame(FrameError::Io(io_err)) => {
                assert_eq!(io_err.kind(), ErrorKind::ConnectionReset);
            }
            other => panic!("expected ConnectionReset FrameError, got {other:?}"),
        }
    }

    #[test]
    fn server_crash_after_reading_request_returns_eof_not_shell_not_running() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell-handoff.sock");
        let listener = UnixListener::bind(&path).unwrap();
        let server = thread::spawn(move || {
            let (client, _) = listener.accept().unwrap();
            let mut line = String::new();
            BufReader::new(&client).read_line(&mut line).unwrap();
            assert_eq!(line, "{\"action\":\"pip_status\"}\n");
            drop(client);
            drop(listener);
        });
        let reply = request(&json!({"action": "pip_status"}), Some(path), true).unwrap();
        server.join().unwrap();
        assert_eq!(reply, None);
    }

    #[test]
    fn partial_response_before_reset_is_never_masked_as_shell_not_running() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell-handoff.sock");
        let listener = UnixListener::bind(&path).unwrap();
        let server = thread::spawn(move || {
            let (mut client, _) = listener.accept().unwrap();
            wait_readable(&client);
            client.write_all(b"{\"ok\":true").unwrap();
            drop(listener);
            // Unread request bytes still trigger ECONNRESET after the partial reply is read.
            drop(client);
        });
        let err = request(&json!({"action": "pip_status"}), Some(path), true).unwrap_err();
        server.join().unwrap();
        match err {
            CliError::Frame(FrameError::Io(io_err)) => {
                assert_eq!(io_err.kind(), ErrorKind::ConnectionReset);
            }
            other => panic!("expected ConnectionReset FrameError, got {other:?}"),
        }
    }

    #[test]
    fn socket_stopped_does_not_block_or_misreport_on_full_live_backlog() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("shell-handoff.sock");
        let listener = UnixListener::bind(&path).unwrap();
        // Shrink the accept queue to 1 so saturating it takes only a couple of sockets.
        assert_eq!(unsafe { libc::listen(listener.as_raw_fd(), 1) }, 0);
        let mut pending = Vec::new();
        let mut saturated = false;
        // Saturate the accept queue with non-blocking sockets until EAGAIN.
        for _ in 0..16 {
            let fd = unsafe {
                libc::socket(
                    libc::AF_UNIX,
                    libc::SOCK_STREAM | libc::SOCK_NONBLOCK | libc::SOCK_CLOEXEC,
                    0,
                )
            };
            assert!(fd >= 0);
            let fd = unsafe { OwnedFd::from_raw_fd(fd) };
            let bytes = path.as_os_str().as_bytes();
            let mut addr: libc::sockaddr_un = unsafe { std::mem::zeroed() };
            addr.sun_family = libc::AF_UNIX as libc::sa_family_t;
            unsafe {
                std::ptr::copy_nonoverlapping(
                    bytes.as_ptr(),
                    addr.sun_path.as_mut_ptr().cast::<u8>(),
                    bytes.len(),
                );
            }
            let addr_len = (std::mem::offset_of!(libc::sockaddr_un, sun_path) + bytes.len() + 1)
                as libc::socklen_t;
            let rc = unsafe {
                libc::connect(
                    fd.as_raw_fd(),
                    (&raw const addr).cast::<libc::sockaddr>(),
                    addr_len,
                )
            };
            if rc == 0 {
                pending.push(fd);
            } else if io::Error::last_os_error().kind() == ErrorKind::WouldBlock {
                saturated = true;
                break;
            } else {
                panic!("unexpected connect error: {}", io::Error::last_os_error());
            }
        }
        assert!(saturated, "expected listen backlog to saturate");
        assert!(!socket_stopped(&path));
        drop(pending);
        drop(listener);
        assert!(socket_stopped(&path));
    }
}
