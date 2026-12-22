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

fn count_running_ladybird_helpers() -> usize {
    let Ok(entries) = fs::read_dir("/proc") else {
        return 0;
    };
    let my_uid = unsafe { libc::geteuid() };
    let mut count = 0;

    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(pid_str) = name.to_str() else {
            continue;
        };
        if !pid_str.bytes().all(|b| b.is_ascii_digit()) {
            continue;
        }
        let proc_dir = entry.path();
        if let Ok(meta) = fs::metadata(&proc_dir) {
            use std::os::unix::fs::MetadataExt;
            if meta.uid() != my_uid {
                continue;
            }
        }
        if let Ok(comm) = fs::read_to_string(proc_dir.join("comm")) {
            let comm = comm.trim();
            if comm.starts_with("ladybird-") || comm == "WebContent" || comm == "RequestServer" {
                count += 1;
            }
        }
    }
    count
}

#[test]
fn kill_switch_process_binds_no_socket() {
    let dir = tempfile::tempdir().expect("tempdir");
    let runtime_dir = dir.path().join("runtime");
    fs::create_dir(&runtime_dir).expect("mkdir runtime");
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
        .env("RAVEL_SHELL_BIN", &mock_shell)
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
            let alive = unsafe { libc::kill(stuck_pid, 0) } == 0;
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

fn count_running_ravel_shells() -> usize {
    let Ok(entries) = fs::read_dir("/proc") else {
        return 0;
    };
    let my_uid = unsafe { libc::geteuid() };
    let mut count = 0;

    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(pid_str) = name.to_str() else {
            continue;
        };
        if !pid_str.bytes().all(|b| b.is_ascii_digit()) {
            continue;
        }
        let proc_dir = entry.path();
        if let Ok(meta) = fs::metadata(&proc_dir) {
            use std::os::unix::fs::MetadataExt;
            if meta.uid() != my_uid {
                continue;
            }
        }
        if let Ok(comm) = fs::read_to_string(proc_dir.join("comm")) {
            if comm.trim() == "ravel-shell" {
                count += 1;
            }
        }
    }
    count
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

    let helpers_before = count_running_ladybird_helpers();
    let shells_before = count_running_ravel_shells();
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

    // Give the kernel a short moment to finalize reaping before inspecting /proc.
    thread::sleep(Duration::from_millis(150));
    let helpers_after = count_running_ladybird_helpers();
    let shells_after = count_running_ravel_shells();
    assert!(
        shells_after <= shells_before,
        "orphaned ravel-shell process survived mid-request SIGTERM (before={shells_before}, after={shells_after})"
    );
    assert!(
        helpers_after <= helpers_before,
        "orphaned ladybird-* helper survived mid-request SIGTERM (before={helpers_before}, after={helpers_after})"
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

    let helpers_before = count_running_ladybird_helpers();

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

    // 6. Direct data: URL snapshot human-readable formatting
    let data_snap_out = run_ravel(
        &ravel,
        &runtime_dir,
        &config_path,
        &[
            "snapshot",
            "data:text/html,<title>Snap</title><button>Launch</button><a%20href=\"https://example.com\">Docs</a><input%20placeholder=\"Search\">",
        ],
    );
    assert!(data_snap_out.status.success());
    let snap_text = String::from_utf8_lossy(&data_snap_out.stdout);
    assert!(
        snap_text.contains("@e1 [button] \"Launch\""),
        "got: {snap_text}"
    );
    assert!(
        snap_text.contains("@e2 [link] \"Docs\" (https://example.com/)"),
        "got: {snap_text}"
    );
    assert!(
        snap_text.contains("@e3 [textbox] \"Search\""),
        "got: {snap_text}"
    );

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

    // Give kernel a brief moment to reap any exiting helper processes.
    thread::sleep(Duration::from_millis(100));
    let helpers_after = count_running_ladybird_helpers();
    assert!(
        helpers_after <= helpers_before,
        "orphaned ladybird-* helpers detected (before={helpers_before}, after={helpers_after})"
    );
}
