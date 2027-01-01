use std::fs;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

static REAL_SHELL_TEST_LOCK: Mutex<()> = Mutex::new(());

struct ChildCleanup(Option<Child>);

impl ChildCleanup {
    fn new(child: Child) -> Self {
        Self(Some(child))
    }

    fn pid(&self) -> u32 {
        self.0.as_ref().expect("child present").id()
    }

    fn take(&mut self) -> Child {
        self.0.take().expect("child present")
    }
}

impl Drop for ChildCleanup {
    fn drop(&mut self) {
        if let Some(mut child) = self.0.take() {
            unsafe {
                libc::kill(child.id() as libc::pid_t, libc::SIGTERM);
            }
            let deadline = Instant::now() + Duration::from_secs(2);
            while Instant::now() < deadline {
                if matches!(child.try_wait(), Ok(Some(_))) {
                    return;
                }
                thread::sleep(Duration::from_millis(20));
            }
            let _ = child.kill();
            let _ = child.wait();
        }
    }
}

fn raveld_bin() -> PathBuf {
    PathBuf::from(env!("CARGO_BIN_EXE_raveld"))
}

fn ravel_bin() -> PathBuf {
    let candidate = raveld_bin().with_file_name("ravel");
    assert!(
        candidate.is_file(),
        "expected sibling ravel CLI binary at {} (run `cargo test --workspace`)",
        candidate.display()
    );
    candidate
}

/// RAV-49: local test servers are private addresses, which the egress filter refuses.
/// Debug builds of raveld honor this hook for exactly the listed socket addresses.
const TEST_ALLOW: &str = raveld::egress::TEST_ALLOW_ENV;

fn local_addr_of(url: &str) -> String {
    url.trim_start_matches("http://")
        .split('/')
        .next()
        .expect("authority")
        .to_owned()
}

fn locate_real_shell_bin() -> Option<PathBuf> {
    if let Some(env_bin) = std::env::var_os("RAVEL_SHELL_BIN") {
        let p = PathBuf::from(env_bin);
        if p.is_file() {
            return Some(p);
        }
    }
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let workspace_root = manifest_dir.parent()?.parent()?;
    let candidate = workspace_root.join("build/shell/ravel-shell");
    if candidate.is_file() {
        Some(candidate)
    } else {
        None
    }
}

fn wait_for_socket(socket_path: &Path, timeout: Duration) {
    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline {
        if socket_path.exists() {
            return;
        }
        thread::sleep(Duration::from_millis(20));
    }
    panic!(
        "timed out waiting for raveld socket at {}",
        socket_path.display()
    );
}

fn run_ravel(
    ravel_bin: &Path,
    xdg_runtime_dir: &Path,
    config_path: &Path,
    args: &[&str],
) -> Output {
    Command::new(ravel_bin)
        .env("XDG_RUNTIME_DIR", xdg_runtime_dir)
        .arg("--config")
        .arg(config_path)
        .args(args)
        .output()
        .expect("execute ravel CLI")
}

/// A local page server, plus how many requests for `/visible` it has received.
fn start_local_http_server(
    html: String,
) -> (
    String,
    Arc<AtomicUsize>,
    Arc<AtomicBool>,
    thread::JoinHandle<()>,
) {
    let listener = TcpListener::bind("127.0.0.1:0").expect("bind local HTTP test server");
    listener
        .set_nonblocking(true)
        .expect("set nonblocking listener");
    let addr = listener.local_addr().expect("local addr");
    let visible_requests = Arc::new(AtomicUsize::new(0));
    let visible_counter = Arc::clone(&visible_requests);
    let stop = Arc::new(AtomicBool::new(false));
    let stop_flag = Arc::clone(&stop);

    let handle = thread::spawn(move || {
        while !stop_flag.load(Ordering::Acquire) {
            match listener.accept() {
                Ok((mut stream, _)) => {
                    let _ = stream.set_read_timeout(Some(Duration::from_secs(2)));
                    let mut req_buf = [0u8; 2048];
                    let n = stream.read(&mut req_buf).unwrap_or(0);
                    if req_buf[..n].starts_with(b"GET /visible ") {
                        visible_counter.fetch_add(1, Ordering::AcqRel);
                    }
                    let response = format!(
                        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                        html.len(),
                        html
                    );
                    let _ = stream.write_all(response.as_bytes());
                    let _ = stream.flush();
                }
                Err(err) if err.kind() == std::io::ErrorKind::WouldBlock => {
                    thread::sleep(Duration::from_millis(10));
                }
                Err(_) => break,
            }
        }
    });

    (
        format!("http://127.0.0.1:{}/", addr.port()),
        visible_requests,
        stop,
        handle,
    )
}

/// Makes this process the parent of anything its children leave behind, so
/// [`browser_processes`] still sees a helper whose shell or daemon has gone.
fn adopt_orphans() {
    // SAFETY: PR_SET_CHILD_SUBREAPER only sets a flag on the calling process.
    let rc = unsafe { libc::prctl(libc::PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) };
    assert_eq!(rc, 0, "PR_SET_CHILD_SUBREAPER");
}

