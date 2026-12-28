pub mod egress;
pub mod engine;
pub mod server;

use clap::{Parser, Subcommand};
use engine::{ShellEngineBridge, DEFAULT_ENGINE_TIMEOUT};
use ravel_ipc::{
    resolve_config_path, resolve_socket_path, ConfigError, ConfigSource, LoadedConfig, PathError,
    RavelConfig,
};
use server::{DaemonServer, DaemonServerOptions, ServerError};
use std::path::PathBuf;
use std::sync::Arc;
use std::time::Duration;
use thiserror::Error;

/// Command-line interface for the Ravel core daemon (`raveld`).
#[derive(Debug, Clone, Parser, PartialEq, Eq)]
#[command(
    name = "raveld",
    version,
    about = "Ravel core browser daemon (state, lifecycle, and opt-in local IPC)"
)]
pub struct DaemonArgs {
    /// Override path to `config.toml` (defaults to ~/.config/ravel/config.toml).
    #[arg(long, global = true, value_name = "PATH")]
    pub config: Option<PathBuf>,

    /// Override path to the local Unix socket (defaults to $XDG_RUNTIME_DIR/ravel/socket).
    #[arg(long, global = true, value_name = "PATH")]
    pub socket: Option<PathBuf>,

    /// Override path to the `ravel-shell` binary.
    #[arg(long, global = true, value_name = "PATH")]
    pub shell_bin: Option<PathBuf>,

    /// One-off opt-in to enable the local automation Unix socket for this run
    /// even when `automation.enabled = false` in config.toml.
    #[arg(long, global = true)]
    pub enable_automation: bool,

    /// Subprocess timeout in seconds for headless `ravel-shell` operations.
    #[arg(long, global = true, value_name = "SECONDS")]
    pub engine_timeout_secs: Option<u64>,

    /// Load and validate configuration, print a summary, and exit.
    #[arg(long, conflicts_with = "print_socket_path")]
    pub check_config: bool,

    /// Print the resolved local Unix socket path ($XDG_RUNTIME_DIR/ravel/socket) and exit.
    #[arg(long, conflicts_with = "check_config")]
    pub print_socket_path: bool,

    #[command(subcommand)]
    pub command: Option<DaemonCommand>,
}

/// Optional subcommands for `raveld` (running without a subcommand defaults to `run`).
#[derive(Debug, Clone, Subcommand, PartialEq, Eq)]
pub enum DaemonCommand {
    /// Start the `raveld` daemon and bind the local Unix socket when automation is enabled.
    Run,
}

