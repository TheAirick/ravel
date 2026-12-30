//! RAV-49: headless-read tests that spawn a fake `ravel-shell` through the real engine path.
//!
//! These live in their own integration-test binary on purpose. Spawning a child forks the
//! test process, and until the child execs it holds every fd the process had open, including
//! the Unix socket the lib tests bind and then drop. Running them in the same binary as the
//! socket tests made `cleans_up_stale_dead_socket_before_binding` see a "live" stale socket.

use std::env;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, MutexGuard, PoisonError};
use std::time::Duration;

use raveld::engine::{EngineError, ShellEngineBridge};

fn find_bash() -> Option<PathBuf> {
    env::var_os("PATH").and_then(|paths| {
        env::split_paths(&paths)
            .map(|dir| dir.join("bash"))
            .find(|p| {
                std::fs::metadata(p)
                    .is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
            })
    })
}

/// Tests in this binary run one at a time. Each writes a fake shell script and then executes it;
/// if another test thread forks while that script is still open for writing, the child holds the
/// write fd until it execs, and executing the script fails with ETXTBSY ("Text file busy").
fn serial() -> MutexGuard<'static, ()> {
    static LOCK: Mutex<()> = Mutex::new(());
    LOCK.lock().unwrap_or_else(PoisonError::into_inner)
}

fn fake_shell(dir: &Path, body: &str) -> Option<PathBuf> {
    let bash = find_bash()?;
    let path = dir.join("fake-ravel-shell");
    std::fs::write(&path, format!("#!{}\n{body}\n", bash.display())).ok()?;
    std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).ok()?;
    Some(path)
}
/// The real spawn path: the child sees only the filter as its proxy, no NO_PROXY, and a
/// private TMPDIR that is gone after the run.
#[test]
fn headless_run_gets_proxy_env_and_a_temp_dir_that_is_removed() {
    let _serial = serial();
    let dir = tempfile::tempdir().expect("tempdir");
    let Some(shell) = fake_shell(
        dir.path(),
        r#"touch "$TMPDIR/profile-marker"
printf '{"ok":true,"url":"https://example.com/","title":"t","markdown":"hp=%s;hps=%s;np=%s;np2=%s;tmp=%s"}\n' "$http_proxy" "$https_proxy" "${NO_PROXY-unset}" "${no_proxy-unset}" "$TMPDIR""#,
    ) else {
        return;
    };
    let bridge = ShellEngineBridge::new(Some(shell), Duration::from_secs(20));
    let out = bridge
        .headless_public_read("https://example.com/")
        .expect("fake read");
    let fields: std::collections::HashMap<&str, &str> = out
        .markdown
        .split(';')
        .filter_map(|kv| kv.split_once('='))
        .collect();
    assert!(fields["hp"].starts_with("http://ravel:") && fields["hp"].contains("@127.0.0.1:"));
    assert_eq!(fields["hp"], fields["hps"]);
    assert_eq!(fields["np"], "unset");
    assert_eq!(fields["np2"], "unset");
    let tmp = Path::new(fields["tmp"]);
    assert!(tmp
        .file_name()
        .is_some_and(|n| n.to_string_lossy().starts_with("ravel-h-")));
    assert!(
        !tmp.exists(),
        "per-run temp dir must be removed after the run"
    );
    assert_eq!(out.blocked_requests, 0);
}

/// When the page's own request for its top-level URL was refused by the filter, the run
/// is reported as `Blocked` (never the filter's error page as content).
#[test]
fn top_level_page_refused_by_the_filter_is_reported_as_blocked() {
    let _serial = serial();
    let dir = tempfile::tempdir().expect("tempdir");
    let Some(shell) = fake_shell(
        dir.path(),
        r#"port="${http_proxy##*:}"
credentials="${http_proxy#http://}"
auth=$(printf '%s' "${credentials%@*}" | base64)
exec 3<>"/dev/tcp/127.0.0.1/$port"
printf 'GET http://127.0.0.1:9/ HTTP/1.1\r\nHost: 127.0.0.1\r\nProxy-Authorization: Basic %s\r\n\r\n' "$auth" >&3
head -c 12 <&3 >/dev/null
printf '{"ok":true,"url":"http://127.0.0.1:9/","title":"x","markdown":"Ravel blocked this request"}\n'"#,
    ) else {
        return;
    };
    let bridge = ShellEngineBridge::new(Some(shell), Duration::from_secs(20));
    match bridge.headless_public_read("https://example.com/") {
        Err(EngineError::Blocked { reason, .. }) => assert_eq!(reason, "not_public"),
        other => panic!("expected Blocked, got {other:?}"),
    }
}