/// Names of the running `ravel-shell` and Ladybird helper processes this test started, directly
/// or not. Another Ravel on the same PC is never counted.
fn browser_processes() -> Vec<String> {
    let mut parents = std::collections::HashMap::new();
    let mut browser = Vec::new();
    for entry in fs::read_dir("/proc").expect("read /proc").flatten() {
        let Some(pid) = entry
            .file_name()
            .to_str()
            .and_then(|s| s.parse::<u32>().ok())
        else {
            continue;
        };
        // pid (comm) state ppid ...
        let Ok(stat) = fs::read_to_string(entry.path().join("stat")) else {
            continue;
        };
        let (Some(open), Some(close)) = (stat.find('('), stat.rfind(')')) else {
            continue;
        };
        let mut rest = stat[close + 1..].split_whitespace();
        let state = rest.next().unwrap_or("Z");
        let Some(parent) = rest.next().and_then(|s| s.parse::<u32>().ok()) else {
            continue;
        };
        parents.insert(pid, parent);
        // Nix wrappers put a dot in front: `.ladybird-rende`.
        let comm = &stat[open + 1..close];
        let name = comm.trim_start_matches('.');
        if state != "Z" && (name.starts_with("ladybird-") || name.starts_with("ravel-shell")) {
            browser.push((pid, comm.to_owned()));
        }
    }
    let me = std::process::id();
    browser
        .into_iter()
        .filter(|(pid, _)| {
            std::iter::successors(Some(*pid), |p| parents.get(p).copied())
                .take(64)
                .any(|p| p == me)
        })
        .map(|(pid, comm)| format!("{comm}({pid})"))
        .collect()
}

/// Waits for this test's browser processes to be gone; returns the ones that stay.
fn leftover_browser_processes() -> Vec<String> {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let left = browser_processes();
        if left.is_empty() || Instant::now() >= deadline {
            return left;
        }
        thread::sleep(Duration::from_millis(20));
    }
}

#[test]
fn kill_switch_process_binds_no_socket() {
    let dir = tempfile::tempdir().expect("tempdir");
    let runtime_dir = dir.path().join("runtime");
    fs::create_dir(&runtime_dir).expect("mkdir runtime");
    fs::set_permissions(
        &runtime_dir,
        std::os::unix::fs::PermissionsExt::from_mode(0o700),
    )
    .unwrap();
    let config_path = dir.path().join("config.toml");

    let output = Command::new(raveld_bin())
        .env("XDG_RUNTIME_DIR", &runtime_dir)
        .arg("--config")
        .arg(&config_path)
        .output()
        .expect("run raveld");

    assert!(output.status.success(), "raveld should exit cleanly");
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("automation.enabled = false"));
    assert!(
        !runtime_dir.join("ravel").join("socket").exists(),
        "socket must not exist when automation is disabled"
    );
}

#[test]
fn timeout_kills_stuck_shell_process_group_cleanly() {
    let dir = tempfile::tempdir().expect("tempdir");
    let runtime_dir = dir.path().join("runtime");
    fs::create_dir(&runtime_dir).expect("mkdir runtime");
    fs::set_permissions(
        &runtime_dir,
        std::os::unix::fs::PermissionsExt::from_mode(0o700),
    )
    .unwrap();
    let config_path = dir.path().join("config.toml");
    fs::write(&config_path, "[automation]\nenabled = true\n").expect("write config");

    let child_pid_file = dir.path().join("stuck_child.pid");
    let mock_shell = dir.path().join("mock-ravel-shell.sh");
    fs::write(
        &mock_shell,
        format!(
            "#!/bin/sh\nsleep 30 &\necho $! > \"{}\"\nwait\n",
            child_pid_file.display()
        ),
    )
    .expect("write mock shell");
    fs::set_permissions(&mock_shell, fs::Permissions::from_mode(0o755)).expect("chmod mock");

    let child = Command::new(raveld_bin())
        .env("XDG_RUNTIME_DIR", &runtime_dir)
        // Release builds ignore RAVEL_SHELL_BIN. Always run the timeout fixture.
        .arg("--shell-bin")
        .arg(&mock_shell)
        .arg("--config")
        .arg(&config_path)
        .arg("--engine-timeout-secs")
        .arg("1")
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn raveld");
    let mut daemon = ChildCleanup::new(child);

    let socket_path = runtime_dir.join("ravel").join("socket");
    wait_for_socket(&socket_path, Duration::from_secs(5));

    // Send a read request over the socket directly to trigger timeout.
    let stream = std::os::unix::net::UnixStream::connect(&socket_path).expect("connect");
    let mut writer = std::io::BufWriter::new(stream.try_clone().expect("clone"));
    let mut reader = std::io::BufReader::new(stream);
    let req = ravel_ipc::RequestEnvelope::new(
        1,
        ravel_ipc::Command::Read(ravel_ipc::ReadRequest {
            // A public IPv4 literal passes the RAV-49 public-web guard without DNS (the
            // mock shell never fetches it), so this test also works offline.
            url: Some("http://93.184.215.14/".to_owned()),
            ..Default::default()
        }),
    );
    ravel_ipc::write_ndjson_frame(&mut writer, &req, ravel_ipc::MAX_FRAME_BYTES).expect("write");
    let resp_line = ravel_ipc::read_bounded_line(&mut reader, ravel_ipc::MAX_FRAME_BYTES)
        .expect("read")
        .expect("non-empty response");
    let resp: ravel_ipc::ResponseEnvelope = serde_json::from_str(&resp_line).expect("parse resp");
    assert!(matches!(
        resp.result,
        ravel_ipc::ResponseResult::Error {
            code: ravel_ipc::ErrorCode::Timeout,
            ..
        }
    ));

    // Verify background child spawned by stuck shell was killed via process group teardown.
    if let Ok(pid_txt) = fs::read_to_string(&child_pid_file) {
        if let Ok(stuck_pid) = pid_txt.trim().parse::<libc::pid_t>() {
            thread::sleep(Duration::from_millis(100));
            // Once killed it may stay a zombie: `adopt_orphans` makes us its parent.
            let alive = fs::read_to_string(format!("/proc/{stuck_pid}/stat"))
                .ok()
                .and_then(|stat| Some(!stat.rsplit_once(") ")?.1.starts_with('Z')))
                .unwrap_or(false);
            assert!(
                !alive,
                "stuck grandchild pid {stuck_pid} survived timeout teardown"
            );
        }
    }

    let mut proc = daemon.take();
    unsafe {
        libc::kill(proc.id() as libc::pid_t, libc::SIGTERM);
    }
    let status = proc.wait().expect("wait for raveld");
    assert!(status.success(), "raveld should exit 0 on SIGTERM");
    assert!(!socket_path.exists(), "socket removed on SIGTERM");
}