/// Errors returned by `raveld` startup or one-shot inspection commands.
#[derive(Debug, Error)]
pub enum DaemonError {
    #[error(transparent)]
    Path(#[from] PathError),
    #[error(transparent)]
    Config(#[from] ConfigError),
    #[error(transparent)]
    Server(#[from] ServerError),
}

/// Loads configuration strictly from an explicit override or the default XDG config path.
///
/// Used by `--check-config` to catch unknown sections, unknown fields, and typos.
pub fn load_config(override_path: Option<PathBuf>) -> Result<LoadedConfig, DaemonError> {
    let path = match override_path {
        Some(custom) => custom,
        None => resolve_config_path()?,
    };
    Ok(RavelConfig::load_from_path(&path)?)
}

/// Loads configuration forward-compatibly for runtime daemon execution.
///
/// Unknown sections/fields are ignored and reported in [`LoadedConfig::warnings`].
pub fn load_config_compat(override_path: Option<PathBuf>) -> Result<LoadedConfig, DaemonError> {
    let path = match override_path {
        Some(custom) => custom,
        None => resolve_config_path()?,
    };
    Ok(RavelConfig::load_from_path_compat(&path)?)
}

/// Executes `raveld` according to parsed [`DaemonArgs`] and returns status output text.
pub fn run(args: DaemonArgs) -> Result<String, DaemonError> {
    if args.print_socket_path {
        let socket_path = match args.socket {
            Some(path) => path,
            None => resolve_socket_path()?,
        };
        return Ok(socket_path.display().to_string());
    }

    if args.check_config {
        let loaded = load_config(args.config)?;
        let socket_display = match args.socket.or_else(|| resolve_socket_path().ok()) {
            Some(path) => path.display().to_string(),
            None => "<unset: XDG_RUNTIME_DIR not set or invalid>".to_owned(),
        };
        return Ok(format_config_summary(&loaded, &socket_display));
    }

    let loaded = load_config_compat(args.config)?;
    if let Some(warning) = loaded.warning_message() {
        eprintln!("raveld: {warning}");
    }

    let automation_enabled = loaded.config.automation.enabled || args.enable_automation;
    if !automation_enabled {
        return Ok(format!(
            "raveld {} — local automation is disabled by default (automation.enabled = false in {}).\nNo Unix socket was created or bound.\nTo opt in, set `enabled = true` under `[automation]` in {} or start with `raveld --enable-automation`.",
            ravel_ipc::build_version(),
            loaded.path.display(),
            loaded.path.display(),
        ));
    }

    let socket_path = match args.socket {
        Some(path) => path,
        None => resolve_socket_path()?,
    };

    let timeout = args
        .engine_timeout_secs
        .map(Duration::from_secs)
        .unwrap_or(DEFAULT_ENGINE_TIMEOUT);
    let engine = Arc::new(ShellEngineBridge::new(args.shell_bin, timeout));

    let server = DaemonServer::bind(
        socket_path.clone(),
        loaded.config,
        engine,
        DaemonServerOptions {
            config_path: Some(loaded.path),
            cli_enable_automation: args.enable_automation,
            install_signals: true,
            ..Default::default()
        },
    )?;
    eprintln!(
        "raveld {} listening on {} (pid={}, press Ctrl-C or send SIGTERM to stop)",
        ravel_ipc::build_version(),
        server.socket_path().display(),
        std::process::id()
    );
    server.run()?;

    Ok(format!(
        "raveld {} shut down cleanly (removed {})",
        ravel_ipc::build_version(),
        socket_path.display()
    ))
}

fn format_config_summary(loaded: &LoadedConfig, socket_display: &str) -> String {
    let source = match loaded.source {
        ConfigSource::File => "file",
        ConfigSource::Defaults => "defaults (file not found)",
    };
    format!(
        "config: ok\nsource: {source}\npath: {}\nchrome.mode: {:?}\nappearance.app_icon: {} (desktop: {})\nworkspaces.default_workspace: {}\nautomation.enabled: {}\nautomation.automation_space_enabled: {}\nautomation.default_trust: {:?}\nautomation.allow_agent_auth: {}\nsocket_path: {socket_display}",
        loaded.path.display(),
        loaded.config.chrome.mode,
        loaded.config.appearance.app_icon.as_str(),
        if loaded.config.appearance.app_icon_desktop {
            "on"
        } else {
            "off"
        },
        loaded.config.workspaces.default_workspace,
        loaded.config.automation.enabled,
        loaded.config.automation.automation_space_enabled,
        loaded.config.automation.default_trust,
        loaded.config.automation.allow_agent_auth,
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::engine::{
        EngineBridge, EngineError, HeadlessCheckOutput, HeadlessReadOutput, HeadlessSnapshotOutput,
        VisibleProcess,
    };
    use crate::server::SocketTarget;
    use ravel_ipc::{
        read_bounded_line, write_ndjson_frame, CloseTabRequest, Command, ErrorCode, OpenRequest,
        ReadRequest, RequestEnvelope, ResponseEnvelope, ResponsePayload, ResponseResult,
        SnapshotElement, SnapshotRequest, TabMode, MAX_FRAME_BYTES, PROTOCOL_VERSION,
    };
    use std::fs;
    use std::io::{BufReader, BufWriter};
    use std::os::unix::fs::PermissionsExt;
    use std::os::unix::net::{UnixListener, UnixStream};
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::mpsc;
    use std::thread;

    fn enabled_options() -> DaemonServerOptions {
        DaemonServerOptions {
            cli_enable_automation: true,
            ..Default::default()
        }
    }

    struct FakeEngine;

    impl EngineBridge for FakeEngine {
        fn headless_check(&self, url: &str) -> Result<HeadlessCheckOutput, EngineError> {
            Ok(HeadlessCheckOutput {
                url: url.to_owned(),
                title: "Fake Title".to_owned(),
                text: "Hello".to_owned(),
            })
        }

        fn headless_read(&self, url: &str) -> Result<HeadlessReadOutput, EngineError> {
            Ok(HeadlessReadOutput {
                url: url.to_owned(),
                title: "Fake Doc".to_owned(),
                markdown: "# Fake Doc\n\nBody text.".to_owned(),
            })
        }

        fn headless_snapshot(&self, url: &str) -> Result<HeadlessSnapshotOutput, EngineError> {
            Ok(HeadlessSnapshotOutput {
                url: url.to_owned(),
                title: "Fake Snap".to_owned(),
                elements: vec![
                    SnapshotElement {
                        ref_id: "@e1".to_owned(),
                        role: "button".to_owned(),
                        tag: "button".to_owned(),
                        name: "Go".to_owned(),
                        href: None,
                        value: None,
                        interactive: true,
                    },
                    SnapshotElement {
                        ref_id: "@e2".to_owned(),
                        role: "heading".to_owned(),
                        tag: "h1".to_owned(),
                        name: "Title".to_owned(),
                        href: None,
                        value: None,
                        interactive: false,
                    },
                ],
            })
        }

        fn spawn_visible(&self, _url: &str) -> Result<VisibleProcess, EngineError> {
            Err(EngineError::Execution(
                "visible spawn not used in FakeEngine".to_owned(),
            ))
        }

        /// Offline resolver stub: every name is public except `loopback.example.com`
        /// (a 127.0.0.1.nip.io-style name that resolves to loopback).
        fn egress_policy(&self) -> crate::egress::EgressPolicy {
            crate::egress::EgressPolicy::with_resolver(Arc::new(|host: &str, _port: u16| {
                Ok(vec![if host == "loopback.example.com" {
                    "127.0.0.1".parse().expect("ip")
                } else {
                    "93.184.216.34".parse().expect("ip")
                }])
            }))
        }
    }

    /// RAV-209: `ravel-shell` refuses data:, file: and about: addresses and quits, so raveld
    /// must refuse them for a visible window instead of saying one opened.
    #[test]
    fn visible_open_refuses_addresses_the_shell_refuses() {
        let dir = tempfile::tempdir().expect("tempdir");
        let socket_path = dir.path().join("ravel").join("socket");
        let server = DaemonServer::bind(
            socket_path.clone(),
            RavelConfig::default(),
            Arc::new(FakeEngine),
            enabled_options(),
        )
        .expect("bind server");
        let shutdown = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("server run"));
        let open_visible = |url: &str| {
            send_ipc(
                &socket_path,
                &RequestEnvelope::new(
                    1,
                    Command::Open(OpenRequest {
                        url: url.to_owned(),
                        mode: TabMode::Visible,
                        workspace: None,
                    }),
                ),
            )
        };

        for url in [
            "data:text/html,<p>Hi</p>",
            "file:///etc/hosts",
            "about:blank",
        ] {
            match open_visible(url).result {
                ResponseResult::Error { code, message, .. } => {
                    assert_eq!(code, ErrorCode::InvalidUrl, "{url}: {message}");
                    assert!(message.contains("visible window"), "{url}: {message}");
                }
                other => panic!("{url} must be refused, got {other:?}"),
            }
        }
        // RAV-230: and ports no site can have.
        for url in ["http://example.com:99999/", "http://127.0.0.1:0/"] {
            match open_visible(url).result {
                ResponseResult::Error { code, message, .. } => {
                    assert_eq!(code, ErrorCode::InvalidUrl, "{url}: {message}");
                    assert!(message.contains("1 to 65535"), "{url}: {message}");
                }
                other => panic!("{url} must be refused, got {other:?}"),
            }
        }
        // An https:// address gets as far as the engine (FakeEngine has no window to open).
        match open_visible("https://example.com").result {
            ResponseResult::Error { code, message, .. } => {
                assert_ne!(code, ErrorCode::InvalidUrl, "{message}");
            }
            other => panic!("FakeEngine opens no window, got {other:?}"),
        }

        shutdown.trigger();
        handle.join().expect("join server");
    }

    /// RAV-49 fix 3: an anonymous (no Space) read through raveld gets the same public-web
    /// guard as Space public reads: private, local, file:, data: and DNS-to-loopback targets
    /// are refused before the engine starts, with the rule in the message.
    #[test]
    fn anonymous_read_refuses_private_targets_before_the_engine_runs() {
        struct MustNotRun;
        impl EngineBridge for MustNotRun {
            fn headless_check(&self, url: &str) -> Result<HeadlessCheckOutput, EngineError> {
                panic!("engine must not run for {url}");
            }
            fn headless_read(&self, url: &str) -> Result<HeadlessReadOutput, EngineError> {
                panic!("engine must not run for {url}");
            }
            fn headless_snapshot(&self, url: &str) -> Result<HeadlessSnapshotOutput, EngineError> {
                panic!("engine must not run for {url}");
            }
            fn spawn_visible(&self, url: &str) -> Result<VisibleProcess, EngineError> {
                panic!("engine must not run for {url}");
            }
            fn egress_policy(&self) -> crate::egress::EgressPolicy {
                FakeEngine.egress_policy()
            }
        }

        let dir = tempfile::tempdir().expect("tempdir");
        let socket_path = dir.path().join("ravel").join("socket");
        let server = DaemonServer::bind(
            socket_path.clone(),
            RavelConfig::default(),
            Arc::new(MustNotRun),
            enabled_options(),
        )
        .expect("bind server");
        let shutdown = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("server run"));

        for (i, url) in [
            "http://127.0.0.1/",
            "http://127.0.0.1:11434/api/tags",
            "http://localhost:3000/",
            "http://192.168.1.1/",
            "http://169.254.169.254/latest/meta-data/",
            "http://2130706433/",
            "https://loopback.example.com/",
            "file:///etc/passwd",
            "data:text/html,<img src=http://127.0.0.1/>",
        ]
        .into_iter()
        .enumerate()
        {
            let resp = send_ipc(
                &socket_path,
                &RequestEnvelope::new(
                    100 + i as u64,
                    Command::Read(ReadRequest {
                        url: Some(url.to_owned()),
                        ..Default::default()
                    }),
                ),
            );
            match resp.result {
                ResponseResult::Error { code, message } => {
                    assert_eq!(
                        code,
                        ravel_ipc::ErrorCode::DomainNotAllowed,
                        "{url}: {message}"
                    );
                    assert!(
                        message.contains("always blocked"),
                        "{url}: message must state the rule: {message}"
                    );
                }
                other => panic!("{url} must be refused, got {other:?}"),
            }
        }

        shutdown.trigger();
        handle.join().expect("server thread");
    }

    /// RAV-57 L1: 40 idle connections that each sent one byte don't lock a real client out.
    #[test]
    fn idle_connection_flood_does_not_lock_out_a_real_client() {
        use std::io::Write;
        let dir = tempfile::tempdir().expect("tempdir");
        let socket_path = dir.path().join("ravel").join("socket");
        let server = DaemonServer::bind(
            socket_path.clone(),
            RavelConfig::default(),
            Arc::new(FakeEngine),
            enabled_options(),
        )
        .expect("bind server");
        let shutdown = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("server run"));

        let mut held = Vec::new();
        for _ in 0..40 {
            let mut s = UnixStream::connect(&socket_path).expect("connect idle client");
            s.write_all(b"{").expect("send one byte");
            held.push(s);
        }
        thread::sleep(std::time::Duration::from_millis(300));
        let t0 = std::time::Instant::now();
        let pong = send_ipc(&socket_path, &RequestEnvelope::new(1, Command::Ping));
        assert!(
            matches!(pong.result, ResponseResult::Ok { .. }),
            "ping during the flood: {pong:?}"
        );
        assert!(
            t0.elapsed() < std::time::Duration::from_secs(5),
            "ping took {:?}",
            t0.elapsed()
        );

        drop(held);
        shutdown.trigger();
        handle.join().expect("server thread");
    }

    fn send_ipc(socket: &std::path::Path, req: &RequestEnvelope) -> ResponseEnvelope {
        let stream = UnixStream::connect(socket).expect("connect to daemon socket");
        let mut writer = BufWriter::new(stream.try_clone().expect("clone stream"));
        let mut reader = BufReader::new(stream);
        write_ndjson_frame(&mut writer, req, MAX_FRAME_BYTES).expect("write request");
        let line = read_bounded_line(&mut reader, MAX_FRAME_BYTES)
            .expect("read response")
            .expect("non-empty response");
        serde_json::from_str(&line).expect("parse response")
    }

    struct MockIpcServer {
        path: PathBuf,
        hits: Arc<AtomicUsize>,
        stop: mpsc::Sender<()>,
        worker: thread::JoinHandle<()>,
    }

    impl MockIpcServer {
        fn bind(
            path: PathBuf,
            respond: impl Fn(RequestEnvelope) -> ResponseEnvelope + Send + 'static,
        ) -> Self {
            let parent = path.parent().expect("mock socket directory");
            fs::create_dir_all(parent).expect("create mock socket directory");
            fs::set_permissions(parent, fs::Permissions::from_mode(0o700)).expect("chmod 0700");
            let listener = UnixListener::bind(&path).expect("bind mock socket");
            fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).expect("chmod 0600");
            listener.set_nonblocking(true).expect("nonblocking");

            let hits = Arc::new(AtomicUsize::new(0));
            let accepted = Arc::clone(&hits);
            // Dropping the sender also stops the worker if the test panics.
            let (stop, stopped) = mpsc::channel();
            let worker = thread::spawn(move || loop {
                match listener.accept() {
                    Ok((stream, _)) => {
                        accepted.fetch_add(1, Ordering::SeqCst);
                        stream
                            .set_read_timeout(Some(Duration::from_secs(2)))
                            .expect("read timeout");
                        let line = read_bounded_line(&mut BufReader::new(&stream), MAX_FRAME_BYTES)
                            .expect("read request")
                            .expect("non-empty request");
                        let req = serde_json::from_str(&line).expect("parse request");
                        write_ndjson_frame(
                            &mut BufWriter::new(stream),
                            &respond(req),
                            MAX_FRAME_BYTES,
                        )
                        .expect("write response");
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        if stopped.recv_timeout(Duration::from_millis(5))
                            != Err(mpsc::RecvTimeoutError::Timeout)
                        {
                            break;
                        }
                    }
                    Err(e) => panic!("mock accept error: {e}"),
                }
            });
            Self {
                path,
                hits,
                stop,
                worker,
            }
        }

        fn hits(&self) -> usize {
            self.hits.load(Ordering::SeqCst)
        }

        fn finish(self) {
            drop(self.stop);
            self.worker.join().expect("join mock server");
            fs::remove_file(self.path).expect("remove mock socket");
        }
    }

    fn leave_for_user_payload(lf: ravel_ipc::LeaveForUserRequest) -> ResponsePayload {
        use ravel_ipc::AgentResponse;
        ResponsePayload::Agent(Box::new(AgentResponse {
            ok: true,
            status: "ok".to_owned(),
            tab_id: lf.tab_id.parse::<i64>().ok(),
            space: Some("Automation".to_owned()),
            left_for_user: Some(true),
            left_by: lf.agent_name,
            lifecycle_state: Some("discarded".to_owned()),
            is_loaded: Some(false),
            ..AgentResponse::default()
        }))
    }