/// A subresource refused by the filter does not fail the read; it is counted.
#[test]
fn refused_subresources_are_counted_not_fatal() {
    let _serial = serial();
    let dir = tempfile::tempdir().expect("tempdir");
    let Some(shell) = fake_shell(
        dir.path(),
        r#"port="${http_proxy##*:}"
credentials="${http_proxy#http://}"
auth=$(printf '%s' "${credentials%@*}" | base64)
for target in 'CONNECT 192.168.1.1:443' 'GET http://127.0.0.1:11434/api/tags'; do
  exec 3<>"/dev/tcp/127.0.0.1/$port"
  printf '%s HTTP/1.1\r\nHost: x\r\nProxy-Authorization: Basic %s\r\n\r\n' "$target" "$auth" >&3
  head -c 12 <&3 >/dev/null
  exec 3<&-
done
printf '{"ok":true,"url":"https://example.com/","title":"x","markdown":"page"}\n'"#,
    ) else {
        return;
    };
    let bridge = ShellEngineBridge::new(Some(shell), Duration::from_secs(20));
    let out = bridge
        .headless_public_read("https://example.com/")
        .expect("read succeeds");
    assert_eq!(out.markdown, "page");
    assert_eq!(out.blocked_requests, 2);
}

/// RAV-57 M4: a page that failed to load comes back as a structured `LoadFailed` error,
/// never as a read of the browser's error page.
#[test]
fn failed_load_is_reported_as_load_failed() {
    let _serial = serial();
    let dir = tempfile::tempdir().expect("tempdir");
    let Some(shell) = fake_shell(
        dir.path(),
        r#"printf '{"ok":false,"status":"error","reason":"network_error","error":"The page could not be loaded: Unable to resolve host","url":"https://no-such-host.example/","network_error":"dns_failed"}\n'; exit 1"#,
    ) else {
        return;
    };
    let bridge = ShellEngineBridge::new(Some(shell), Duration::from_secs(20));
    match bridge.headless_public_read("https://no-such-host.example/") {
        Err(EngineError::LoadFailed {
            url,
            reason,
            network_error,
            http_status,
            message,
        }) => {
            assert_eq!(url.as_deref(), Some("https://no-such-host.example/"));
            assert_eq!(reason, "network_error");
            assert_eq!(network_error.as_deref(), Some("dns_failed"));
            assert_eq!(http_status, None);
            assert!(message.contains("Unable to resolve host"), "{message}");
        }
        other => panic!("expected LoadFailed, got {other:?}"),
    }
}

/// RAV-57 M4: an HTTP error status is a failed load too, with its status.
#[test]
fn http_error_status_is_reported_as_load_failed() {
    let _serial = serial();
    let dir = tempfile::tempdir().expect("tempdir");
    let Some(shell) = fake_shell(
        dir.path(),
        r#"printf '{"ok":false,"status":"error","reason":"http_error","error":"The server answered HTTP 404","url":"https://example.com/missing","title":"Not found","markdown":"gone","http_status":404}\n'; exit 1"#,
    ) else {
        return;
    };
    let bridge = ShellEngineBridge::new(Some(shell), Duration::from_secs(20));
    match bridge.headless_public_read("https://example.com/missing") {
        Err(EngineError::LoadFailed {
            reason,
            http_status,
            ..
        }) => {
            assert_eq!(reason, "http_error");
            assert_eq!(http_status, Some(404));
        }
        other => panic!("expected LoadFailed, got {other:?}"),
    }
}

/// RAV-57 M4: when the filter refused the page, the shell now reports a failed load (the
/// filter's 403); that is still reported as `Blocked`, not as a plain load failure.
#[test]
fn failed_load_refused_by_the_filter_is_still_blocked() {
    let _serial = serial();
    let dir = tempfile::tempdir().expect("tempdir");
    let Some(shell) = fake_shell(
        dir.path(),
        r#"port="${http_proxy##*:}"
credentials="${http_proxy#http://}"
auth=$(printf '%s' "${credentials%@*}" | base64)
exec 3<>"/dev/tcp/127.0.0.1/$port"
printf 'GET http://127.0.0.1:9/ HTTP/1.1\r\nHost: 127.0.0.1\r\nProxy-Authorization: Basic %s\r\n\r\n' "$auth" >&3
head -c 12 <&3 >/dev/null
printf '{"ok":false,"status":"error","reason":"http_error","error":"The server answered HTTP 403","url":"http://127.0.0.1:9/","http_status":403}\n'; exit 1"#,
    ) else {
        return;
    };
    let bridge = ShellEngineBridge::new(Some(shell), Duration::from_secs(20));
    match bridge.headless_public_read("https://example.com/") {
        Err(EngineError::Blocked { reason, .. }) => assert_eq!(reason, "not_public"),
        other => panic!("expected Blocked, got {other:?}"),
    }
}