fn start_hanging_http_server() -> (
    String,
    Arc<AtomicBool>,
    Arc<AtomicBool>,
    thread::JoinHandle<()>,
) {
    let listener = TcpListener::bind("127.0.0.1:0").expect("bind hanging HTTP server");
    listener
        .set_nonblocking(true)
        .expect("set nonblocking hanging listener");
    let addr = listener.local_addr().expect("local addr");
    let accepted = Arc::new(AtomicBool::new(false));
    let stop = Arc::new(AtomicBool::new(false));
    let accepted_flag = Arc::clone(&accepted);
    let stop_flag = Arc::clone(&stop);

    let handle = thread::spawn(move || {
        let mut held_streams = Vec::new();
        while !stop_flag.load(Ordering::Acquire) {
            match listener.accept() {
                Ok((mut stream, _)) => {
                    let _ = stream.set_read_timeout(Some(Duration::from_millis(200)));
                    let mut req_buf = [0u8; 1024];
                    let _ = stream.read(&mut req_buf);
                    // Send partial HTTP headers and hold connection open so
                    // Ladybird stays actively mid-load until SIGTERM arrives.
                    let _ = stream.write_all(
                        b"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nTransfer-Encoding: chunked\r\n\r\n",
                    );
                    let _ = stream.flush();
                    accepted_flag.store(true, Ordering::Release);
                    held_streams.push(stream);
                }
                Err(err) if err.kind() == std::io::ErrorKind::WouldBlock => {
                    thread::sleep(Duration::from_millis(10));
                }
                Err(_) => break,
            }
        }
        drop(held_streams);
    });

    (
        format!("http://127.0.0.1:{}/slow", addr.port()),
        accepted,
        stop,
        handle,
    )
}

#[test]
fn sigterm_mid_request_terminates_inflight_shell_and_ladybird_helpers() {
    let _serial = REAL_SHELL_TEST_LOCK
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let Some(shell_bin) = locate_real_shell_bin() else {
        eprintln!(
            "skipping mid-request SIGTERM orphan test: build/shell/ravel-shell not built yet"
        );
        return;
    };
    let ravel = ravel_bin();

    adopt_orphans();
    if !cfg!(debug_assertions) {
        eprintln!(
            "skipping mid-request SIGTERM orphan test: needs the debug-only {TEST_ALLOW} hook"
        );
        return;
    }
    let (slow_url, request_accepted, stop_http, http_thread) = start_hanging_http_server();
    let slow_addr = local_addr_of(&slow_url);

    let dir = tempfile::tempdir().expect("tempdir");
    let runtime_dir = dir.path().join("runtime");
    fs::create_dir(&runtime_dir).expect("mkdir runtime");
    fs::set_permissions(
        &runtime_dir,
        std::os::unix::fs::PermissionsExt::from_mode(0o700),
    )
    .unwrap();
    let config_path = dir.path().join("config.toml");
    fs::write(&config_path, "[automation]\nenabled = true\n").expect("write config");

    let child = Command::new(raveld_bin())
        .env("XDG_RUNTIME_DIR", &runtime_dir)
        .env("RAVEL_SHELL_BIN", &shell_bin)
        .env("QT_QPA_PLATFORM", "offscreen")
        .env(TEST_ALLOW, &slow_addr)
        .arg("--config")
        .arg(&config_path)
        .arg("--engine-timeout-secs")
        .arg("25")
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn raveld");
    let mut daemon = ChildCleanup::new(child);

    let socket_path = runtime_dir.join("ravel").join("socket");
    wait_for_socket(&socket_path, Duration::from_secs(5));

    // Fire a live `ravel read` against the hanging local HTTP server in a worker thread.
    let cli_runtime = runtime_dir.clone();
    let cli_config = config_path.clone();
    let cli_url = slow_url.clone();
    let client_handle =
        thread::spawn(move || run_ravel(&ravel, &cli_runtime, &cli_config, &["read", &cli_url]));

    // Wait until Ladybird has actually connected to our hanging server (proving
    // `ravel-shell` + `ladybird-*` helpers are live and in-flight).
    let accept_deadline = Instant::now() + Duration::from_secs(10);
    while !request_accepted.load(Ordering::Acquire) && Instant::now() < accept_deadline {
        thread::sleep(Duration::from_millis(25));
    }
    assert!(
        request_accepted.load(Ordering::Acquire),
        "timed out waiting for in-flight ravel-shell request to reach hanging local HTTP server"
    );
    let running = browser_processes();
    assert!(
        running.iter().any(|name| name.contains("ladybird-"))
            && running.iter().any(|name| name.contains("ravel-shell")),
        "expected to see the shell and its helpers at work, got {running:?}"
    );

    // Send SIGTERM to `raveld` while the request is mid-flight!
    let mut proc = daemon.take();
    let sigterm_sent = Instant::now();
    unsafe {
        libc::kill(proc.id() as libc::pid_t, libc::SIGTERM);
    }
    let exit_status = proc.wait().expect("wait for raveld SIGTERM exit");
    let shutdown_elapsed = sigterm_sent.elapsed();

    assert!(
        exit_status.success(),
        "raveld must exit 0 on mid-request SIGTERM, got {exit_status}"
    );
    assert!(
        shutdown_elapsed < Duration::from_secs(5),
        "raveld took too long ({shutdown_elapsed:?}) to terminate in-flight headless helpers"
    );
    assert!(
        !socket_path.exists(),
        "socket file must be removed after mid-request SIGTERM"
    );

    stop_http.store(true, Ordering::Release);
    let _ = client_handle.join();
    let _ = http_thread.join();

    let left = leftover_browser_processes();
    assert!(
        left.is_empty(),
        "browser processes survived mid-request SIGTERM: {left:?}"
    );
}