    #[test]
    fn parses_cli_flags() {
        let check = DaemonArgs::try_parse_from(["raveld", "--check-config"]).expect("parse check");
        assert!(check.check_config);
        assert!(!check.print_socket_path);

        let socket =
            DaemonArgs::try_parse_from(["raveld", "--print-socket-path"]).expect("parse socket");
        assert!(socket.print_socket_path);
        assert!(!socket.check_config);

        let run_cmd = DaemonArgs::try_parse_from(["raveld", "run", "--enable-automation"])
            .expect("parse run");
        assert_eq!(run_cmd.command, Some(DaemonCommand::Run));
        assert!(run_cmd.enable_automation);
    }

    #[test]
    fn kill_switch_prevents_binding_socket_when_automation_disabled() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing_cfg = dir.path().join("config.toml");
        let socket_path = dir.path().join("ravel").join("socket");

        let output = run(DaemonArgs {
            config: Some(missing_cfg),
            socket: Some(socket_path.clone()),
            shell_bin: None,
            enable_automation: false,
            engine_timeout_secs: None,
            check_config: false,
            print_socket_path: false,
            command: Some(DaemonCommand::Run),
        })
        .expect("should exit cleanly with kill switch message");

        assert!(output.contains("automation.enabled = false"));
        assert!(!socket_path.exists(), "socket must not be created");
        assert!(
            !socket_path.parent().unwrap().exists(),
            "socket directory must not be created when disabled"
        );
    }

    #[test]
    fn check_config_uses_safe_defaults_for_missing_file() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing = dir.path().join("config.toml");

        let output = run(DaemonArgs {
            config: Some(missing),
            socket: None,
            shell_bin: None,
            enable_automation: false,
            engine_timeout_secs: None,
            check_config: true,
            print_socket_path: false,
            command: None,
        })
        .expect("check-config should succeed on missing file");

        assert!(output.contains("config: ok"));
        assert!(output.contains("defaults (file not found)"));
        assert!(output.contains("automation.enabled: false"));
        assert!(output.contains("automation.automation_space_enabled: true"));
    }

    #[test]
    fn check_config_reads_custom_file() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(
            &path,
            r#"
            [workspaces]
            default_workspace = "Personal"

            [automation]
            enabled = true
            automation_space_enabled = false
            "#,
        )
        .expect("write config");

        let output = run(DaemonArgs {
            config: Some(path),
            socket: None,
            shell_bin: None,
            enable_automation: false,
            engine_timeout_secs: None,
            check_config: true,
            print_socket_path: false,
            command: None,
        })
        .expect("check-config should parse custom file");

        assert!(output.contains("source: file"));
        assert!(output.contains("workspaces.default_workspace: Personal"));
        assert!(output.contains("automation.enabled: true"));
        assert!(output.contains("automation.automation_space_enabled: false"));
    }

    #[test]
    fn check_config_fails_on_invalid_toml() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(&path, "[automation\nenabled = true").expect("write invalid toml");

        let err = run(DaemonArgs {
            config: Some(path),
            socket: None,
            shell_bin: None,
            enable_automation: false,
            engine_timeout_secs: None,
            check_config: true,
            print_socket_path: false,
            command: None,
        })
        .expect_err("invalid TOML must fail");

        assert!(matches!(err, DaemonError::Config(ConfigError::Parse(_))));
    }

    #[test]
    fn socket_server_enforces_permissions_and_handles_tabs() {
        let dir = tempfile::tempdir().expect("tempdir");
        let socket_path = dir.path().join("ravel").join("socket");

        let server = DaemonServer::bind(
            socket_path.clone(),
            RavelConfig::default(),
            Arc::new(FakeEngine),
            enabled_options(),
        )
        .expect("bind server");
        let shutdown = server.shutdown_handle();

        // Verify strict 0700 parent dir and 0600 socket permissions.
        let dir_meta = fs::symlink_metadata(socket_path.parent().unwrap()).expect("stat dir");
        assert_eq!(dir_meta.permissions().mode() & 0o777, 0o700);
        let sock_meta = fs::symlink_metadata(&socket_path).expect("stat socket");
        assert_eq!(sock_meta.permissions().mode() & 0o777, 0o600);

        // Verify binding a second server refuses to clobber the live daemon.
        let dup_err = DaemonServer::bind(
            socket_path.clone(),
            RavelConfig::default(),
            Arc::new(FakeEngine),
            enabled_options(),
        )
        .err()
        .expect("second bind must fail while first daemon is live");
        assert!(matches!(dup_err, ServerError::AlreadyRunning(_)));

        let handle = thread::spawn(move || server.run().expect("server run"));

        // Ping
        let pong = send_ipc(&socket_path, &RequestEnvelope::new(1, Command::Ping));
        assert!(matches!(
            pong.result,
            ResponseResult::Ok {
                payload: ResponsePayload::Pong {
                    ok: true,
                    active_tabs: 0,
                    ..
                }
            }
        ));

        // Open -> ListTabs -> Read -> Snapshot -> CloseTab
        let opened = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                2,
                Command::Open(OpenRequest {
                    url: "https://example.com".to_owned(),
                    mode: TabMode::Offscreen,
                    workspace: None,
                }),
            ),
        );
        let tab_id = match opened.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Opened { tab_id, .. },
            } => tab_id,
            other => panic!("unexpected open response: {other:?}"),
        };
        assert_eq!(tab_id, "tab_1");

        let read = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                3,
                Command::Read(ReadRequest {
                    tab_id: Some(tab_id.clone()),
                    url: None,
                    max_chars: Some(10),
                    ..Default::default()
                }),
            ),
        );
        match read.result {
            ResponseResult::Ok {
                payload:
                    ResponsePayload::Read {
                        markdown,
                        truncated,
                        ..
                    },
            } => {
                assert_eq!(markdown.chars().count(), 10);
                assert!(truncated);
            }
            other => panic!("unexpected read response: {other:?}"),
        }

        let snap = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                4,
                Command::Snapshot(SnapshotRequest {
                    tab_id: Some(tab_id.clone()),
                    space: None,
                    url: None,
                    max_elements: None,
                    interactive_only: true,
                }),
            ),
        );
        match snap.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Snapshot { elements, .. },
            } => {
                assert_eq!(elements.len(), 1);
                assert_eq!(elements[0].ref_id, "@e1");
            }
            other => panic!("unexpected snapshot response: {other:?}"),
        }

        // Protocol version mismatch
        let mismatch = send_ipc(
            &socket_path,
            &RequestEnvelope {
                version: PROTOCOL_VERSION + 99,
                id: 5,
                command: Command::Ping,
            },
        );
        assert!(matches!(
            mismatch.result,
            ResponseResult::Error {
                code: ravel_ipc::ErrorCode::ProtocolMismatch,
                ..
            }
        ));

        let read_text = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                7,
                Command::Read(ReadRequest {
                    tab_id: Some(tab_id.clone()),
                    url: None,
                    max_chars: None,
                    format: ravel_ipc::ReadFormat::Text,
                    ..Default::default()
                }),
            ),
        );
        match read_text.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Read { markdown, .. },
            } => {
                assert_eq!(markdown, "Hello");
            }
            other => panic!("unexpected text read response: {other:?}"),
        }

        let closed = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                6,
                Command::CloseTab(CloseTabRequest {
                    tab_id: tab_id.clone(),
                    space: None,
                }),
            ),
        );
        assert!(matches!(
            closed.result,
            ResponseResult::Ok {
                payload: ResponsePayload::Closed { .. }
            }
        ));

        shutdown.trigger();
        handle.join().expect("server thread joined");
        assert!(!socket_path.exists(), "socket must be removed on shutdown");
    }

    #[test]
    fn cleans_up_stale_dead_socket_before_binding() {
        let dir = tempfile::tempdir().expect("tempdir");
        let ravel_dir = dir.path().join("ravel");
        fs::create_dir_all(&ravel_dir).expect("mkdir");
        fs::set_permissions(&ravel_dir, fs::Permissions::from_mode(0o700)).expect("chmod");
        let socket_path = ravel_dir.join("socket");

        // Create and drop a listener without removing its socket file (simulates crash).
        {
            let _stale = UnixListener::bind(&socket_path).expect("bind stale");
        }
        assert!(socket_path.exists());

        let server = DaemonServer::bind(
            socket_path.clone(),
            RavelConfig::default(),
            Arc::new(FakeEngine),
            enabled_options(),
        )
        .expect("should clean stale socket and bind cleanly");
        drop(server);
        assert!(!socket_path.exists());
    }

    #[test]
    fn live_hot_reloads_valid_config_and_preserves_previous_on_invalid_edit() {
        let dir = tempfile::tempdir().expect("tempdir");
        let cfg_path = dir.path().join("config.toml");
        let socket_path = dir.path().join("ravel").join("socket");

        fs::write(
            &cfg_path,
            "[workspaces]\ndefault_workspace = \"Alpha\"\n\n[automation]\nenabled = true\n",
        )
        .expect("write initial config");

        let loaded = RavelConfig::load_from_path(&cfg_path).expect("load initial config");
        let server = DaemonServer::bind(
            socket_path.clone(),
            loaded.config,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                config_path: Some(cfg_path.clone()),
                ..Default::default()
            },
        )
        .expect("bind watched server");
        let shutdown = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("server run"));

        // 1. Initial Status reflects Alpha + automation_enabled=true.
        let status1 = send_ipc(&socket_path, &RequestEnvelope::new(1, Command::Status));
        assert!(matches!(
            status1.result,
            ResponseResult::Ok {
                payload: ResponsePayload::Status {
                    automation_enabled: true,
                    ref default_workspace,
                    ..
                }
            } if default_workspace == "Alpha"
        ));

        // 2. Atomic rename update to Beta -> daemon picks it up live without restart.
        let tmp_path = dir.path().join("config.toml.tmp");
        fs::write(
            &tmp_path,
            "[workspaces]\ndefault_workspace = \"Beta\"\n\n[automation]\nenabled = true\n",
        )
        .expect("write updated config");
        fs::rename(&tmp_path, &cfg_path).expect("atomic rename config");

        let mut saw_beta = false;
        for _ in 0..20 {
            thread::sleep(Duration::from_millis(80));
            let resp = send_ipc(&socket_path, &RequestEnvelope::new(2, Command::Status));
            if let ResponseResult::Ok {
                payload:
                    ResponsePayload::Status {
                        default_workspace, ..
                    },
            } = resp.result
            {
                if default_workspace == "Beta" {
                    saw_beta = true;
                    break;
                }
            }
        }
        assert!(
            saw_beta,
            "raveld must hot-reload updated default_workspace live"
        );

        // 3. Writing broken TOML must preserve previous valid config ("Beta").
        fs::write(&cfg_path, "[workspaces\ndefault_workspace = \"Broken\"").expect("write broken");
        thread::sleep(Duration::from_millis(350));
        let status_after_bad = send_ipc(&socket_path, &RequestEnvelope::new(3, Command::Status));
        assert!(matches!(
            status_after_bad.result,
            ResponseResult::Ok {
                payload: ResponsePayload::Status {
                    automation_enabled: true,
                    ref default_workspace,
                    ..
                }
            } if default_workspace == "Beta"
        ));

        // 4. Turning automation.enabled = false live enforces AutomationDisabled immediately.
        fs::write(
            &tmp_path,
            "[workspaces]\ndefault_workspace = \"Beta\"\n\n[automation]\nenabled = false\n",
        )
        .expect("write disabled config");
        fs::rename(&tmp_path, &cfg_path).expect("atomic rename disabled config");

        let mut saw_disabled = false;
        for _ in 0..20 {
            thread::sleep(Duration::from_millis(80));
            let resp = send_ipc(
                &socket_path,
                &RequestEnvelope::new(
                    4,
                    Command::Open(OpenRequest {
                        url: "https://example.com".to_owned(),
                        mode: TabMode::Offscreen,
                        workspace: None,
                    }),
                ),
            );
            if matches!(
                resp.result,
                ResponseResult::Error {
                    code: ravel_ipc::ErrorCode::AutomationDisabled,
                    ..
                }
            ) {
                saw_disabled = true;
                break;
            }
        }
        assert!(
            saw_disabled,
            "raveld must reject automation commands live when automation.enabled becomes false"
        );

        shutdown.trigger();
        handle.join().expect("join server");
    }

    #[test]
    fn palette_ipc_works_without_automation_and_respects_palette_enabled() {
        let dir = tempfile::tempdir().expect("tempdir");
        let socket_path = dir.path().join("ravel").join("socket");

        let mut cfg = RavelConfig::default();
        cfg.automation.enabled = false;
        cfg.palette.enabled = true;

        // Explicitly disable live palette forwarding so this unit test never touches a running browser.
        let server = DaemonServer::bind(
            socket_path.clone(),
            cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Disabled,
                ..Default::default()
            },
        )
        .expect("bind server");
        let shutdown = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("server run"));

        // Automation commands remain blocked when automation.enabled = false.
        let open_resp = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                1,
                Command::Open(OpenRequest {
                    url: "https://example.com".to_owned(),
                    mode: TabMode::Offscreen,
                    workspace: None,
                }),
            ),
        );
        assert!(matches!(
            open_resp.result,
            ResponseResult::Error {
                code: ravel_ipc::ErrorCode::AutomationDisabled,
                ..
            }
        ));

        // Palette list & launchers still work when palette.enabled = true!
        let list_resp = send_ipc(
            &socket_path,
            &RequestEnvelope::new(
                2,
                Command::PaletteList(ravel_ipc::PaletteListRequest {
                    query: "settings".to_owned(),
                    kind: "actions".to_owned(),
                    limit: 10,
                }),
            ),
        );
        match list_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::PaletteItems { items },
            } => {
                assert!(
                    items.iter().any(|i| i.id == "action:settings"),
                    "expected action:settings in daemon fallback palette items"
                );
            }
            other => panic!("unexpected palette list response: {other:?}"),
        }

        let launchers_resp = send_ipc(
            &socket_path,
            &RequestEnvelope::new(3, Command::PaletteLaunchers),
        );
        assert!(matches!(
            launchers_resp.result,
            ResponseResult::Ok {
                payload: ResponsePayload::PaletteLaunchers { .. }
            }
        ));

        shutdown.trigger();
        handle.join().expect("join server");

        // Now verify palette.enabled = false returns PaletteDisabled.
        let mut disabled_cfg = RavelConfig::default();
        disabled_cfg.palette.enabled = false;
        let server2 = DaemonServer::bind(
            socket_path.clone(),
            disabled_cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Disabled,
                ..Default::default()
            },
        )
        .expect("bind server2");
        let shutdown2 = server2.shutdown_handle();
        let handle2 = thread::spawn(move || server2.run().expect("server2 run"));

        let disabled_resp = send_ipc(
            &socket_path,
            &RequestEnvelope::new(4, Command::PaletteList(Default::default())),
        );
        assert!(matches!(
            disabled_resp.result,
            ResponseResult::Error {
                code: ravel_ipc::ErrorCode::PaletteDisabled,
                ..
            }
        ));

        shutdown2.trigger();
        handle2.join().expect("join server2");
    }

    #[test]
    fn palette_ipc_forwards_to_custom_temp_socket_and_falls_back_when_missing() {
        use ravel_ipc::{PaletteExecRequest, PaletteItem, PaletteItemKind, PaletteListRequest};

        let dir = tempfile::tempdir().expect("tempdir");
        let daemon_sock = dir.path().join("ravel").join("socket");
        let mock =
            MockIpcServer::bind(
                dir.path().join("mock-palette/palette.sock"),
                move |req| match req.command {
                    Command::PaletteList(_) => ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::PaletteItems {
                            items: vec![PaletteItem {
                                id: "tab:99".to_owned(),
                                kind: PaletteItemKind::Tab,
                                title: "Forwarded Live Tab".to_owned(),
                                subtitle: "live.example".to_owned(),
                                workspace: "LiveSpace".to_owned(),
                                workspace_accent: "#9ECE6A".to_owned(),
                                favicon: String::new(),
                                shortcut: String::new(),
                                badges: vec!["Active".to_owned()],
                                score: 1000,
                                kept_loaded: String::new(),
                                unloaded_reason: String::new(),
                            }],
                        },
                    ),
                    Command::PaletteExec(exec) => ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::PaletteExecuted {
                            item_id: exec.item_id,
                            ok: true,
                            action: "activate_tab".to_owned(),
                            message: "Forwarded exec OK".to_owned(),
                        },
                    ),
                    _ => ResponseEnvelope::error(
                        req.id,
                        ravel_ipc::ErrorCode::InvalidRequest,
                        "unexpected",
                    ),
                },
            );

        let mut cfg = RavelConfig::default();
        cfg.automation.enabled = false;
        cfg.palette.enabled = true;

        let server = DaemonServer::bind(
            daemon_sock.clone(),
            cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Custom(mock.path.clone()),
                ..Default::default()
            },
        )
        .expect("bind daemon with custom palette target");
        let shutdown = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("server run"));

        // 1. Live temp palette socket present -> forwarded cleanly.
        let list_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(1, Command::PaletteList(PaletteListRequest::default())),
        );
        match list_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::PaletteItems { items },
            } => {
                assert_eq!(items.len(), 1);
                assert_eq!(items[0].id, "tab:99");
                assert_eq!(items[0].title, "Forwarded Live Tab");
            }
            other => panic!("expected forwarded PaletteItems, got: {other:?}"),
        }

        let exec_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                2,
                Command::PaletteExec(PaletteExecRequest {
                    item_id: "tab:99".to_owned(),
                }),
            ),
        );
        match exec_resp.result {
            ResponseResult::Ok {
                payload:
                    ResponsePayload::PaletteExecuted {
                        ok: true, message, ..
                    },
            } => {
                assert_eq!(message, "Forwarded exec OK");
            }
            other => panic!("expected forwarded PaletteExecuted, got: {other:?}"),
        }

        assert_eq!(mock.hits(), 2);
        mock.finish();

        // 2. Custom temp palette socket removed -> deterministic fallback to daemon state!
        let fallback_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                3,
                Command::PaletteList(PaletteListRequest {
                    query: "settings".to_owned(),
                    kind: "actions".to_owned(),
                    limit: 10,
                }),
            ),
        );
        match fallback_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::PaletteItems { items },
            } => {
                assert!(
                    items.iter().any(|i| i.id == "action:settings"),
                    "expected daemon fallback action:settings once custom socket is missing"
                );
            }
            other => panic!("expected daemon fallback PaletteItems, got: {other:?}"),
        }

        // 3. Daemon fallback accepts "history" kind cleanly (empty list when shell is absent).
        let history_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                4,
                Command::PaletteList(PaletteListRequest {
                    query: String::new(),
                    kind: "history".to_owned(),
                    limit: 10,
                }),
            ),
        );
        match history_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::PaletteItems { items },
            } => {
                assert!(
                    items.is_empty(),
                    "expected empty history list when shell is absent"
                );
            }
            other => panic!("expected empty PaletteItems for history kind, got: {other:?}"),
        }

        shutdown.trigger();
        handle.join().expect("join server");
    }

    #[test]
    fn auth_read_and_open_visible_enforce_policies_and_forward_to_isolated_socket() {
        use ravel_ipc::{
            AuthReadResponse, OpenVisibleRequest, OpenVisibleResponse, SpaceActionRequest,
        };

        let dir = tempfile::tempdir().expect("tempdir");
        let daemon_sock = dir.path().join("ravel").join("socket");

        // 1. Global kill switch off -> denied with automation_disabled (never touches live socket!).
        let disabled_cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = false

            [automation.spaces.automation]
            trust = "read-only"
            allow_agent_auth = true
            allowed_domains = ["example.com"]
            "#,
        )
        .expect("parse disabled cfg");
        let server_off = DaemonServer::bind(
            daemon_sock.clone(),
            disabled_cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Disabled,
                ..Default::default()
            },
        )
        .expect("bind disabled server");
        let sd_off = server_off.shutdown_handle();
        let h_off = thread::spawn(move || server_off.run().expect("run disabled server"));

        let resp_off = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                1,
                Command::Read(ReadRequest {
                    url: Some("https://example.com/account".to_owned()),
                    space: Some("Automation".to_owned()),
                    auth: true,
                    ..Default::default()
                }),
            ),
        );
        match resp_off.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("automation_disabled"));
            }
            other => panic!("expected automation_disabled AuthRead, got {other:?}"),
        }
        sd_off.trigger();
        h_off.join().expect("join off server");

        // 2. Enabled config with isolated mock automation.sock -> tests policy guards + forwarding.
        let mock = MockIpcServer::bind(dir.path().join("mock-auto/automation.sock"), move |req| {
            match req.command {
                Command::Read(r) => ResponseEnvelope::ok(
                    req.id,
                    ResponsePayload::AuthRead(Box::new(AuthReadResponse {
                        ok: true,
                        status: "ok".to_owned(),
                        reason: None,
                        message: None,
                        space: r.space,
                        tab_id: None,
                        source: Some("auth_read".to_owned()),
                        url: r.url.clone(),
                        final_url: r.url,
                        title: Some("Signed-In Dashboard".to_owned()),
                        fetched_at: Some("2026-12-13T00:00:00Z".to_owned()),
                        markdown: Some("# 🌍 Welcome Back\n\nSecret queue".to_owned()),
                        text: Some("🌍 Welcome Back Secret queue".to_owned()),
                        embedded: if r.include_embedded {
                            Some(
                                serde_json::json!({ "caption_tracks": [{ "language_code": "en" }] }),
                            )
                        } else {
                            None
                        },
                        surfaced: None,
                        attention_requested: None,
                        truncated: None,
                        logins: None,
                        untrusted: None,
                    })),
                ),
                Command::OpenVisible(ov) => ResponseEnvelope::ok(
                    req.id,
                    ResponsePayload::OpenedVisible(OpenVisibleResponse {
                        ok: true,
                        status: "ok".to_owned(),
                        reason: None,
                        message: None,
                        space: ov.space,
                        space_id: Some("automation".to_owned()),
                        tab_id: Some(7),
                        url: Some(ov.url),
                        attention_requested: None,
                    }),
                ),
                _ => ResponseEnvelope::error(
                    req.id,
                    ravel_ipc::ErrorCode::InvalidRequest,
                    "unexpected",
                ),
            }
        });

        let enabled_cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            default_trust = "off"

            [automation.spaces.automation]
            trust = "read-only"
            allow_agent_auth = true
            allowed_domains = ["example.com"]

            [automation.spaces.locked]
            trust = "read-only"
            allow_agent_auth = false
            allowed_domains = ["example.com"]
            "#,
        )
        .expect("parse enabled cfg");

        let server_on = DaemonServer::bind(
            daemon_sock.clone(),
            enabled_cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Custom(mock.path.clone()),
                ..Default::default()
            },
        )
        .expect("bind enabled server");
        let sd_on = server_on.shutdown_handle();
        let h_on = thread::spawn(move || server_on.run().expect("run enabled server"));

        // 2a. allow_agent_auth = false -> denied auth_not_allowed
        let denied_auth = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                2,
                Command::Read(ReadRequest {
                    url: Some("https://example.com/private".to_owned()),
                    space: Some("locked".to_owned()),
                    auth: true,
                    ..Default::default()
                }),
            ),
        );
        match denied_auth.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("auth_not_allowed"));
            }
            other => panic!("expected auth_not_allowed, got {other:?}"),
        }

        // 2b. non-allowlisted domain -> denied domain_not_allowed
        let denied_dom = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                3,
                Command::Read(ReadRequest {
                    url: Some("https://evil.org/phish".to_owned()),
                    space: Some("Automation".to_owned()),
                    auth: true,
                    ..Default::default()
                }),
            ),
        );
        match denied_dom.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("domain_not_allowed"));
            }
            other => panic!("expected domain_not_allowed, got {other:?}"),
        }

        // 2c. Mutating action on read-only Space -> denied read_only_violation
        let denied_mut = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                4,
                Command::SpaceAction(SpaceActionRequest {
                    space: "Automation".to_owned(),
                    action: "click".to_owned(),
                }),
            ),
        );
        match denied_mut.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
            }
            other => panic!("expected read_only_violation, got {other:?}"),
        }

        // 2d. Valid signed-in read forwarded cleanly to isolated automation.sock
        let ok_read = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                5,
                Command::Read(ReadRequest {
                    url: Some("https://sub.example.com/feed".to_owned()),
                    space: Some("Automation".to_owned()),
                    auth: true,
                    include_embedded: true,
                    ..Default::default()
                }),
            ),
        );
        match ok_read.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.status, "ok");
                assert_eq!(ar.title.as_deref(), Some("Signed-In Dashboard"));
                assert!(ar.embedded.is_some());
            }
            other => panic!("expected ok AuthRead, got {other:?}"),
        }

        // Both routes cap the two fields independently at Unicode character boundaries.
        for read in [
            ReadRequest {
                url: Some("https://sub.example.com/feed".into()),
                space: Some("Automation".into()),
                auth: true,
                ..Default::default()
            },
            ReadRequest {
                tab_id: Some(" 42 ".into()),
                ..Default::default()
            },
        ] {
            let request = RequestEnvelope::new(
                6,
                Command::Read(ReadRequest {
                    max_chars: Some(3),
                    ..read
                }),
            );
            let response = send_ipc(&daemon_sock, &request);
            let ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(auth),
            } = response.result
            else {
                panic!("expected signed-in read, got {response:?}");
            };
            assert_eq!(auth.markdown.as_deref(), Some("# 🌍"));
            assert_eq!(auth.text.as_deref(), Some("🌍 W"));
            assert_eq!(auth.truncated, Some(true));
        }

        // 2e-0. open_visible denied on trust="off"/locked Space and non-allowlisted domain (M4)
        let denied_vis_space = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                60,
                Command::OpenVisible(OpenVisibleRequest {
                    url: "https://example.com/login".to_owned(),
                    space: Some("locked".to_owned()),
                }),
            ),
        );
        match denied_vis_space.result {
            ResponseResult::Ok {
                payload: ResponsePayload::OpenedVisible(ov),
            } => {
                assert!(!ov.ok);
                assert_eq!(ov.status, "denied");
                assert_eq!(ov.reason.as_deref(), Some("auth_not_allowed"));
            }
            other => panic!("expected open_visible auth_not_allowed, got {other:?}"),
        }

        let denied_vis_domain = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                61,
                Command::OpenVisible(OpenVisibleRequest {
                    url: "https://evil.org/phish".to_owned(),
                    space: Some("Automation".to_owned()),
                }),
            ),
        );
        match denied_vis_domain.result {
            ResponseResult::Ok {
                payload: ResponsePayload::OpenedVisible(ov),
            } => {
                assert!(!ov.ok);
                assert_eq!(ov.status, "denied");
                assert_eq!(ov.reason.as_deref(), Some("domain_not_allowed"));
            }
            other => panic!("expected open_visible domain_not_allowed, got {other:?}"),
        }

        let denied_vis_http = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                62,
                Command::OpenVisible(OpenVisibleRequest {
                    url: "http://example.com/login".to_owned(),
                    space: Some("Automation".to_owned()),
                }),
            ),
        );
        match denied_vis_http.result {
            ResponseResult::Ok {
                payload: ResponsePayload::OpenedVisible(ov),
            } => {
                assert!(!ov.ok);
                assert_eq!(ov.status, "denied");
                assert_eq!(ov.reason.as_deref(), Some("domain_not_allowed"));
            }
            other => panic!("expected open_visible plain-http domain_not_allowed, got {other:?}"),
        }

        // 2e. open_visible forwarded cleanly to isolated automation.sock on allowed Space + domain
        let ok_vis = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                6,
                Command::OpenVisible(OpenVisibleRequest {
                    url: "https://example.com/login".to_owned(),
                    space: Some("Automation".to_owned()),
                }),
            ),
        );
        match ok_vis.result {
            ResponseResult::Ok {
                payload: ResponsePayload::OpenedVisible(ov),
            } => {
                assert!(ov.ok);
                assert_eq!(ov.status, "ok");
                assert_eq!(ov.tab_id, Some(7));
            }
            other => panic!("expected ok OpenedVisible, got {other:?}"),
        }

        assert_eq!(mock.hits(), 4);
        mock.finish();

        // 2f. When shell is gone -> clean shell_not_running
        let no_shell = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                7,
                Command::Read(ReadRequest {
                    url: Some("https://example.com/feed".to_owned()),
                    space: Some("Automation".to_owned()),
                    auth: true,
                    ..Default::default()
                }),
            ),
        );
        match no_shell.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "error");
                assert_eq!(ar.reason.as_deref(), Some("shell_not_running"));
            }
            other => panic!("expected shell_not_running, got {other:?}"),
        }

        sd_on.trigger();
        h_on.join().expect("join on server");
    }

    #[test]
    fn rav11b_agent_bridge_policy_gates_are_enforced_in_raveld() {
        use ravel_ipc::{ClickRequest, KeyRequest, SplitRequest, SwitchSpaceRequest};
        let dir = tempfile::tempdir().expect("tempdir");
        let cfg_path = dir.path().join("config.toml");
        fs::write(
            &cfg_path,
            "[automation]\nenabled = true\n\
             [automation.spaces.readonly_space]\ntrust = \"read-only\"\nallowed_domains = [\"example.com\"]\n\
             [automation.spaces.full_space]\ntrust = \"full-control\"\nallowed_domains = [\"example.com\"]\n\
             [automation.spaces.off_space]\ntrust = \"off\"\nallowed_domains = [\"example.com\"]\n",
        )
        .expect("write cfg");
        let cfg = RavelConfig::load_from_path(&cfg_path)
            .expect("load cfg")
            .config;

        let daemon_sock = dir.path().join("ravel").join("socket");
        let server = DaemonServer::bind(
            daemon_sock.clone(),
            cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                config_path: Some(cfg_path),
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Disabled,
                ..Default::default()
            },
        )
        .expect("bind daemon");
        let sd = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("run daemon"));

        // 1. off_space rejects click with space_trust_off
        let off_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                1,
                Command::Click(ClickRequest {
                    tab_id: Some("1".to_owned()),
                    space: Some("off_space".to_owned()),
                    ref_id: Some("@e1".to_owned()),
                    selector: None,
                }),
            ),
        );
        match off_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("space_trust_off"));
            }
            other => panic!("expected space_trust_off, got {other:?}"),
        }

        // 2. readonly_space rejects click with read_only_violation
        let ro_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                2,
                Command::Click(ClickRequest {
                    tab_id: Some("1".to_owned()),
                    space: Some("readonly_space".to_owned()),
                    ref_id: Some("@e1".to_owned()),
                    selector: None,
                }),
            ),
        );
        match ro_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
            }
            other => panic!("expected read_only_violation, got {other:?}"),
        }

        // 3. Disallowed key rejected with invalid_key
        let bad_key = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                3,
                Command::Key(KeyRequest {
                    tab_id: Some("1".to_owned()),
                    space: Some("full_space".to_owned()),
                    key: "Ctrl+W".to_owned(),
                }),
            ),
        );
        match bad_key.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("invalid_key"));
            }
            other => panic!("expected invalid_key, got {other:?}"),
        }

        // 4. Split on non-allowlisted domain rejected with domain_not_allowed
        let bad_split = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                4,
                Command::Split(SplitRequest {
                    tab_id: None,
                    url: Some("https://evil.test/steal".to_owned()),
                    space: Some("full_space".to_owned()),
                }),
            ),
        );
        match bad_split.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("domain_not_allowed"));
            }
            other => panic!("expected domain_not_allowed, got {other:?}"),
        }

        // 5. SwitchSpace on read-only space rejected with read_only_violation
        let bad_switch = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                5,
                Command::SwitchSpace(SwitchSpaceRequest {
                    space: "readonly_space".to_owned(),
                }),
            ),
        );
        match bad_switch.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
            }
            other => panic!("expected read_only_violation, got {other:?}"),
        }

        // 6. Allowed full_space reaches shell_not_running cleanly (never touches live socket)
        let ok_full = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                6,
                Command::SwitchSpace(SwitchSpaceRequest {
                    space: "full_space".to_owned(),
                }),
            ),
        );
        match ok_full.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "error");
                assert_eq!(ar.reason.as_deref(), Some("shell_not_running"));
            }
            other => panic!("expected shell_not_running, got {other:?}"),
        }

        sd.trigger();
        handle.join().expect("join daemon");
    }

    #[test]
    fn rav42_open_tab_navigate_and_close_tab_routing_and_local_denial() {
        use ravel_ipc::{
            AgentResponse, ErrorCode, LeaveForUserRequest, NavigateRequest, OpenTabRequest,
        };

        let temp = tempfile::tempdir().expect("tempdir");
        let cfg_path = temp.path().join("config.toml");
        fs::write(
            &cfg_path,
            r#"
[automation]
enabled = true
default_trust = "off"

[automation.spaces.automation]
trust = "full-control"
allowed_domains = ["github.com"]

[automation.spaces.readonly_space]
trust = "read-only"
allowed_domains = ["github.com"]

[automation.spaces.personal_full]
trust = "full-control"
allowed_domains = ["github.com"]

[automation.spaces.off_space]
trust = "off"
allowed_domains = ["github.com"]
"#,
        )
        .expect("write config");

        let daemon_sock = temp.path().join("ravel").join("socket");
        // Mock live automation socket with an accept counter so we prove denied calls NEVER forward.
        let mock =
            MockIpcServer::bind(
                temp.path().join("mock-auto/automation.sock"),
                move |req| match req.command {
                    Command::CloseTab(ref ct) => {
                        assert_eq!(ct.tab_id, "17");
                        ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::Agent(Box::new(AgentResponse {
                                ok: true,
                                status: "ok".to_owned(),
                                tab_id: Some(17),
                                space: Some("Automation".to_owned()),
                                ..AgentResponse::default()
                            })),
                        )
                    }
                    Command::OpenTab(ref ot) => ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse {
                            ok: true,
                            status: "ok".to_owned(),
                            tab_id: Some(21),
                            space: Some("Automation".to_owned()),
                            url: Some(ot.url.clone()),
                            left_for_user: ot.leave_for_user.then_some(true),
                            left_by: ot.agent_name.clone(),
                            ..AgentResponse::default()
                        })),
                    ),
                    Command::LeaveForUser(lf) => {
                        ResponseEnvelope::ok(req.id, leave_for_user_payload(lf))
                    }
                    other => panic!("unexpected forwarded cmd: {other:?}"),
                },
            );

        let loaded = RavelConfig::load_from_path(&cfg_path).expect("load cfg");
        let server = DaemonServer::bind(
            daemon_sock.clone(),
            loaded.config,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                config_path: Some(cfg_path),
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Custom(mock.path.clone()),
                ..Default::default()
            },
        )
        .expect("bind daemon");
        let sd = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("run daemon"));

        // 1. open_tab to read-only Space denied locally -> 0 forwards!
        let ro_open = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                1,
                Command::OpenTab(OpenTabRequest {
                    url: "https://github.com/ravel".to_owned(),
                    space: Some("readonly_space".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
        );
        match ro_open.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
            }
            other => panic!("expected read_only_violation, got {other:?}"),
        }

        // 2. open_tab / navigate to non-allowlisted host denied locally -> 0 forwards!
        let bad_open = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                2,
                Command::OpenTab(OpenTabRequest {
                    url: "https://evil.example/phish".to_owned(),
                    space: Some("automation".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
        );
        match bad_open.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.reason.as_deref(), Some("domain_not_allowed"));
            }
            other => panic!("expected domain_not_allowed, got {other:?}"),
        }

        let bad_nav = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                3,
                Command::Navigate(NavigateRequest {
                    tab_id: "17".to_owned(),
                    url: "https://evil.example/phish".to_owned(),
                    space: Some("automation".to_owned()),
                }),
            ),
        );
        match bad_nav.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.reason.as_deref(), Some("domain_not_allowed"));
            }
            other => panic!("expected domain_not_allowed, got {other:?}"),
        }

        assert_eq!(
            mock.hits(),
            0,
            "locally denied open_tab/navigate must never forward to live socket"
        );

        // 3. close_tab "17" (digits) forwards to live automation socket!
        let live_close = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                4,
                Command::CloseTab(CloseTabRequest {
                    tab_id: "17".to_owned(),
                    space: Some("automation".to_owned()),
                }),
            ),
        );
        match live_close.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.tab_id, Some(17));
            }
            other => panic!("expected live Agent close_tab response, got {other:?}"),
        }
        assert_eq!(mock.hits(), 1);

        // 4. close_tab "tab_1" (legacy format) hits raveld legacy registry, NOT live socket!
        let legacy_close = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                5,
                Command::CloseTab(CloseTabRequest {
                    tab_id: "tab_1".to_owned(),
                    space: None,
                }),
            ),
        );
        assert!(matches!(
            legacy_close.result,
            ResponseResult::Error {
                code: ErrorCode::TabNotFound,
                ..
            }
        ));
        assert_eq!(
            mock.hits(),
            1,
            "legacy tab_1 close_tab must not forward to live socket"
        );

        // 5. Allowed open_tab forwards to live socket!
        let good_open = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                6,
                Command::OpenTab(OpenTabRequest {
                    url: "https://github.com/ravel".to_owned(),
                    space: None,
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
        );
        match good_open.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.tab_id, Some(21));
            }
            other => panic!("expected forwarded open_tab ok, got {other:?}"),
        }
        assert_eq!(mock.hits(), 2);

        // 6. Allowed open_tab(leave_for_user: true) and leave_for_user forward to live socket!
        let ro_leave = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                70,
                Command::LeaveForUser(LeaveForUserRequest {
                    tab_id: "21".to_owned(),
                    space: Some("readonly_space".to_owned()),
                    agent_name: Some("Rune".to_owned()),
                }),
            ),
        );
        match ro_leave.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
            }
            other => panic!("expected read_only_violation for leave_for_user, got {other:?}"),
        }
        let off_leave = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                71,
                Command::LeaveForUser(LeaveForUserRequest {
                    tab_id: "21".to_owned(),
                    space: Some("off_space".to_owned()),
                    agent_name: Some("Rune".to_owned()),
                }),
            ),
        );
        match off_leave.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.reason.as_deref(), Some("space_trust_off"));
            }
            other => panic!("expected space_trust_off for leave_for_user, got {other:?}"),
        }
        assert_eq!(
            mock.hits(),
            2,
            "locally denied leave_for_user must never forward to live socket"
        );

        let leave_open = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                7,
                Command::OpenTab(OpenTabRequest {
                    url: "https://github.com/ravel".to_owned(),
                    space: Some("automation".to_owned()),
                    leave_for_user: true,
                    agent_name: Some("Rune".to_owned()),
                }),
            ),
        );
        match leave_open.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.left_for_user, Some(true));
                assert_eq!(ar.left_by.as_deref(), Some("Rune"));
            }
            other => panic!("expected forwarded open_tab leave ok, got {other:?}"),
        }
        let leave_req = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                8,
                Command::LeaveForUser(LeaveForUserRequest {
                    tab_id: "21".to_owned(),
                    space: Some("automation".to_owned()),
                    agent_name: Some("Rune".to_owned()),
                }),
            ),
        );
        match leave_req.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.tab_id, Some(21));
                assert_eq!(ar.left_for_user, Some(true));
                assert_eq!(ar.left_by.as_deref(), Some("Rune"));
            }
            other => panic!("expected forwarded leave_for_user ok, got {other:?}"),
        }
        let leave_personal_req = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                9,
                Command::LeaveForUser(LeaveForUserRequest {
                    tab_id: "21".to_owned(),
                    space: Some("personal_full".to_owned()),
                    agent_name: Some("Rune".to_owned()),
                }),
            ),
        );
        match leave_personal_req.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.tab_id, Some(21));
                assert_eq!(ar.left_for_user, Some(true));
                assert_eq!(ar.left_by.as_deref(), Some("Rune"));
            }
            other => panic!("expected forwarded personal_full leave_for_user ok, got {other:?}"),
        }
        assert_eq!(mock.hits(), 5);

        sd.trigger();
        handle.join().expect("join daemon");
        mock.finish();
    }

    #[test]
    fn rav176_leave_for_user_in_readonly_automation_space_forwards() {
        use ravel_ipc::LeaveForUserRequest;

        let temp = tempfile::tempdir().expect("tempdir");
        let cfg_path = temp.path().join("config.toml");
        fs::write(
            &cfg_path,
            r#"
[automation]
enabled = true
default_trust = "off"

[automation.spaces.automation]
trust = "read-only"
allowed_domains = ["github.com"]
"#,
        )
        .expect("write config");

        let daemon_sock = temp.path().join("ravel").join("socket");
        let mock =
            MockIpcServer::bind(
                temp.path().join("mock-auto/automation.sock"),
                move |req| match req.command {
                    Command::LeaveForUser(lf) => {
                        ResponseEnvelope::ok(req.id, leave_for_user_payload(lf))
                    }
                    other => panic!("unexpected forwarded cmd: {other:?}"),
                },
            );

        let loaded = RavelConfig::load_from_path(&cfg_path).expect("load cfg");
        let server = DaemonServer::bind(
            daemon_sock.clone(),
            loaded.config,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                config_path: Some(cfg_path),
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Custom(mock.path.clone()),
                ..Default::default()
            },
        )
        .expect("bind daemon");
        let sd = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("run daemon"));

        let ro_auto_leave = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                1,
                Command::LeaveForUser(LeaveForUserRequest {
                    tab_id: "21".to_owned(),
                    space: Some("automation".to_owned()),
                    agent_name: Some("Rune".to_owned()),
                }),
            ),
        );
        match ro_auto_leave.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.left_for_user, Some(true));
                assert_eq!(ar.left_by.as_deref(), Some("Rune"));
            }
            other => {
                panic!("expected read-only automation leave_for_user to forward, got {other:?}")
            }
        }
        assert_eq!(mock.hits(), 1);

        sd.trigger();
        handle.join().expect("join daemon");
        mock.finish();
    }

    #[test]
    fn check_config_rejects_unknown_sections_and_fields_while_runtime_accepts_them() {
        let dir = tempfile::tempdir().expect("tempdir");
        let cfg_path = dir.path().join("config.toml");
        let sock_path = dir.path().join("ravel").join("socket");

        fs::write(
            &cfg_path,
            r##"
            [future_feature]
            foo = true

            [theme]
            mode = "dark"
            future_key = 1

            [workspaces]
            default_workspace = "Studio"

            [automation]
            enabled = false
            "##,
        )
        .expect("write forward-compat config");

        // 1. `--check-config` MUST stay strict and reject unknown sections/fields!
        let check_err = run(DaemonArgs {
            config: Some(cfg_path.clone()),
            socket: Some(sock_path.clone()),
            shell_bin: None,
            enable_automation: false,
            engine_timeout_secs: None,
            check_config: true,
            print_socket_path: false,
            command: None,
        })
        .expect_err("raveld --check-config must strictly reject unknown sections/fields");
        assert!(matches!(
            check_err,
            DaemonError::Config(ConfigError::Parse(_))
        ));

        // 2. Runtime startup (`check_config: false`) accepts the same config with warnings
        //    and parses all known fields cleanly.
        let runtime_out = run(DaemonArgs {
            config: Some(cfg_path.clone()),
            socket: Some(sock_path.clone()),
            shell_bin: None,
            enable_automation: false,
            engine_timeout_secs: None,
            check_config: false,
            print_socket_path: false,
            command: Some(DaemonCommand::Run),
        })
        .expect("runtime raveld startup must accept forward-compatible config");
        assert!(runtime_out.contains("automation.enabled = false"));

        // 3. Hot-reload also accepts forward-compatible config updates and updates known fields.
        fs::write(
            &cfg_path,
            "[workspaces]\ndefault_workspace = \"Initial\"\n[automation]\nenabled = true\n",
        )
        .expect("write initial");
        let loaded = RavelConfig::load_from_path_compat(&cfg_path).expect("load initial");
        let server = DaemonServer::bind(
            sock_path.clone(),
            loaded.config,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                config_path: Some(cfg_path.clone()),
                ..Default::default()
            },
        )
        .expect("bind watched server");
        let sd = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("run server"));

        // Ensure server accept loop has initialized its config stamp before renaming.
        let initial_status = send_ipc(&sock_path, &RequestEnvelope::new(1, Command::Status));
        assert!(matches!(
            initial_status.result,
            ResponseResult::Ok {
                payload: ResponsePayload::Status {
                    ref default_workspace,
                    ..
                }
            } if default_workspace == "Initial"
        ));

        let tmp = dir.path().join("config.toml.tmp");
        fs::write(
            &tmp,
            "[future_feature]\nfoo = true\n[theme]\nfuture_key = 1\n[workspaces]\ndefault_workspace = \"ForwardCompat\"\n[automation]\nenabled = true\n",
        )
        .expect("write updated compat config");
        fs::rename(&tmp, &cfg_path).expect("rename updated compat config");

        let mut reloaded = false;
        for _ in 0..20 {
            thread::sleep(Duration::from_millis(80));
            let resp = send_ipc(&sock_path, &RequestEnvelope::new(1, Command::Status));
            if let ResponseResult::Ok {
                payload:
                    ResponsePayload::Status {
                        default_workspace, ..
                    },
            } = resp.result
            {
                if default_workspace == "ForwardCompat" {
                    reloaded = true;
                    break;
                }
            }
        }
        assert!(
            reloaded,
            "raveld hot-reload must accept forward-compatible config updates"
        );

        sd.trigger();
        handle.join().expect("join server");
    }

    #[test]
    fn rav42_daemon_routes_live_tab_read_directly_and_refuses_space_read_without_auth() {
        use ravel_ipc::AuthReadResponse;

        let dir = tempfile::tempdir().expect("tempdir");
        let daemon_sock = dir.path().join("ravel").join("socket");
        let read_hits = Arc::new(AtomicUsize::new(0));
        let read_hits_bg = Arc::clone(&read_hits);
        let mock = MockIpcServer::bind(
            dir.path().join("live/automation.sock"),
            move |req| match req.command {
                Command::Read(r) => {
                    read_hits_bg.fetch_add(1, Ordering::SeqCst);
                    assert!(
                        r.url.is_none(),
                        "live tab read must forward tab_id directly without re-fetching URL"
                    );
                    assert_eq!(r.tab_id.as_deref(), Some("5"));
                    assert_eq!(r.space_id.as_deref(), Some("automation"));
                    ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::AuthRead(Box::new(AuthReadResponse {
                            ok: true,
                            status: "ok".to_owned(),
                            space: Some("Automation".to_owned()),
                            tab_id: Some(5),
                            source: Some("live_tab".to_owned()),
                            url: Some("https://example.com/live".to_owned()),
                            final_url: Some("https://example.com/live".to_owned()),
                            title: Some("Live Tab".to_owned()),
                            fetched_at: Some("2026-12-14T00:00:00Z".to_owned()),
                            markdown: Some("# Live Tab Content".to_owned()),
                            text: Some("Live Tab Content".to_owned()),
                            logins: Some("sandboxed".to_owned()),
                            ..AuthReadResponse::default()
                        })),
                    )
                }
                _ => ResponseEnvelope::error(
                    req.id,
                    ravel_ipc::ErrorCode::InvalidRequest,
                    "unexpected command (tabs must not be called)",
                ),
            },
        );

        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            default_trust = "off"

            [automation.spaces.automation]
            trust = "full-control"
            allow_agent_auth = false
            logins = "sandboxed"
            allowed_domains = ["example.com"]
            "#,
        )
        .expect("parse sandboxed automation cfg");

        let server = DaemonServer::bind(
            daemon_sock.clone(),
            cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Custom(mock.path.clone()),
                ..Default::default()
            },
        )
        .expect("bind daemon");
        let sd = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("run daemon"));

        // 1. Live tab read (`tab_id = "5"`, `space_id = "automation"`) forwards directly to automation.sock.
        let ok_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                1,
                Command::Read(ReadRequest {
                    tab_id: Some("5".to_owned()),
                    space: Some("Automation".to_owned()),
                    space_id: Some("automation".to_owned()),
                    auth: false,
                    ..Default::default()
                }),
            ),
        );
        match ok_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert!(ar.ok);
                assert_eq!(ar.tab_id, Some(5));
                assert_eq!(ar.source.as_deref(), Some("live_tab"));
                assert_eq!(ar.markdown.as_deref(), Some("# Live Tab Content"));
            }
            other => panic!("expected ok AuthRead, got {other:?}"),
        }
        assert_eq!(read_hits.load(Ordering::SeqCst), 1);

        // 2. F2: Non-auth Space URL read (auth=false, space="Automation", url=Some) MUST be refused
        //    with auth_required without touching automation.sock!
        let denied_no_auth = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                2,
                Command::Read(ReadRequest {
                    url: Some("https://example.com/private".to_owned()),
                    space: Some("Automation".to_owned()),
                    auth: false,
                    ..Default::default()
                }),
            ),
        );
        match denied_no_auth.result {
            ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ar),
            } => {
                assert!(!ar.ok);
                assert_eq!(ar.status, "denied");
                assert_eq!(ar.reason.as_deref(), Some("auth_required"));
            }
            other => panic!("expected auth_required denial, got {other:?}"),
        }
        assert_eq!(read_hits.load(Ordering::SeqCst), 1);

        sd.trigger();
        handle.join().expect("join daemon");
        mock.finish();
    }

    #[test]
    fn rav49_readonly_automation_research_and_public_open_visible() {
        use ravel_ipc::{
            AgentResponse, ClickRequest, NavigateRequest, OpenTabRequest, OpenVisibleRequest,
            OpenVisibleResponse, WaitRequest,
        };

        let dir = tempfile::tempdir().expect("tempdir");
        let daemon_sock = dir.path().join("daemon.sock");
        let mock = MockIpcServer::bind(dir.path().join("automation.sock"), move |req| {
            match req.command {
                Command::OpenVisible(ov) => ResponseEnvelope::ok(
                    req.id,
                    ResponsePayload::OpenedVisible(OpenVisibleResponse {
                        ok: true,
                        status: "ok".to_owned(),
                        reason: None,
                        message: None,
                        space: ov.space,
                        space_id: Some("automation".to_owned()),
                        tab_id: Some(11),
                        url: Some(ov.url),
                        attention_requested: Some(true),
                    }),
                ),
                _ => ResponseEnvelope::ok(
                    req.id,
                    ResponsePayload::Agent(Box::new(AgentResponse {
                        ok: true,
                        status: "ok".to_owned(),
                        reason: None,
                        message: None,
                        space: Some("Automation".to_owned()),
                        space_id: Some("automation".to_owned()),
                        tab_id: Some(12),
                        ..Default::default()
                    })),
                ),
            }
        });

        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            default_trust = "off"

            [automation.spaces.automation]
            trust = "read-only"
            logins = "sandboxed"
            web = "public"
            allowed_domains = ["netflix.com"]

            [automation.spaces.restricted]
            trust = "read-only"
            logins = "sandboxed"
            web = "allowed-only"
            allowed_domains = ["netflix.com"]

            [automation.spaces.work_off]
            trust = "full-control"
            logins = "shared"
            allow_agent_auth = false
            web = "public"

            [automation.spaces.work_off_restricted]
            trust = "full-control"
            logins = "shared"
            allow_agent_auth = false
            web = "allowed-only"
            "#,
        )
        .expect("parse cfg");

        let server = DaemonServer::bind(
            daemon_sock.clone(),
            cfg,
            Arc::new(FakeEngine),
            DaemonServerOptions {
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Custom(mock.path.clone()),
                ..Default::default()
            },
        )
        .expect("bind server");
        let sd = server.shutdown_handle();
        let handle = thread::spawn(move || server.run().expect("run server"));

        // 1. Read-only + Sandboxed + web=public Automation Space forwards OpenTab (https & http),
        // Navigate, Wait, CloseTab for non-allowlisted public sites, plus OpenVisible (https).
        for (id, cmd) in [
            (
                1,
                Command::OpenTab(OpenTabRequest {
                    url: "https://research-public.example/article".to_owned(),
                    space: Some("Automation".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
            (
                2,
                Command::OpenTab(OpenTabRequest {
                    url: "http://research-http.example/article".to_owned(),
                    space: Some("Automation".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
            (
                3,
                Command::Navigate(NavigateRequest {
                    tab_id: "12".to_owned(),
                    url: "https://research-next.example/page2".to_owned(),
                    space: Some("Automation".to_owned()),
                }),
            ),
            (
                4,
                Command::Wait(WaitRequest {
                    tab_id: Some("12".to_owned()),
                    space: Some("Automation".to_owned()),
                    ms: Some(25),
                    ..Default::default()
                }),
            ),
            (
                5,
                Command::CloseTab(CloseTabRequest {
                    tab_id: "12".to_owned(),
                    space: Some("Automation".to_owned()),
                }),
            ),
        ] {
            let resp = send_ipc(&daemon_sock, &RequestEnvelope::new(id, cmd));
            match resp.result {
                ResponseResult::Ok {
                    payload: ResponsePayload::Agent(ar),
                } => assert!(ar.ok, "cmd {id} should forward ok, got {ar:?}"),
                other => panic!("cmd {id} unexpected: {other:?}"),
            }
        }
        let ov_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                6,
                Command::OpenVisible(OpenVisibleRequest {
                    url: "https://store.minisforum.com/products/ms-a2".to_owned(),
                    space: Some("Automation".to_owned()),
                }),
            ),
        );
        match ov_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::OpenedVisible(ov),
            } => assert!(ov.ok, "open_visible public https should succeed: {ov:?}"),
            other => panic!("open_visible unexpected: {other:?}"),
        }
        assert_eq!(mock.hits(), 6);

        // 2. Click stays refused with plain Full-control message naming Settings > Automation.
        let click_resp = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                7,
                Command::Click(ClickRequest {
                    tab_id: Some("12".to_owned()),
                    space: Some("Automation".to_owned()),
                    ref_id: None,
                    selector: Some("#go".to_owned()),
                }),
            ),
        );
        match click_resp.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
                let msg = ar.message.as_deref().unwrap_or("");
                assert!(
                    msg.contains("Settings > Automation") && msg.contains("Full"),
                    "{msg}"
                );
            }
            other => panic!("expected read_only_violation, got {other:?}"),
        }

        // 3. web=allowed-only refuses non-allowlisted public site on open_visible (naming the switch),
        // and non-Automation Read-only Space still refuses open_tab.
        let web_off = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                8,
                Command::OpenTab(OpenTabRequest {
                    url: "https://research-public.example/article".to_owned(),
                    space: Some("restricted".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
        );
        match web_off.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert_eq!(ar.reason.as_deref(), Some("read_only_violation"));
            }
            other => panic!("expected restricted read_only_violation, got {other:?}"),
        }
        let ov_web_off = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                12,
                Command::OpenVisible(OpenVisibleRequest {
                    url: "https://store.minisforum.com/".to_owned(),
                    space: Some("restricted".to_owned()),
                }),
            ),
        );
        match ov_web_off.result {
            ResponseResult::Ok {
                payload: ResponsePayload::OpenedVisible(ov),
            } => {
                assert_eq!(ov.reason.as_deref(), Some("domain_not_allowed"));
                let msg = ov.message.as_deref().unwrap_or("");
                assert!(
                    msg.contains("Let agents browse public websites"),
                    "expected switch name in open_visible refusal: {msg}"
                );
            }
            other => panic!("expected restricted open_visible domain_not_allowed, got {other:?}"),
        }

        // 4. Local/private targets refused before touching automation.sock.
        for (id, bad_url) in [
            (9, "http://192.168.1.1/"),
            (10, "http://localhost:8080/"),
            (11, "file:///etc/passwd"),
        ] {
            let resp = send_ipc(
                &daemon_sock,
                &RequestEnvelope::new(
                    id,
                    Command::OpenTab(OpenTabRequest {
                        url: bad_url.to_owned(),
                        space: Some("Automation".to_owned()),
                        leave_for_user: false,
                        agent_name: None,
                    }),
                ),
            );
            match resp.result {
                ResponseResult::Ok {
                    payload: ResponsePayload::Agent(ar),
                } => assert_eq!(
                    ar.reason.as_deref(),
                    Some("domain_not_allowed"),
                    "{bad_url}"
                ),
                other => panic!("expected domain_not_allowed for {bad_url}, got {other:?}"),
            }
        }
        // 5. Logins=Off spaces never say "Share saved logins" in refusal text.
        let work_off_pub = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                13,
                Command::OpenTab(OpenTabRequest {
                    url: "https://en.wikipedia.org/".to_owned(),
                    space: Some("work_off".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
        );
        match work_off_pub.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert_eq!(ar.reason.as_deref(), Some("domain_not_allowed"));
                let msg = ar.message.as_deref().unwrap_or("");
                assert!(!msg.contains("Share saved logins"), "wrong label: {msg}");
                assert!(
                    msg.contains("Logins is set to Off")
                        && msg.contains("Sandboxed")
                        && msg.contains("Settings > Automation"),
                    "unexpected work_off msg: {msg}"
                );
            }
            other => panic!("expected work_off domain_not_allowed, got {other:?}"),
        }
        let work_off_restricted = send_ipc(
            &daemon_sock,
            &RequestEnvelope::new(
                14,
                Command::OpenTab(OpenTabRequest {
                    url: "https://en.wikipedia.org/".to_owned(),
                    space: Some("work_off_restricted".to_owned()),
                    leave_for_user: false,
                    agent_name: None,
                }),
            ),
        );
        match work_off_restricted.result {
            ResponseResult::Ok {
                payload: ResponsePayload::Agent(ar),
            } => {
                assert_eq!(ar.reason.as_deref(), Some("domain_not_allowed"));
                let msg = ar.message.as_deref().unwrap_or("");
                assert!(!msg.contains("Share saved logins"), "wrong label: {msg}");
                assert!(
                    msg.contains("Logins is set to Off")
                        && msg.contains("Let agents browse public websites")
                        && msg.contains("Sandboxed"),
                    "unexpected work_off_restricted msg: {msg}"
                );
            }
            other => panic!("expected work_off_restricted domain_not_allowed, got {other:?}"),
        }
        assert_eq!(mock.hits(), 6, "refused calls must not hit mock socket");

        sd.trigger();
        handle.join().expect("join daemon");
        mock.finish();
    }
}