#[test]
fn real_ladybird_e2e_daemon_and_cli_with_sigterm_cleanup() {
    let _serial = REAL_SHELL_TEST_LOCK
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let Some(shell_bin) = locate_real_shell_bin() else {
        eprintln!(
            "skipping real Ladybird E2E test: build/shell/ravel-shell not built yet (set RAVEL_SHELL_BIN or run cmake --build build/shell)"
        );
        return;
    };
    let ravel = ravel_bin();

    adopt_orphans();

    let html = concat!(
        "<!doctype html><html><head><title>Ravel Local Test</title>",
        "<style>h1 { color: red; }</style></head><body>",
        "<h1>Composed for Linux</h1>",
        "<p>Visit <a href=\"https://example.com\">Example</a>.</p>",
        "<button>Launch</button>",
        "<input placeholder=\"Search\">",
        "<script>window.__ravel_hidden = 'secret';</script>",
        "</body></html>"
    )
    .to_owned();
    if !cfg!(debug_assertions) {
        eprintln!("skipping real Ladybird E2E test: needs the debug-only {TEST_ALLOW} hook");
        return;
    }
    let (http_url, visible_requests, stop_http, http_thread) = start_local_http_server(html);
    let http_addr = local_addr_of(&http_url);

    let dir = tempfile::tempdir().expect("tempdir");
    let runtime_dir = dir.path().join("runtime");
    fs::create_dir(&runtime_dir).expect("mkdir runtime");
    fs::set_permissions(
        &runtime_dir,
        std::os::unix::fs::PermissionsExt::from_mode(0o700),
    )
    .unwrap();
    let config_path = dir.path().join("config.toml");
    fs::write(
        &config_path,
        "[workspaces]\ndefault_workspace = \"Default\"\n\n[automation]\nenabled = true\n",
    )
    .expect("write config");

    // The visible window below is a normal Ravel launch: give it its own empty profile, never
    // the one of whoever runs the tests.
    let home = dir.path().join("home");
    fs::create_dir(&home).expect("mkdir home");
    let child = Command::new(raveld_bin())
        .env("HOME", &home)
        .env("XDG_CONFIG_HOME", home.join("config"))
        .env("XDG_DATA_HOME", home.join("data"))
        .env("XDG_STATE_HOME", home.join("state"))
        .env("XDG_CACHE_HOME", home.join("cache"))
        .env_remove("DISPLAY")
        .env_remove("WAYLAND_DISPLAY")
        .env("XDG_RUNTIME_DIR", &runtime_dir)
        .env("RAVEL_SHELL_BIN", &shell_bin)
        .env("QT_QPA_PLATFORM", "offscreen")
        .env(TEST_ALLOW, &http_addr)
        .arg("--config")
        .arg(&config_path)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn raveld");
    let mut daemon = ChildCleanup::new(child);

    let socket_path = runtime_dir.join("ravel").join("socket");
    wait_for_socket(&socket_path, Duration::from_secs(5));

    // Verify 0700 parent directory and 0600 socket permissions.
    let dir_mode = fs::symlink_metadata(socket_path.parent().unwrap())
        .expect("stat dir")
        .permissions()
        .mode()
        & 0o777;
    assert_eq!(dir_mode, 0o700, "socket directory must be 0700");
    let sock_mode = fs::symlink_metadata(&socket_path)
        .expect("stat socket")
        .permissions()
        .mode()
        & 0o777;
    assert_eq!(sock_mode, 0o600, "socket file must be 0600");

    // 1. ravel status --json
    let status_out = run_ravel(&ravel, &runtime_dir, &config_path, &["status", "--json"]);
    assert!(
        status_out.status.success(),
        "status failed: {}",
        String::from_utf8_lossy(&status_out.stderr)
    );
    let status_json: serde_json::Value =
        serde_json::from_slice(&status_out.stdout).expect("parse status json");
    assert_eq!(status_json["ok"], true);
    assert_eq!(status_json["daemon_running"], true);
    assert_eq!(status_json["automation_enabled"], true);
    assert_eq!(status_json["active_tabs"], 0);
    assert_eq!(status_json["daemon_pid"], daemon.pid());

    // 2. ravel open <local http url> --json
    let open_out = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &["open", &http_url, "--json"],
    );
    assert!(
        open_out.status.success(),
        "open failed: {}",
        String::from_utf8_lossy(&open_out.stderr)
    );
    let open_json: serde_json::Value =
        serde_json::from_slice(&open_out.stdout).expect("parse open json");
    assert_eq!(open_json["tab_id"], "tab_1");
    assert_eq!(open_json["title"], "Ravel Local Test");
    assert_eq!(open_json["mode"], "offscreen");

    // 3. ravel tabs --json
    let tabs_out = run_ravel(&ravel, &runtime_dir, &config_path, &["tabs", "--json"]);
    assert!(tabs_out.status.success());
    let tabs_json: serde_json::Value =
        serde_json::from_slice(&tabs_out.stdout).expect("parse tabs json");
    assert_eq!(tabs_json["tabs"].as_array().unwrap().len(), 1);
    assert_eq!(tabs_json["tabs"][0]["tab_id"], "tab_1");

    // 4. ravel read --tab tab_1
    let read_out = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &["read", "--tab", "tab_1"],
    );
    assert!(
        read_out.status.success(),
        "read failed: {}",
        String::from_utf8_lossy(&read_out.stderr)
    );
    let markdown = String::from_utf8_lossy(&read_out.stdout);
    assert!(
        markdown.contains("# Composed for Linux"),
        "expected markdown heading, got: {markdown}"
    );
    assert!(
        markdown.contains("[Example](https://example.com/)"),
        "expected markdown link, got: {markdown}"
    );
    assert!(
        !markdown.contains("__ravel_hidden") && !markdown.contains("color: red"),
        "script/style content leaked into markdown: {markdown}"
    );

    // 5. ravel snapshot --tab tab_1 --json
    let snap_out = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &["snapshot", "--tab", "tab_1", "--json"],
    );
    assert!(
        snap_out.status.success(),
        "snapshot failed: {}",
        String::from_utf8_lossy(&snap_out.stderr)
    );
    let snap_json: serde_json::Value =
        serde_json::from_slice(&snap_out.stdout).expect("parse snapshot json");
    let elements = snap_json["elements"].as_array().expect("elements array");
    assert!(
        elements.iter().any(|e| e["ref"] == "@e1"),
        "expected @e1 ref in {elements:?}"
    );
    assert!(
        elements
            .iter()
            .any(|e| e["role"] == "button" && e["name"] == "Launch" && e["interactive"] == true),
        "expected Launch button in {elements:?}"
    );
    assert!(
        elements.iter().any(|e| {
            e["role"] == "link"
                && e["name"] == "Example"
                && e["href"] == "https://example.com/"
                && e["interactive"] == true
        }),
        "expected Example link in {elements:?}"
    );
    assert!(
        elements
            .iter()
            .any(|e| e["role"] == "textbox" && e["name"] == "Search" && e["interactive"] == true),
        "expected Search textbox in {elements:?}"
    );

    // Closed schemes are rejected before starting a renderer.
    for url in ["data:text/html,private", "file:///etc/hosts"] {
        for verb in ["snapshot", "open"] {
            let response = run_ravel(&ravel, &runtime_dir, &config_path, &[verb, url]);
            assert!(!response.status.success(), "{verb} accepted {url}");
        }
    }

    // 7. ravel close tab_1
    let close_out = run_ravel(&ravel, &runtime_dir, &config_path, &["close", "tab_1"]);
    assert!(close_out.status.success());
    assert!(String::from_utf8_lossy(&close_out.stdout).contains("closed tab_1"));

    // 7b. Visible tab lifecycle (under offscreen Qt platform so CI/headless works too).
    // A data: page is refused with a reason, since ravel-shell would quit instead of showing it.
    let data_open = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &[
            "open",
            "data:text/html,<title>Visible</title><p>Hello</p>",
            "--visible",
            "--json",
        ],
    );
    assert!(
        !data_open.status.success(),
        "visible data: open must be refused, got: {}",
        String::from_utf8_lossy(&data_open.stdout)
    );
    assert!(
        String::from_utf8_lossy(&data_open.stderr).contains("visible window")
            || String::from_utf8_lossy(&data_open.stdout).contains("visible window"),
        "expected the reason, got: {data_open:?}"
    );

    // So is a port no site can have.
    let port_open = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &["open", "http://127.0.0.1:99999/", "--visible", "--json"],
    );
    assert!(
        !port_open.status.success()
            && !String::from_utf8_lossy(&port_open.stdout).contains("opened"),
        "an impossible port must be refused, got: {port_open:?}"
    );

    let visible_url = format!("{http_url}visible");
    let vis_open = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &["open", &visible_url, "--visible", "--json"],
    );
    assert!(
        vis_open.status.success(),
        "visible open failed: {}",
        String::from_utf8_lossy(&vis_open.stderr)
    );
    let vis_json: serde_json::Value =
        serde_json::from_slice(&vis_open.stdout).expect("parse visible open json");
    assert_eq!(vis_json["tab_id"], "tab_2");
    assert_eq!(vis_json["mode"], "visible");

    // The window is really open once it asks our server for the page.
    let deadline = Instant::now() + Duration::from_secs(30);
    while visible_requests.load(Ordering::Acquire) == 0 && Instant::now() < deadline {
        thread::sleep(Duration::from_millis(20));
    }
    assert!(
        visible_requests.load(Ordering::Acquire) > 0,
        "the visible window never loaded {visible_url}"
    );

    let status_vis = run_ravel(&ravel, &runtime_dir, &config_path, &["status", "--json"]);
    assert!(status_vis.status.success());
    let status_vis_json: serde_json::Value =
        serde_json::from_slice(&status_vis.stdout).expect("parse status json");
    assert_eq!(status_vis_json["shell_connected"], true);

    let close_vis = run_ravel(&ravel, &runtime_dir, &config_path, &["close", "tab_2"]);
    assert!(close_vis.status.success());

    let tabs_after = run_ravel(&ravel, &runtime_dir, &config_path, &["tabs", "--json"]);
    assert!(tabs_after.status.success());
    let tabs_after_json: serde_json::Value =
        serde_json::from_slice(&tabs_after.stdout).expect("parse tabs after");
    assert_eq!(tabs_after_json["tabs"].as_array().unwrap().len(), 0);

    // 8. Shut down raveld via SIGTERM and verify socket cleanup + 0 orphaned helpers.
    let mut proc = daemon.take();
    unsafe {
        libc::kill(proc.id() as libc::pid_t, libc::SIGTERM);
    }
    let exit_status = proc.wait().expect("wait for raveld SIGTERM exit");
    assert!(
        exit_status.success(),
        "raveld must exit cleanly on SIGTERM, got {exit_status}"
    );
    assert!(
        !socket_path.exists(),
        "socket file must be removed after SIGTERM"
    );

    stop_http.store(true, Ordering::Release);
    let _ = http_thread.join();

    let left = leftover_browser_processes();
    assert!(
        left.is_empty(),
        "browser processes survived raveld: {left:?}"
    );
}

#[test]
fn folder_commands_forward_the_verified_cli_peer_and_never_retry() {
    use std::io::{BufRead, BufReader};
    use std::os::fd::{AsRawFd, FromRawFd};
    use std::os::unix::net::{UnixListener, UnixStream};
    let dir = tempfile::Builder::new()
        .permissions(fs::Permissions::from_mode(0o700))
        .tempdir()
        .unwrap();
    let runtime = dir.path();
    let config = runtime.join("config.toml");
    fs::write(&config, "[automation]\nenabled=true\n[automation.spaces.automation]\ntrust='read-only'\nallowed_domains=['example.com']\n[automation.spaces.personal]\ntrust='full-control'\nshared_only=true\n").unwrap();
    let _daemon = ChildCleanup::new(
        Command::new(raveld_bin())
            .env("XDG_RUNTIME_DIR", runtime)
            .arg("--config")
            .arg(&config)
            .spawn()
            .unwrap(),
    );
    wait_for_socket(&runtime.join("ravel/socket"), Duration::from_secs(5));
    let path = runtime.join("ravel/automation.sock");
    let listener = UnixListener::bind(&path).unwrap();
    fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
    let id = "a".repeat(32);
    let run = |args: &[&str]| run_ravel(&ravel_bin(), runtime, &config, args);
    let denied = run(&[
        "--json", "folder", "create", "Hidden", "--space", "personal",
    ]);
    assert!(!denied.status.success(), "{denied:?}");
    assert!(!run(&[
        "open",
        "https://wrong.example/",
        "--folder",
        &id,
        "--space",
        "automation"
    ])
    .status
    .success());
    for (args, expected) in [
        (vec!["folder", "create", "Head shavers"], "create_folder"),
        (vec!["folders"], "list_folders"),
        (vec!["finish-task", "--folder", &id], "finish_task"),
        (
            vec!["open", "https://example.com/", "--folder", &id],
            "open_folder_tab",
        ),
    ] {
        let cli = Command::new(ravel_bin())
            .env("XDG_RUNTIME_DIR", runtime)
            .arg("--config")
            .arg(&config)
            .arg("--json")
            .args(args)
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut poll = libc::pollfd {
            fd: listener.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        // SAFETY: the listening descriptor and single poll record are live.
        assert_eq!(unsafe { libc::poll(&mut poll, 1, 5000) }, 1);
        let (mut socket, _) = listener.accept().unwrap();
        let mut byte = 0_u8;
        let mut iov = libc::iovec {
            iov_base: std::ptr::from_mut(&mut byte).cast(),
            iov_len: 1,
        };
        let mut control = [0_usize; 4];
        // SAFETY: recvmsg supplies the one owned SCM_RIGHTS descriptor.
        let peer = unsafe {
            let mut msg: libc::msghdr = std::mem::zeroed();
            msg.msg_iov = &mut iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control.as_mut_ptr().cast();
            msg.msg_controllen = std::mem::size_of_val(&control);
            assert_eq!(
                libc::recvmsg(socket.as_raw_fd(), &mut msg, libc::MSG_CMSG_CLOEXEC),
                1
            );
            let h = libc::CMSG_FIRSTHDR(&msg);
            assert!(!h.is_null());
            assert_eq!((*h).cmsg_type, libc::SCM_RIGHTS);
            UnixStream::from_raw_fd(libc::CMSG_DATA(h).cast::<i32>().read_unaligned())
        };
        assert_eq!(byte, b'\t');
        let mut cred = libc::ucred {
            pid: 0,
            uid: 0,
            gid: 0,
        };
        let mut len = std::mem::size_of_val(&cred) as libc::socklen_t;
        // SAFETY: the size matches the writable credential record.
        assert_eq!(
            unsafe {
                libc::getsockopt(
                    peer.as_raw_fd(),
                    libc::SOL_SOCKET,
                    libc::SO_PEERCRED,
                    std::ptr::from_mut(&mut cred).cast(),
                    &mut len,
                )
            },
            0
        );
        assert_eq!(cred.pid as u32, cli.id());
        drop(peer);
        let mut line = String::new();
        BufReader::new(&socket).read_line(&mut line).unwrap();
        let req: serde_json::Value = serde_json::from_str(&line).unwrap();
        assert_eq!(req["parent_job"], true);
        assert_eq!(req["command"]["type"], expected);
        if expected == "finish_task" {
            assert_eq!(req["command"]["folder_id"], id);
        }
        if expected == "open_folder_tab" {
            assert_eq!(req["command"]["folder_id"], id);
            drop(socket);
            assert!(!cli.wait_with_output().unwrap().status.success());
        } else {
            writeln!(socket,"{}",serde_json::json!({"version":1,"id":req["id"],"result":{"status":"ok","payload":{"type":"agent","ok":true,"status":"ok","folder_id":id}}})).unwrap();
            let reply = cli.wait_with_output().unwrap();
            assert!(reply.status.success(), "{reply:?}");
            assert_eq!(
                serde_json::from_slice::<serde_json::Value>(&reply.stdout).unwrap()["folder_id"],
                id
            );
        }
    }
    listener.set_nonblocking(true).unwrap();
    assert_eq!(
        listener.accept().unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock
    );
}

#[test]
fn agent_mode_v1_forwards_verified_peer_never_replays_and_worker_refuses_private() {
    use std::io::{BufRead, BufReader};
    use std::os::fd::{AsRawFd, FromRawFd};
    use std::os::unix::net::{UnixListener, UnixStream};

    let dir = tempfile::tempdir().unwrap();
    let runtime = dir.path();
    fs::set_permissions(runtime, fs::Permissions::from_mode(0o700)).unwrap();
    let config = dir.path().join("config.toml");
    fs::write(
        &config,
        "[automation]\nenabled = true\n[automation.spaces.automation]\ntrust = \"full-control\"\nallow_auth = true\nallowed_domains = [\"example.com\"]\n",
    )
    .unwrap();
    let _daemon = ChildCleanup::new(
        Command::new(raveld_bin())
            .env("XDG_RUNTIME_DIR", runtime)
            .arg("--config")
            .arg(&config)
            .spawn()
            .unwrap(),
    );
    wait_for_socket(&runtime.join("ravel/socket"), Duration::from_secs(5));
    let path = runtime.join("ravel/automation.sock");
    let listener = UnixListener::bind(&path).unwrap();
    fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
    let read_id = "c".repeat(32);

    for (args, expected_op, drop_without_reply) in [
        (vec!["read", "--tab", "42", "--indexed"], "read", false),
        (
            vec!["read-batch", "--space", "automation", "--tab", "42"],
            "read_batch",
            false,
        ),
        (
            vec![
                "follow",
                "--tab",
                "42",
                "--read-id",
                read_id.as_str(),
                "--index",
                "1",
            ],
            "follow",
            false,
        ),
        (vec!["present", "--tab", "42"], "present", true),
    ] {
        let cli = Command::new(ravel_bin())
            .env("XDG_RUNTIME_DIR", runtime)
            .arg("--config")
            .arg(&config)
            .arg("--json")
            .args(args)
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut poll = libc::pollfd {
            fd: listener.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        assert_eq!(unsafe { libc::poll(&mut poll, 1, 5000) }, 1);
        let (mut socket, _) = listener.accept().unwrap();
        let mut byte = 0_u8;
        let mut iov = libc::iovec {
            iov_base: std::ptr::from_mut(&mut byte).cast(),
            iov_len: 1,
        };
        let mut control = [0_usize; 4];
        let peer = unsafe {
            let mut msg: libc::msghdr = std::mem::zeroed();
            msg.msg_iov = &mut iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control.as_mut_ptr().cast();
            msg.msg_controllen = std::mem::size_of_val(&control);
            assert_eq!(
                libc::recvmsg(socket.as_raw_fd(), &mut msg, libc::MSG_CMSG_CLOEXEC),
                1
            );
            let h = libc::CMSG_FIRSTHDR(&msg);
            assert!(!h.is_null());
            assert_eq!((*h).cmsg_type, libc::SCM_RIGHTS);
            UnixStream::from_raw_fd(libc::CMSG_DATA(h).cast::<i32>().read_unaligned())
        };
        let mut cred = libc::ucred {
            pid: 0,
            uid: 0,
            gid: 0,
        };
        let mut len = std::mem::size_of_val(&cred) as libc::socklen_t;
        assert_eq!(
            unsafe {
                libc::getsockopt(
                    peer.as_raw_fd(),
                    libc::SOL_SOCKET,
                    libc::SO_PEERCRED,
                    std::ptr::from_mut(&mut cred).cast(),
                    &mut len,
                )
            },
            0
        );
        assert_eq!(cred.pid as u32, cli.id());
        drop(peer);
        let mut line = String::new();
        BufReader::new(&socket).read_line(&mut line).unwrap();
        let req: serde_json::Value = serde_json::from_str(&line).unwrap();
        assert_eq!(req["parent_job"], true);
        assert_eq!(req["command"]["type"], "agent_mode_v1");
        assert_eq!(req["command"]["operation"], expected_op);
        if drop_without_reply {
            drop(socket);
            let out = cli.wait_with_output().unwrap();
            assert!(!out.status.success(), "dropped present must not succeed");
        } else {
            writeln!(
                socket,
                "{}",
                serde_json::json!({"version":1,"id":req["id"],"result":{"status":"ok","payload":{"type":"agent_mode_v1","ok":true,"status":"ok","operation":expected_op}}})
            )
            .unwrap();
            let reply = cli.wait_with_output().unwrap();
            assert!(reply.status.success(), "{reply:?}");
            assert_eq!(
                serde_json::from_slice::<serde_json::Value>(&reply.stdout).unwrap()["operation"],
                expected_op
            );
        }
    }
    listener.set_nonblocking(true).unwrap();
    assert_eq!(
        listener.accept().unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock,
        "transport drop on present must never replay directly to automation.sock"
    );

    // Signed-out worker refuses private/HTTP URLs, non-443 ports, and Visual mode without touching profiles.
    for payload in [
        r#"{"url":"http://127.0.0.1/secret","limit":4096,"mode":"lightweight"}"#,
        r#"{"url":"https://example.com:8443/probe","limit":4096,"mode":"lightweight"}"#,
        r#"{"url":"https://example.com/","limit":4096,"mode":"visual"}"#,
    ] {
        let mut child = Command::new(raveld_bin())
            .arg("--signed-out-worker")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        child
            .stdin
            .take()
            .unwrap()
            .write_all(format!("{payload}\n").as_bytes())
            .unwrap();
        let output = child.wait_with_output().unwrap();
        let reply: serde_json::Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(reply["ok"], false, "{reply}");
    }
}

#[test]
fn sec06_all_automation_commands_forward_verified_peer_proof() {
    use std::io::{BufRead, BufReader};
    use std::os::fd::{AsRawFd, FromRawFd};
    use std::os::unix::net::{UnixListener, UnixStream};

    let dir = tempfile::Builder::new()
        .permissions(fs::Permissions::from_mode(0o700))
        .tempdir()
        .unwrap();
    let runtime = dir.path();
    let config = runtime.join("config.toml");
    fs::write(
        &config,
        "[automation]\nenabled=true\n[automation.spaces.automation]\ntrust='full-control'\nallowed_domains=['example.com']\n",
    )
    .unwrap();
    let _daemon = ChildCleanup::new(
        Command::new(raveld_bin())
            .env("XDG_RUNTIME_DIR", runtime)
            .arg("--config")
            .arg(&config)
            .spawn()
            .unwrap(),
    );
    wait_for_socket(&runtime.join("ravel/socket"), Duration::from_secs(5));
    let path = runtime.join("ravel/automation.sock");
    let listener = UnixListener::bind(&path).unwrap();
    fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();

    for (args, expected) in [
        (vec!["close-tab", "--tab", "7"], "close_tab"),
        (vec!["leave-for-user", "--tab", "7"], "leave_for_user"),
        (vec!["console", "--tab", "7"], "console"),
        (vec!["crashes"], "crashes"),
    ] {
        let cli = Command::new(ravel_bin())
            .env("XDG_RUNTIME_DIR", runtime)
            .arg("--config")
            .arg(&config)
            .arg("--json")
            .args(args)
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut poll = libc::pollfd {
            fd: listener.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        // SAFETY: the listening descriptor and single poll record are live.
        assert_eq!(unsafe { libc::poll(&mut poll, 1, 5000) }, 1);
        let (mut socket, _) = listener.accept().unwrap();
        let mut byte = 0_u8;
        let mut iov = libc::iovec {
            iov_base: std::ptr::from_mut(&mut byte).cast(),
            iov_len: 1,
        };
        let mut control = [0_usize; 4];
        // SAFETY: recvmsg supplies the one owned SCM_RIGHTS descriptor.
        let peer = unsafe {
            let mut msg: libc::msghdr = std::mem::zeroed();
            msg.msg_iov = &mut iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control.as_mut_ptr().cast();
            msg.msg_controllen = std::mem::size_of_val(&control);
            assert_eq!(
                libc::recvmsg(socket.as_raw_fd(), &mut msg, libc::MSG_CMSG_CLOEXEC),
                1
            );
            let h = libc::CMSG_FIRSTHDR(&msg);
            assert!(!h.is_null(), "missing SCM_RIGHTS proof for {expected}");
            assert_eq!((*h).cmsg_type, libc::SCM_RIGHTS);
            UnixStream::from_raw_fd(libc::CMSG_DATA(h).cast::<i32>().read_unaligned())
        };
        assert_eq!(byte, b'\t');
        let mut cred = libc::ucred {
            pid: 0,
            uid: 0,
            gid: 0,
        };
        let mut len = std::mem::size_of_val(&cred) as libc::socklen_t;
        // SAFETY: the size matches the writable credential record.
        assert_eq!(
            unsafe {
                libc::getsockopt(
                    peer.as_raw_fd(),
                    libc::SOL_SOCKET,
                    libc::SO_PEERCRED,
                    std::ptr::from_mut(&mut cred).cast(),
                    &mut len,
                )
            },
            0
        );
        assert_eq!(cred.pid as u32, cli.id());
        drop(peer);
        let mut line = String::new();
        BufReader::new(&socket).read_line(&mut line).unwrap();
        let req: serde_json::Value = serde_json::from_str(&line).unwrap();
        assert_eq!(req["parent_job"], true, "missing parent_job for {expected}");
        assert_eq!(req["command"]["type"], expected);
        writeln!(
            socket,
            "{}",
            serde_json::json!({"version":1,"id":req["id"],"result":{"status":"ok","payload":{"type":"agent","ok":true,"status":"ok"}}})
        )
        .unwrap();
        let reply = cli.wait_with_output().unwrap();
        assert!(reply.status.success(), "{expected}: {reply:?}");
    }
}
