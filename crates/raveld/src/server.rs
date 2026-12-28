use crate::engine::{EngineBridge, EngineError, VisibleProcess};
use ravel_ipc::{
    check_public_web_url, discover_launchers, ensure_socket_dir, host_matches_automation_allowlist,
    is_allowed_automation_key, is_mutating_automation_action, normalize_space_automation_key,
    read_bounded_line, resolve_automation_socket_path, resolve_effective_palette_provider,
    resolve_palette_socket_path, slugify_space_name, validate_auth_http_url, validate_url,
    validate_visible_url, verify_socket_file, write_ndjson_frame, AgentResponse, AuthReadResponse,
    AutomationTrust, Command, EffectiveSpaceAutomation, ErrorCode, FrameError, OpenRequest,
    OpenVisibleRequest, OpenVisibleResponse, PaletteExecRequest, PaletteItem, PaletteItemKind,
    PaletteListRequest, PathError, RavelConfig, ReadFormat, ReadRequest, RequestEnvelope,
    ResponseEnvelope, ResponsePayload, ResponseResult, SnapshotRequest, SpaceActionRequest,
    TabInfo, TabMode, MAX_FRAME_BYTES, PROTOCOL_VERSION, SOCKET_FILE_MODE,
};
use std::collections::BTreeMap;
use std::fs;
use std::io::{self, BufReader, BufWriter, ErrorKind};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::fs::{FileTypeExt, MetadataExt, PermissionsExt};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, RwLock};
use std::thread;
use std::time::{Duration, SystemTime};
use thiserror::Error;

/// Requests handled at the same time (a headless read can take a while).
const MAX_CONCURRENT_CLIENTS: usize = 32;
/// RAV-57 L1: connections still waiting for (or sending) a request. When a new connection would
/// go over this, the oldest waiting one is closed, so idle or slow clients can never lock
/// others out.
const MAX_PENDING_CLIENTS: usize = 16;
/// RAV-57 L1: connection threads in total. A thread blocked writing a large answer to a client
/// that never reads is neither pending nor busy; this caps those too. New connections over it
/// are closed at once.
const MAX_CLIENT_THREADS: usize = 64;
/// How long a connection may sit idle before sending its next request.
const CLIENT_IDLE_TIMEOUT: Duration = Duration::from_secs(30);
/// RAV-57 L1: once a request's first byte arrives, the whole line must arrive within this time,
/// however slowly it drips.
const REQUEST_READ_DEADLINE: Duration = Duration::from_secs(10);
const CLIENT_WRITE_TIMEOUT: Duration = Duration::from_secs(30);
// Allow the shell's 35 s operation deadline to expire and its reply to arrive.
const AUTOMATION_IO_TIMEOUT: Duration = Duration::from_secs(40);
const STALE_PROBE_TIMEOUT: Duration = Duration::from_millis(500);

static SIGNAL_PIPE_WRITE_FD: AtomicI32 = AtomicI32::new(-1);
static TMP_SOCKET_COUNTER: AtomicU64 = AtomicU64::new(1);

/// Errors encountered while preparing, binding, or running the Unix socket server.
#[derive(Debug, Error)]
pub enum ServerError {
    #[error(transparent)]
    Path(#[from] PathError),
    #[error("another raveld instance is already listening on '{0}'")]
    AlreadyRunning(PathBuf),
    #[error("refusing to bind over non-socket path '{0}'")]
    NotASocket(PathBuf),
    #[error("failed to bind Unix socket at '{path}': {source}")]
    Bind {
        path: PathBuf,
        #[source]
        source: io::Error,
    },
    #[error("OS I/O error: {0}")]
    Io(#[from] io::Error),
}

/// Handle allowing programmatic shutdown of a running [`DaemonServer`] (e.g. in tests).
#[derive(Clone)]
pub struct ShutdownHandle {
    triggered: Arc<AtomicBool>,
    write_fd: Arc<Mutex<Option<OwnedFd>>>,
}

impl ShutdownHandle {
    /// Signals the server accept loop to wake up and exit cleanly.
    pub fn trigger(&self) {
        self.triggered.store(true, Ordering::Release);
        if let Ok(guard) = self.write_fd.lock() {
            if let Some(ref fd) = *guard {
                let byte: u8 = 1;
                // SAFETY: writing a single byte to our own non-blocking pipe fd.
                unsafe {
                    libc::write(fd.as_raw_fd(), (&raw const byte).cast::<libc::c_void>(), 1);
                }
            }
        }
    }

    #[must_use]
    pub fn is_triggered(&self) -> bool {
        self.triggered.load(Ordering::Acquire)
    }
}

struct TabEntry {
    tab_id: String,
    url: String,
    title: String,
    mode: TabMode,
    workspace: String,
    visible_process: Option<VisibleProcess>,
}

impl TabEntry {
    fn to_info(&self) -> TabInfo {
        TabInfo {
            tab_id: self.tab_id.clone(),
            url: self.url.clone(),
            title: self.title.clone(),
            mode: self.mode,
            workspace: self.workspace.clone(),
        }
    }
}

struct TabRegistry {
    next_id: u64,
    tabs: BTreeMap<String, TabEntry>,
    active_tab_id: Option<String>,
}

impl TabRegistry {
    fn new() -> Self {
        Self {
            next_id: 1,
            tabs: BTreeMap::new(),
            active_tab_id: None,
        }
    }

    fn insert(
        &mut self,
        url: String,
        title: String,
        mode: TabMode,
        workspace: String,
        visible_process: Option<VisibleProcess>,
    ) -> TabInfo {
        let id = format!("tab_{}", self.next_id);
        self.next_id += 1;
        let entry = TabEntry {
            tab_id: id.clone(),
            url,
            title,
            mode,
            workspace,
            visible_process,
        };
        let info = entry.to_info();
        self.tabs.insert(id.clone(), entry);
        self.active_tab_id = Some(id);
        info
    }

    fn resolve_target(&self, tab_id: Option<&str>) -> Option<(String, String)> {
        let key = match tab_id {
            Some(id) => id,
            None => self.active_tab_id.as_deref()?,
        };
        self.tabs
            .get(key)
            .map(|entry| (entry.tab_id.clone(), entry.url.clone()))
    }

    fn update_metadata(&mut self, tab_id: &str, url: &str, title: &str) {
        if let Some(entry) = self.tabs.get_mut(tab_id) {
            entry.url = url.to_owned();
            if !title.is_empty() {
                entry.title = title.to_owned();
            }
        }
    }

    fn set_active(&mut self, tab_id: &str) -> bool {
        if self.tabs.contains_key(tab_id) {
            self.active_tab_id = Some(tab_id.to_owned());
            true
        } else {
            false
        }
    }

    fn active_tab_id(&self) -> Option<&str> {
        self.active_tab_id.as_deref()
    }

    fn close(&mut self, tab_id: &str) -> Option<TabEntry> {
        let removed = self.tabs.remove(tab_id)?;
        if self.active_tab_id.as_deref() == Some(tab_id) {
            self.active_tab_id = self.tabs.keys().next_back().cloned();
        }
        Some(removed)
    }

    fn list(&mut self) -> Vec<TabInfo> {
        self.reap_exited_visible_processes();
        self.tabs.values().map(TabEntry::to_info).collect()
    }

    fn stats(&mut self) -> (usize, bool) {
        self.reap_exited_visible_processes();
        let shell_connected = self
            .tabs
            .values()
            .any(|entry| entry.visible_process.is_some());
        (self.tabs.len(), shell_connected)
    }

    fn reap_exited_visible_processes(&mut self) {
        for entry in self.tabs.values_mut() {
            if let Some(ref mut proc) = entry.visible_process {
                if !proc.is_alive() {
                    entry.visible_process = None;
                }
            }
        }
    }

    fn terminate_all_visible(&mut self) {
        for entry in self.tabs.values_mut() {
            if let Some(mut proc) = entry.visible_process.take() {
                proc.terminate();
            }
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct ConfigFileStamp {
    exists: bool,
    dev: u64,
    ino: u64,
    len: u64,
    modified: Option<SystemTime>,
}

fn stat_config_file(path: &Path) -> ConfigFileStamp {
    match fs::metadata(path) {
        Ok(meta) => ConfigFileStamp {
            exists: true,
            dev: meta.dev(),
            ino: meta.ino(),
            len: meta.len(),
            modified: meta.modified().ok(),
        },
        Err(_) => ConfigFileStamp {
            exists: false,
            dev: 0,
            ino: 0,
            len: 0,
            modified: None,
        },
    }
}

/// Controls how `raveld` locates the live `ravel-shell` Palette Provider socket (`palette.sock`).
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub enum PaletteSocketTarget {
    /// Resolve `$RAVEL_PALETTE_SOCKET` or `$XDG_RUNTIME_DIR/ravel/palette.sock` dynamically.
    #[default]
    Auto,
    /// Never forward to an external `palette.sock` (always use `raveld`'s own fallback state).
    Disabled,
    /// Forward strictly to this explicit Unix socket path (used for isolated testing / custom setups).
    Custom(PathBuf),
}

/// Controls how `raveld` locates the live `ravel-shell` opt-in Automation socket (`automation.sock`).
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub enum AutomationSocketTarget {
    /// Resolve `$RAVEL_AUTOMATION_SOCKET` or `$XDG_RUNTIME_DIR/ravel/automation.sock` dynamically.
    #[default]
    Auto,
    /// Never forward to an external `automation.sock` (always return `shell_not_running` when needed).
    Disabled,
    /// Forward strictly to this explicit Unix socket path (used for isolated testing / custom setups).
    Custom(PathBuf),
}

#[derive(Debug, Error)]
enum ForwardError {
    #[error("live Ravel browser window is not running (automation socket unavailable)")]
    NotRunning,
    #[error("timed out communicating with the live Ravel browser")]
    Timeout,
    #[error("Ravel automation message exceeds the {limit} byte limit")]
    FrameTooLarge { limit: usize },
    #[error("invalid Ravel automation message: {0}")]
    ProtocolError(String),
    #[error("could not communicate with the live Ravel browser: {0}")]
    IoError(String),
}

impl ForwardError {
    fn reason(&self) -> &'static str {
        match self {
            Self::NotRunning => "shell_not_running",
            Self::Timeout => "shell_timeout",
            Self::FrameTooLarge { .. } => "shell_frame_too_large",
            Self::ProtocolError(_) => "shell_protocol_error",
            Self::IoError(_) => "shell_io_error",
        }
    }

    fn auth_response(
        self,
        id: u64,
        space: Option<String>,
        url: Option<String>,
    ) -> ResponseEnvelope {
        ResponseEnvelope::ok(
            id,
            ResponsePayload::AuthRead(Box::new(AuthReadResponse::error(
                self.reason(),
                self.to_string(),
                space,
                url,
            ))),
        )
    }
}

impl From<io::Error> for ForwardError {
    fn from(err: io::Error) -> Self {
        match err.kind() {
            ErrorKind::TimedOut | ErrorKind::WouldBlock => Self::Timeout,
            _ => Self::IoError(err.to_string()),
        }
    }
}

impl From<FrameError> for ForwardError {
    fn from(err: FrameError) -> Self {
        match err {
            FrameError::TooLarge { limit } => Self::FrameTooLarge { limit },
            FrameError::Io(err) => err.into(),
            FrameError::InvalidUtf8(_) | FrameError::Json(_) => {
                Self::ProtocolError(err.to_string())
            }
        }
    }
}

struct DaemonState {
    config: RwLock<RavelConfig>,
    config_path: Option<PathBuf>,
    cli_enable_automation: bool,
    socket_path: PathBuf,
    palette_socket_target: PaletteSocketTarget,
    automation_socket_target: AutomationSocketTarget,
    daemon_pid: u32,
    engine: Arc<dyn EngineBridge>,
    tabs: Mutex<TabRegistry>,
}

impl DaemonState {
    fn snapshot_config(&self) -> RavelConfig {
        self.config.read().expect("config lock poisoned").clone()
    }

    fn effective_automation_enabled(&self, cfg: &RavelConfig) -> bool {
        self.cli_enable_automation || cfg.automation.enabled
    }

    fn reload_config_if_valid(&self) {
        let Some(ref path) = self.config_path else {
            return;
        };
        match RavelConfig::load_from_path_compat(path) {
            Ok(loaded) => {
                if let Some(warning) = loaded.warning_message() {
                    eprintln!("raveld: {warning}");
                }
                let mut guard = self.config.write().expect("config lock poisoned");
                if *guard != loaded.config {
                    *guard = loaded.config;
                    eprintln!("raveld: reloaded configuration from {}", path.display());
                }
            }
            Err(err) => {
                eprintln!(
                    "raveld: ignoring invalid config.toml update ({err}); keeping previous settings"
                );
            }
        }
    }

    fn handle_request(&self, req: RequestEnvelope) -> ResponseEnvelope {
        if let Err(err) = req.validate_version() {
            return ResponseEnvelope::error(req.id, ErrorCode::ProtocolMismatch, err.to_string());
        }

        let cfg = self.snapshot_config();
        let automation_enabled = self.effective_automation_enabled(&cfg);

        match req.command {
            Command::Ping => self.handle_ping(req.id, automation_enabled),
            Command::Status => self.handle_status(req.id, &cfg, automation_enabled),
            Command::Open(open) => {
                if !automation_enabled {
                    return ResponseEnvelope::error(
                        req.id,
                        ErrorCode::AutomationDisabled,
                        "local automation was disabled in config.toml".to_owned(),
                    );
                }
                self.handle_open(req.id, open, &cfg)
            }
            Command::OpenVisible(open_vis) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::OpenedVisible(OpenVisibleResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            open_vis.space,
                            Some(open_vis.url),
                        )),
                    );
                }
                self.handle_open_visible(req.id, open_vis, &cfg)
            }
            Command::Read(read) => {
                let is_live_tab = read.tab_id.as_deref().is_some_and(|t| {
                    let trimmed = t.trim();
                    !trimmed.is_empty() && trimmed.bytes().all(|b| b.is_ascii_digit())
                });
                let has_space = read.space.as_deref().is_some_and(|s| !s.trim().is_empty())
                    || read
                        .space_id
                        .as_deref()
                        .is_some_and(|s| !s.trim().is_empty());

                // F2: Never silently upgrade non-`--auth` Space reads (without a live tab_id)
                // into signed-in reads that inject Space cookies.
                if !read.auth && !is_live_tab && has_space {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                            "auth_required",
                            "signed-in Space reads require --auth / auth=true (never silently injects Space cookies)",
                            read.space,
                            read.url,
                        ))),
                    );
                }

                if is_live_tab {
                    if !automation_enabled {
                        return ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                                "automation_disabled",
                                "local automation is disabled in config.toml",
                                read.space,
                                read.url,
                            ))),
                        );
                    }
                    return self.handle_live_tab_read(req.id, read);
                }

                if read.auth {
                    if !automation_enabled {
                        return ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                                "automation_disabled",
                                "local automation is disabled in config.toml",
                                read.space,
                                read.url,
                            ))),
                        );
                    }
                    if read.url.as_deref().is_some_and(|u| !u.trim().is_empty()) {
                        return self.handle_auth_read(req.id, read, &cfg);
                    }
                    return self.handle_live_tab_read(req.id, read);
                }

                if !automation_enabled {
                    return ResponseEnvelope::error(
                        req.id,
                        ErrorCode::AutomationDisabled,
                        "local automation was disabled in config.toml".to_owned(),
                    );
                }
                self.handle_read(req.id, read)
            }
            Command::SpaceAction(action_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            Some(action_req.space),
                            None,
                        ))),
                    );
                }
                self.handle_space_action(req.id, action_req, &cfg)
            }
            Command::Snapshot(snap) => {
                if !automation_enabled {
                    if snap.space.is_some() {
                        return ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::Agent(Box::new(AgentResponse::denied(
                                "automation_disabled",
                                "local automation is disabled in config.toml",
                                snap.space,
                                snap.url,
                            ))),
                        );
                    }
                    return ResponseEnvelope::error(
                        req.id,
                        ErrorCode::AutomationDisabled,
                        "local automation was disabled in config.toml".to_owned(),
                    );
                }
                let live_target = snap.space.is_some()
                    || (snap.url.is_none()
                        && snap.tab_id.as_deref().is_some_and(|t| {
                            !t.is_empty() && t.chars().all(|c| c.is_ascii_digit())
                        }));
                if live_target {
                    let space = snap.space.clone();
                    return self.handle_live_agent_command(
                        req.id,
                        Command::Snapshot(snap),
                        space.as_deref(),
                        None,
                        false,
                        &cfg,
                    );
                }
                self.handle_snapshot(req.id, snap)
            }
            Command::Tabs(tabs_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            tabs_req.space,
                            None,
                        ))),
                    );
                }
                let space = tabs_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Tabs(tabs_req),
                    space.as_deref(),
                    None,
                    false,
                    &cfg,
                )
            }
            Command::Click(click_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            click_req.space,
                            None,
                        ))),
                    );
                }
                let space = click_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Click(click_req),
                    space.as_deref(),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::Fill(fill_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            fill_req.space,
                            None,
                        ))),
                    );
                }
                let space = fill_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Fill(fill_req),
                    space.as_deref(),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::Upload(upload_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            upload_req.space,
                            None,
                        ))),
                    );
                }
                let space = upload_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Upload(upload_req),
                    space.as_deref(),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::Type(type_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            type_req.space,
                            None,
                        ))),
                    );
                }
                let space = type_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Type(type_req),
                    space.as_deref(),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::Key(key_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            key_req.space,
                            None,
                        ))),
                    );
                }
                if !is_allowed_automation_key(key_req.key.trim()) {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "invalid_key",
                            format!("key '{}' is not in the safe allow-list", key_req.key),
                            key_req.space,
                            None,
                        ))),
                    );
                }
                let space = key_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Key(key_req),
                    space.as_deref(),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::Screenshot(ss_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            ss_req.space,
                            None,
                        ))),
                    );
                }
                let space = ss_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Screenshot(ss_req),
                    space.as_deref(),
                    None,
                    false,
                    &cfg,
                )
            }
            Command::Wait(wait_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            wait_req.space,
                            None,
                        ))),
                    );
                }
                let space = wait_req.space.clone();
                let require_full = space
                    .as_deref()
                    .is_some_and(|s| !s.trim().is_empty() && !is_automation_space_key(s));
                self.handle_live_agent_command(
                    req.id,
                    Command::Wait(wait_req),
                    space.as_deref(),
                    None,
                    require_full,
                    &cfg,
                )
            }
            Command::Console(console_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            console_req.space,
                            None,
                        ))),
                    );
                }
                let space = console_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::Console(console_req),
                    space.as_deref(),
                    None,
                    false,
                    &cfg,
                )
            }
            Command::Crashes(crashes_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            None,
                            None,
                        ))),
                    );
                }
                self.handle_live_agent_command(
                    req.id,
                    Command::Crashes(crashes_req),
                    None,
                    None,
                    false,
                    &cfg,
                )
            }
            Command::Split(mut split_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            split_req.space,
                            split_req.url,
                        ))),
                    );
                }
                let url_host = if let Some(ref raw_url) = split_req.url {
                    match validate_auth_http_url(raw_url) {
                        Ok((norm, host)) => {
                            split_req.url = Some(norm);
                            Some(host)
                        }
                        Err(msg) => {
                            return ResponseEnvelope::ok(
                                req.id,
                                ResponsePayload::Agent(Box::new(AgentResponse::denied(
                                    "domain_not_allowed",
                                    msg,
                                    split_req.space,
                                    split_req.url,
                                ))),
                            );
                        }
                    }
                } else {
                    None
                };
                let space = split_req.space.clone();
                let url_norm = split_req.url.clone();
                let url_pair = url_norm.as_deref().zip(url_host.as_deref());
                self.handle_live_agent_command(
                    req.id,
                    Command::Split(split_req),
                    space.as_deref(),
                    url_pair,
                    true,
                    &cfg,
                )
            }
            Command::SwitchSpace(sw_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            Some(sw_req.space),
                            None,
                        ))),
                    );
                }
                let space = sw_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::SwitchSpace(sw_req),
                    Some(&space),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::SleepTab(sleep_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            sleep_req.space,
                            None,
                        ))),
                    );
                }
                let space = sleep_req.space.clone();
                self.handle_live_agent_command(
                    req.id,
                    Command::SleepTab(sleep_req),
                    space.as_deref(),
                    None,
                    true,
                    &cfg,
                )
            }
            Command::LeaveForUser(leave_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            leave_req.space,
                            None,
                        ))),
                    );
                }
                let space = leave_req.space.clone();
                let require_full = space
                    .as_deref()
                    .is_some_and(|s| !s.trim().is_empty() && !is_automation_space_key(s));
                self.handle_live_agent_command(
                    req.id,
                    Command::LeaveForUser(leave_req),
                    space.as_deref(),
                    None,
                    require_full,
                    &cfg,
                )
            }
            Command::OpenTab(mut open_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            open_req.space,
                            None,
                        ))),
                    );
                }
                let (norm, host) = match validate_live_tab_url(&open_req.url) {
                    Ok(pair) => pair,
                    Err(msg) => {
                        return ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::Agent(Box::new(AgentResponse::denied(
                                "domain_not_allowed",
                                msg,
                                open_req.space,
                                None,
                            ))),
                        );
                    }
                };
                open_req.url = norm.clone();
                let space = open_req
                    .space
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .unwrap_or("automation")
                    .to_owned();
                let require_full = !is_automation_space_key(&space);
                self.handle_live_agent_command(
                    req.id,
                    Command::OpenTab(open_req),
                    Some(&space),
                    Some((&norm, &host)),
                    require_full,
                    &cfg,
                )
            }
            Command::Navigate(mut nav_req) => {
                if !automation_enabled {
                    return ResponseEnvelope::ok(
                        req.id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "automation_disabled",
                            "local automation is disabled in config.toml",
                            nav_req.space,
                            None,
                        ))),
                    );
                }
                let (norm, host) = match validate_live_tab_url(&nav_req.url) {
                    Ok(pair) => pair,
                    Err(msg) => {
                        return ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::Agent(Box::new(AgentResponse::denied(
                                "domain_not_allowed",
                                msg,
                                nav_req.space,
                                None,
                            ))),
                        );
                    }
                };
                nav_req.url = norm.clone();
                let space = nav_req.space.clone();
                let require_full = space
                    .as_deref()
                    .is_some_and(|s| !s.trim().is_empty() && !is_automation_space_key(s));
                self.handle_live_agent_command(
                    req.id,
                    Command::Navigate(nav_req),
                    space.as_deref(),
                    Some((&norm, &host)),
                    require_full,
                    &cfg,
                )
            }
            Command::ListTabs => {
                if !automation_enabled {
                    return ResponseEnvelope::error(
                        req.id,
                        ErrorCode::AutomationDisabled,
                        "local automation was disabled in config.toml".to_owned(),
                    );
                }
                self.handle_list_tabs(req.id)
            }
            Command::CloseTab(close) => {
                let is_live_tab_id =
                    !close.tab_id.is_empty() && close.tab_id.bytes().all(|b| b.is_ascii_digit());
                if !automation_enabled {
                    if is_live_tab_id {
                        return ResponseEnvelope::ok(
                            req.id,
                            ResponsePayload::Agent(Box::new(AgentResponse::denied(
                                "automation_disabled",
                                "local automation is disabled in config.toml",
                                close.space,
                                None,
                            ))),
                        );
                    }
                    return ResponseEnvelope::error(
                        req.id,
                        ErrorCode::AutomationDisabled,
                        "local automation was disabled in config.toml".to_owned(),
                    );
                }
                if is_live_tab_id {
                    let space = close.space.clone();
                    let require_full = space
                        .as_deref()
                        .is_some_and(|s| !s.trim().is_empty() && !is_automation_space_key(s));
                    return self.handle_live_agent_command(
                        req.id,
                        Command::CloseTab(close),
                        space.as_deref(),
                        None,
                        require_full,
                        &cfg,
                    );
                }
                self.handle_close_tab(req.id, &close.tab_id)
            }
            Command::PaletteList(list_req) => self.handle_palette_list(req.id, list_req, &cfg),
            Command::PaletteExec(exec_req) => self.handle_palette_exec(req.id, exec_req, &cfg),
            Command::PaletteLaunchers => self.handle_palette_launchers(req.id, &cfg),
        }
    }

    fn handle_ping(&self, id: u64, automation_enabled: bool) -> ResponseEnvelope {
        let (active_tabs, shell_connected) = self
            .tabs
            .lock()
            .expect("tab registry lock poisoned")
            .stats();

        ResponseEnvelope::ok(
            id,
            ResponsePayload::Pong {
                ok: true,
                version: ravel_ipc::build_version(),
                protocol_version: PROTOCOL_VERSION,
                daemon_pid: self.daemon_pid,
                socket_path: self.socket_path.display().to_string(),
                automation_enabled,
                active_tabs,
                shell_connected,
            },
        )
    }

    fn handle_status(
        &self,
        id: u64,
        cfg: &RavelConfig,
        automation_enabled: bool,
    ) -> ResponseEnvelope {
        let (active_tabs, shell_connected) = self
            .tabs
            .lock()
            .expect("tab registry lock poisoned")
            .stats();

        ResponseEnvelope::ok(
            id,
            ResponsePayload::Status {
                ok: true,
                version: ravel_ipc::build_version(),
                protocol_version: PROTOCOL_VERSION,
                daemon_pid: self.daemon_pid,
                socket_path: self.socket_path.display().to_string(),
                automation_enabled,
                active_tabs,
                shell_connected,
                default_workspace: cfg.workspaces.default_workspace.clone(),
            },
        )
    }

    fn handle_open(&self, id: u64, req: OpenRequest, cfg: &RavelConfig) -> ResponseEnvelope {
        let validated = match req.mode {
            TabMode::Offscreen => validate_url(&req.url),
            TabMode::Visible => validate_visible_url(&req.url),
        };
        let normalized_url = match validated {
            Ok(url) => url,
            Err(err) => return ResponseEnvelope::error(id, ErrorCode::InvalidUrl, err.to_string()),
        };

        let workspace = req
            .workspace
            .filter(|w| !w.trim().is_empty())
            .unwrap_or_else(|| cfg.workspaces.default_workspace.clone());

        match req.mode {
            TabMode::Offscreen => match self.engine.headless_check(&normalized_url) {
                Ok(checked) => {
                    let info = self
                        .tabs
                        .lock()
                        .expect("tab registry lock poisoned")
                        .insert(
                            checked.url,
                            checked.title,
                            TabMode::Offscreen,
                            workspace,
                            None,
                        );
                    ResponseEnvelope::ok(
                        id,
                        ResponsePayload::Opened {
                            tab_id: info.tab_id,
                            url: info.url,
                            title: info.title,
                            mode: info.mode,
                            workspace: info.workspace,
                        },
                    )
                }
                Err(err) => engine_error_response(id, err),
            },
            TabMode::Visible => match self.engine.spawn_visible(&normalized_url) {
                Ok(proc_handle) => {
                    let info = self
                        .tabs
                        .lock()
                        .expect("tab registry lock poisoned")
                        .insert(
                            normalized_url,
                            String::new(),
                            TabMode::Visible,
                            workspace,
                            Some(proc_handle),
                        );
                    ResponseEnvelope::ok(
                        id,
                        ResponsePayload::Opened {
                            tab_id: info.tab_id,
                            url: info.url,
                            title: info.title,
                            mode: info.mode,
                            workspace: info.workspace,
                        },
                    )
                }
                Err(err) => engine_error_response(id, err),
            },
        }
    }

    fn handle_read(&self, id: u64, req: ReadRequest) -> ResponseEnvelope {
        let (resolved_tab_id, target_url) =
            match self.resolve_url_or_tab(req.url.as_deref(), req.tab_id.as_deref()) {
                Ok(pair) => pair,
                Err((code, msg)) => return ResponseEnvelope::error(id, code, msg),
            };

        // RAV-49: an anonymous read (no Space) is a signed-out public-web read. Only public
        // http(s) sites; localhost, private/internal addresses (by name, literal or DNS
        // answer), file:, data: and ravel: are refused before the engine starts. The engine's
        // per-request network filter then enforces the same rule for every redirect hop,
        // subresource, fetch and WebSocket.
        if let Err(err) = self.engine.egress_policy().vet_url(&target_url) {
            return ResponseEnvelope::error(
                id,
                ErrorCode::DomainNotAllowed,
                format!(
                    "{}: {} ({ANONYMOUS_READ_RULE})",
                    err.reason(),
                    err.message()
                ),
            );
        }

        let extracted = match req.format {
            ReadFormat::Markdown => self
                .engine
                .headless_read(&target_url)
                .map(|o| (o.url, o.title, o.markdown)),
            ReadFormat::Text => self
                .engine
                .headless_check(&target_url)
                .map(|o| (o.url, o.title, o.text)),
        };

        match extracted {
            Ok((url, title, content)) => {
                if let Some(ref tid) = resolved_tab_id {
                    self.tabs
                        .lock()
                        .expect("tab registry lock poisoned")
                        .update_metadata(tid, &url, &title);
                }

                let (markdown, truncated) = match req.max_chars {
                    Some(limit) => truncate_chars(&content, limit),
                    None => (content, false),
                };

                ResponseEnvelope::ok(
                    id,
                    ResponsePayload::Read {
                        tab_id: resolved_tab_id,
                        url,
                        title,
                        markdown,
                        truncated,
                    },
                )
            }
            Err(err) => engine_error_response(id, err),
        }
    }

    fn handle_snapshot(&self, id: u64, req: SnapshotRequest) -> ResponseEnvelope {
        let (resolved_tab_id, target_url) =
            match self.resolve_url_or_tab(req.url.as_deref(), req.tab_id.as_deref()) {
                Ok(pair) => pair,
                Err((code, msg)) => return ResponseEnvelope::error(id, code, msg),
            };

        match self.engine.headless_snapshot(&target_url) {
            Ok(output) => {
                if let Some(ref tid) = resolved_tab_id {
                    self.tabs
                        .lock()
                        .expect("tab registry lock poisoned")
                        .update_metadata(tid, &output.url, &output.title);
                }

                let mut elements = if req.interactive_only {
                    output
                        .elements
                        .into_iter()
                        .filter(|el| el.interactive)
                        .collect()
                } else {
                    output.elements
                };

                let mut truncated = false;
                if let Some(limit) = req.max_elements {
                    if elements.len() > limit {
                        elements.truncate(limit);
                        truncated = true;
                    }
                }

                ResponseEnvelope::ok(
                    id,
                    ResponsePayload::Snapshot {
                        tab_id: resolved_tab_id,
                        url: output.url,
                        title: output.title,
                        elements,
                        truncated,
                    },
                )
            }
            Err(err) => engine_error_response(id, err),
        }
    }

    fn handle_list_tabs(&self, id: u64) -> ResponseEnvelope {
        let tabs = self.tabs.lock().expect("tab registry lock poisoned").list();
        ResponseEnvelope::ok(id, ResponsePayload::Tabs { tabs })
    }

    fn handle_close_tab(&self, id: u64, tab_id: &str) -> ResponseEnvelope {
        let removed = self
            .tabs
            .lock()
            .expect("tab registry lock poisoned")
            .close(tab_id);

        match removed {
            Some(mut entry) => {
                if let Some(mut proc) = entry.visible_process.take() {
                    proc.terminate();
                }
                ResponseEnvelope::ok(
                    id,
                    ResponsePayload::Closed {
                        tab_id: entry.tab_id,
                    },
                )
            }
            None => ResponseEnvelope::error(
                id,
                ErrorCode::TabNotFound,
                format!("no open tab with id '{tab_id}'"),
            ),
        }
    }

    fn forward_to_live_automation_socket(
        &self,
        req: &RequestEnvelope,
    ) -> Result<ResponseEnvelope, ForwardError> {
        let auto_path = match &self.automation_socket_target {
            AutomationSocketTarget::Disabled => return Err(ForwardError::NotRunning),
            AutomationSocketTarget::Custom(path) => path.clone(),
            AutomationSocketTarget::Auto => resolve_automation_socket_path()
                .map_err(|err| ForwardError::IoError(err.to_string()))?,
        };
        verify_socket_file(&auto_path).map_err(|err| match err {
            PathError::Io { source, .. } if source.kind() == ErrorKind::NotFound => {
                ForwardError::NotRunning
            }
            _ => ForwardError::IoError(err.to_string()),
        })?;
        let stream = UnixStream::connect(&auto_path).map_err(|err| match err.kind() {
            ErrorKind::NotFound | ErrorKind::ConnectionRefused => ForwardError::NotRunning,
            _ => err.into(),
        })?;
        Self::exchange_automation_request(stream, req, AUTOMATION_IO_TIMEOUT)
    }

    fn exchange_automation_request(
        stream: UnixStream,
        req: &RequestEnvelope,
        timeout: Duration,
    ) -> Result<ResponseEnvelope, ForwardError> {
        stream.set_read_timeout(Some(timeout))?;
        stream.set_write_timeout(Some(timeout))?;
        write_ndjson_frame(&mut BufWriter::new(&stream), req, MAX_FRAME_BYTES)?;
        let line =
            read_bounded_line(&mut BufReader::new(stream), MAX_FRAME_BYTES)?.ok_or_else(|| {
                ForwardError::IoError("browser closed the connection without replying".into())
            })?;
        let resp: ResponseEnvelope = serde_json::from_str(&line).map_err(FrameError::Json)?;
        resp.validate_version()
            .map_err(|err| ForwardError::ProtocolError(err.to_string()))?;
        Ok(resp)
    }

    fn handle_live_tab_read(&self, id: u64, req: ReadRequest) -> ResponseEnvelope {
        if let Some(ref raw_tab) = req.tab_id {
            let trimmed = raw_tab.trim();
            match trimmed.parse::<i64>() {
                Ok(tab_id) if tab_id >= 0 => {}
                _ => {
                    return ResponseEnvelope::ok(
                        id,
                        ResponsePayload::AuthRead(Box::new(AuthReadResponse::error(
                            "invalid_request",
                            format!("invalid live tab id '{raw_tab}'"),
                            req.space,
                            None,
                        ))),
                    );
                }
            }
        }

        let max_chars = req.max_chars;
        let space_for_err = req.space.clone();
        let forward_req = RequestEnvelope::new(
            id,
            Command::Read(ReadRequest {
                tab_id: req.tab_id.map(|t| t.trim().to_owned()),
                url: None,
                ..req
            }),
        );
        let mut resp = match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(err) => return err.auth_response(id, space_for_err, None),
        };

        if let Some(limit) = max_chars {
            if let ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ref mut auth_resp),
            } = resp.result
            {
                let mut truncated = auth_resp.truncated.unwrap_or(false);
                if let Some(ref md) = auth_resp.markdown {
                    let (cut, was_cut) = truncate_chars(md, limit);
                    auth_resp.markdown = Some(cut);
                    truncated |= was_cut;
                }
                if let Some(ref txt) = auth_resp.text {
                    let (cut, was_cut) = truncate_chars(txt, limit);
                    auth_resp.text = Some(cut);
                    truncated |= was_cut;
                }
                if truncated {
                    auth_resp.truncated = Some(true);
                }
            }
        }

        resp
    }

    fn handle_auth_read(&self, id: u64, req: ReadRequest, cfg: &RavelConfig) -> ResponseEnvelope {
        let space = req
            .space
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(str::to_owned);
        let Some(space_name) = space else {
            return ResponseEnvelope::ok(
                id,
                ResponsePayload::AuthRead(Box::new(AuthReadResponse::error(
                    "space_not_found",
                    "signed-in reads require --space <name>",
                    None,
                    req.url,
                ))),
            );
        };

        let Some(raw_url) = req.url.as_deref().map(str::trim).filter(|u| !u.is_empty()) else {
            return ResponseEnvelope::ok(
                id,
                ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                    "domain_not_allowed",
                    "signed-in reads require an http:// or https:// URL",
                    Some(space_name),
                    None,
                ))),
            );
        };

        let (normalized_url, host) = match validate_auth_http_url(raw_url) {
            Ok(pair) => pair,
            Err(msg) => {
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                        "domain_not_allowed",
                        msg,
                        Some(space_name),
                        Some(raw_url.to_owned()),
                    ))),
                );
            }
        };

        // Pre-check per-Space policy when config.toml has an explicit matching entry so
        // obviously denied reads fail fast even before contacting the live shell.
        let eff = cfg.effective_space_automation(&space_name);
        if eff.has_explicit_policy {
            let allow_auth = eff.logins.is_separate() || eff.configured_allow_agent_auth;
            if eff.trust == AutomationTrust::Off {
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                        "auth_not_allowed",
                        plain_space_off_msg(&space_name),
                        Some(space_name),
                        Some(normalized_url),
                    ))),
                );
            }
            if !allow_auth {
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                        "auth_not_allowed",
                        format!(
                            "Signed-in reads are off for {space_name}. Set {space_name} > Logins to Share saved logins in Settings > Automation, or turn on \"Let agents browse public websites\" to read public sites signed-out."
                        ),
                        Some(space_name),
                        Some(normalized_url),
                    ))),
                );
            }
            if eff.allowed_domains.is_empty()
                || !host_matches_automation_allowlist(&host, &eff.allowed_domains)
            {
                let msg = if eff.public_web {
                    format!(
                        "host '{host}' is not in Space '{space_name}' allowed_domains; signed-in reads only work on Allowed websites in Settings > Automation — omit auth (or pass auth=false) to read public sites signed-out"
                    )
                } else {
                    format!(
                        "host '{host}' is not in Space '{space_name}' allowed_domains; add it to Allowed websites in Settings > Automation for signed-in reads, or turn on \"Let agents browse public websites\" to read public sites signed-out"
                    )
                };
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                        "domain_not_allowed",
                        msg,
                        Some(space_name),
                        Some(normalized_url),
                    ))),
                );
            }
        }

        let max_chars = req.max_chars;
        let forward_req = RequestEnvelope::new(
            id,
            Command::Read(ReadRequest {
                url: Some(normalized_url.clone()),
                space: Some(space_name.clone()),
                ..req
            }),
        );

        let mut resp = match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(err) => return err.auth_response(id, Some(space_name), Some(normalized_url)),
        };

        if let Some(limit) = max_chars {
            if let ResponseResult::Ok {
                payload: ResponsePayload::AuthRead(ref mut auth_resp),
            } = resp.result
            {
                let mut truncated = auth_resp.truncated.unwrap_or(false);
                if let Some(ref md) = auth_resp.markdown {
                    let (cut, was_cut) = truncate_chars(md, limit);
                    auth_resp.markdown = Some(cut);
                    truncated |= was_cut;
                }
                if let Some(ref txt) = auth_resp.text {
                    let (cut, was_cut) = truncate_chars(txt, limit);
                    auth_resp.text = Some(cut);
                    truncated |= was_cut;
                }
                if truncated {
                    auth_resp.truncated = Some(true);
                }
            }
        }

        resp
    }

    fn handle_open_visible(
        &self,
        id: u64,
        req: OpenVisibleRequest,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        let space_name = req
            .space
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(str::to_owned)
            .unwrap_or_else(|| cfg.workspaces.default_workspace.clone());

        let (normalized_url, host) = match validate_auth_http_url(&req.url) {
            Ok(pair) => pair,
            Err(msg) => {
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::OpenedVisible(OpenVisibleResponse::denied(
                        "domain_not_allowed",
                        msg,
                        Some(space_name),
                        Some(req.url),
                    )),
                );
            }
        };

        // RAV-49: Allow public https:// links when "Let agents browse public websites" is on
        // (opened as a normal user tab, never granting the agent access to it). Local/private
        // addresses and allowed-only Spaces still require allowlisting.
        let eff = cfg.effective_space_automation(&space_name);
        let must_enforce_locally = eff.has_explicit_policy
            || cfg.automation.spaces.is_empty()
            || space_name.eq_ignore_ascii_case("default");
        if must_enforce_locally {
            if eff.trust == AutomationTrust::Off {
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::OpenedVisible(OpenVisibleResponse::denied(
                        "auth_not_allowed",
                        plain_space_off_msg(&space_name),
                        Some(space_name),
                        Some(normalized_url),
                    )),
                );
            }
            let is_public_https = normalized_url.to_ascii_lowercase().starts_with("https://")
                && check_public_web_url(&normalized_url).is_ok();
            if !(eff.public_web && is_public_https) {
                let allow_auth = eff.logins.is_separate() || eff.configured_allow_agent_auth;
                if !allow_auth {
                    let msg = if is_public_https {
                        format!(
                            "To let me open public links for you in {space_name} without adding each site, turn on Settings > Automation > {space_name} > \"Let agents browse public websites\"."
                        )
                    } else {
                        format!(
                            "Opening this link in {space_name} is not allowed while Logins is Off. To allow it, set {space_name} > Logins to Share saved logins in Settings > Automation and add the site to Allowed websites."
                        )
                    };
                    return ResponseEnvelope::ok(
                        id,
                        ResponsePayload::OpenedVisible(OpenVisibleResponse::denied(
                            "auth_not_allowed",
                            msg,
                            Some(space_name),
                            Some(normalized_url),
                        )),
                    );
                }
                if eff.allowed_domains.is_empty()
                    || !host_matches_automation_allowlist(&host, &eff.allowed_domains)
                {
                    let msg = if is_public_https {
                        format!(
                            "That public website is not in {space_name}'s Allowed websites. Turn on Settings > Automation > {space_name} > \"Let agents browse public websites\" to let me open public links for you without listing each one."
                        )
                    } else {
                        "Local, private, and internal addresses are blocked unless explicitly added to Allowed websites in Settings > Automation.".to_owned()
                    };
                    return ResponseEnvelope::ok(
                        id,
                        ResponsePayload::OpenedVisible(OpenVisibleResponse::denied(
                            "domain_not_allowed",
                            msg,
                            Some(space_name),
                            Some(normalized_url),
                        )),
                    );
                }
            }
        }

        let forward_req = RequestEnvelope::new(
            id,
            Command::OpenVisible(OpenVisibleRequest {
                url: normalized_url.clone(),
                space: Some(space_name.clone()),
            }),
        );
        match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(err) => ResponseEnvelope::ok(
                id,
                ResponsePayload::OpenedVisible(OpenVisibleResponse::error(
                    err.reason(),
                    err.to_string(),
                    Some(space_name),
                    Some(normalized_url),
                )),
            ),
        }
    }

    fn handle_space_action(
        &self,
        id: u64,
        req: SpaceActionRequest,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        let eff = cfg.effective_space_automation(&req.space);
        if eff.trust == AutomationTrust::Off {
            return ResponseEnvelope::ok(
                id,
                ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                    "auth_not_allowed",
                    plain_space_off_msg(&req.space),
                    Some(req.space),
                    None,
                ))),
            );
        }
        if eff.trust == AutomationTrust::ReadOnly && is_mutating_automation_action(&req.action) {
            return ResponseEnvelope::ok(
                id,
                ResponsePayload::AuthRead(Box::new(AuthReadResponse::denied(
                    "read_only_violation",
                    plain_read_only_msg(&req.space),
                    Some(req.space),
                    None,
                ))),
            );
        }

        let forward_req = RequestEnvelope::new(id, Command::SpaceAction(req.clone()));
        match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(err) => err.auth_response(id, Some(req.space), None),
        }
    }

    fn handle_live_agent_command(
        &self,
        id: u64,
        command: Command,
        space: Option<&str>,
        url_info: Option<(&str, &str)>,
        require_full_control: bool,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        if let Some(space_name) = space.map(str::trim).filter(|s| !s.is_empty()) {
            let eff = cfg.effective_space_automation(space_name);
            let must_enforce_locally = eff.has_explicit_policy
                || cfg.automation.spaces.is_empty()
                || space_name.eq_ignore_ascii_case("default");
            if must_enforce_locally {
                if eff.trust == AutomationTrust::Off {
                    return ResponseEnvelope::ok(
                        id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "space_trust_off",
                            plain_space_off_msg(space_name),
                            Some(space_name.to_owned()),
                            None,
                        ))),
                    );
                }
                if require_full_control && eff.trust != AutomationTrust::FullControl {
                    return ResponseEnvelope::ok(
                        id,
                        ResponsePayload::Agent(Box::new(AgentResponse::denied(
                            "read_only_violation",
                            plain_read_only_msg(space_name),
                            Some(space_name.to_owned()),
                            None,
                        ))),
                    );
                }
                if let Some((norm_url, host)) = url_info {
                    let allowlisted = validate_auth_http_url(norm_url).is_ok()
                        && !eff.allowed_domains.is_empty()
                        && host_matches_automation_allowlist(host, &eff.allowed_domains);
                    let public_allowed = space_allows_public_live_url(&eff, norm_url);
                    if !allowlisted && !public_allowed {
                        return ResponseEnvelope::ok(
                            id,
                            ResponsePayload::Agent(Box::new(AgentResponse::denied(
                                "domain_not_allowed",
                                plain_live_domain_denied_msg(&eff, space_name, host),
                                Some(space_name.to_owned()),
                                None,
                            ))),
                        );
                    }
                }
            }
        }

        let forward_req = RequestEnvelope::new(id, command);
        match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(ForwardError::NotRunning)
                if space.is_none() && matches!(forward_req.command, Command::Tabs(_)) =>
            {
                self.handle_list_tabs(id)
            }
            Err(err) => ResponseEnvelope::ok(
                id,
                ResponsePayload::Agent(Box::new(AgentResponse::error(
                    err.reason(),
                    err.to_string(),
                    space.map(str::to_owned),
                    None,
                ))),
            ),
        }
    }

    fn forward_to_live_palette_socket(&self, req: &RequestEnvelope) -> Option<ResponseEnvelope> {
        let palette_path = match &self.palette_socket_target {
            PaletteSocketTarget::Disabled => return None,
            PaletteSocketTarget::Custom(path) => path.clone(),
            PaletteSocketTarget::Auto => resolve_palette_socket_path().ok()?,
        };
        if verify_socket_file(&palette_path).is_err() {
            return None;
        }
        let stream = UnixStream::connect(&palette_path).ok()?;
        let timeout = Duration::from_secs(2);
        let _ = stream.set_read_timeout(Some(timeout));
        let _ = stream.set_write_timeout(Some(timeout));
        let write_stream = stream.try_clone().ok()?;
        let mut writer = BufWriter::new(write_stream);
        let mut reader = BufReader::new(stream);
        write_ndjson_frame(&mut writer, req, MAX_FRAME_BYTES).ok()?;
        let line = read_bounded_line(&mut reader, MAX_FRAME_BYTES).ok()??;
        let resp: ResponseEnvelope = serde_json::from_str(&line).ok()?;
        resp.validate_version().ok()?;
        Some(resp)
    }

    fn handle_palette_list(
        &self,
        id: u64,
        req: PaletteListRequest,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        if !cfg.palette.enabled {
            return ResponseEnvelope::error(
                id,
                ErrorCode::PaletteDisabled,
                "palette provider is disabled in config.toml ([palette] enabled = false)"
                    .to_owned(),
            );
        }

        let normalized_kind = match req.kind.trim().to_ascii_lowercase().as_str() {
            "" | "all" => "all",
            "tab" | "tabs" => "tab",
            "history" => "history",
            "space" | "spaces" => "space",
            "archive" | "archived" => "archive",
            "action" | "actions" => "action",
            other => {
                return ResponseEnvelope::error(
                    id,
                    ErrorCode::InvalidRequest,
                    format!("invalid palette kind '{other}'"),
                );
            }
        };

        let forward_env = RequestEnvelope::new(id, Command::PaletteList(req.clone()));
        if let Some(resp) = self.forward_to_live_palette_socket(&forward_env) {
            return resp;
        }

        let query_lower = req.query.trim().to_ascii_lowercase();
        let limit = if req.limit == 0 {
            40
        } else {
            req.limit.min(200)
        };
        let mut items = Vec::new();

        if normalized_kind == "all" || normalized_kind == "tab" {
            let mut reg = self.tabs.lock().expect("tab registry lock poisoned");
            let active_id = reg.active_tab_id().map(str::to_owned);
            for tab in reg.list() {
                let title = if tab.title.trim().is_empty() {
                    tab.url.clone()
                } else {
                    tab.title.clone()
                };
                let score = palette_fallback_score(&query_lower, &title, &tab.url, &tab.workspace);
                if score <= 0 {
                    continue;
                }
                let mut badges = Vec::new();
                if active_id.as_deref() == Some(tab.tab_id.as_str()) {
                    badges.push("Active".to_owned());
                }
                items.push(PaletteItem {
                    id: format!("tab:{}", tab.tab_id),
                    kind: PaletteItemKind::Tab,
                    title,
                    subtitle: tab.url,
                    workspace: tab.workspace,
                    workspace_accent: "#7AA2F7".to_owned(),
                    favicon: String::new(),
                    shortcut: String::new(),
                    badges,
                    score: score + 200,
                    kept_loaded: String::new(),
                    unloaded_reason: String::new(),
                });
            }
        }

        if normalized_kind == "all" || normalized_kind == "space" {
            let ws_name = cfg.workspaces.default_workspace.clone();
            let score = palette_fallback_score(&query_lower, &ws_name, "Space", &ws_name);
            if score > 0 {
                items.push(PaletteItem {
                    id: "space:default".to_owned(),
                    kind: PaletteItemKind::Space,
                    title: ws_name.clone(),
                    subtitle: "Default Space".to_owned(),
                    workspace: ws_name,
                    workspace_accent: "#7AA2F7".to_owned(),
                    favicon: String::new(),
                    shortcut: String::new(),
                    badges: vec!["Active".to_owned()],
                    score: score + 100,
                    kept_loaded: String::new(),
                    unloaded_reason: String::new(),
                });
            }
        }

        if normalized_kind == "all" || normalized_kind == "action" {
            for (slug, title, subtitle, shortcut) in [
                ("new-tab", "New Tab", "Open a fresh tab", "Ctrl+T"),
                (
                    "settings",
                    "Open Settings",
                    "Appearance, tabs, shortcuts, and launcher",
                    "Ctrl+,",
                ),
                (
                    "toggle-sidebar",
                    "Toggle Sidebar",
                    "Show or hide the tab sidebar",
                    cfg.keys.toggle_sidebar.as_str(),
                ),
                (
                    "toggle-theme",
                    "Switch Theme (Light / Dark / System)",
                    "Cycle Ravel's color scheme",
                    "",
                ),
                (
                    "open-peek",
                    "Open Mini Ravel",
                    "Open the floating quick-browse window",
                    "Ctrl+Shift+L",
                ),
            ] {
                let score = palette_fallback_score(&query_lower, title, subtitle, "Action");
                if score > 0 {
                    items.push(PaletteItem {
                        id: format!("action:{slug}"),
                        kind: PaletteItemKind::Action,
                        title: title.to_owned(),
                        subtitle: subtitle.to_owned(),
                        workspace: String::new(),
                        workspace_accent: String::new(),
                        favicon: String::new(),
                        shortcut: shortcut.to_owned(),
                        badges: Vec::new(),
                        score,
                        kept_loaded: String::new(),
                        unloaded_reason: String::new(),
                    });
                }
            }
        }

        items.sort_by(|a, b| b.score.cmp(&a.score).then_with(|| a.title.cmp(&b.title)));
        items.truncate(limit);

        ResponseEnvelope::ok(id, ResponsePayload::PaletteItems { items })
    }

    fn handle_palette_exec(
        &self,
        id: u64,
        req: PaletteExecRequest,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        if !cfg.palette.enabled {
            return ResponseEnvelope::error(
                id,
                ErrorCode::PaletteDisabled,
                "palette provider is disabled in config.toml ([palette] enabled = false)"
                    .to_owned(),
            );
        }

        let item_id = req.item_id.trim();
        if item_id.is_empty()
            || item_id.len() > 128
            || req.item_id.bytes().any(|b| b < 0x20 || b == 0x7f)
        {
            return ResponseEnvelope::error(
                id,
                ErrorCode::InvalidRequest,
                "invalid palette item_id".to_owned(),
            );
        }

        let forward_env = RequestEnvelope::new(id, Command::PaletteExec(req.clone()));
        if let Some(resp) = self.forward_to_live_palette_socket(&forward_env) {
            return resp;
        }

        if let Some(tab_key) = item_id.strip_prefix("tab:") {
            let mut reg = self.tabs.lock().expect("tab registry lock poisoned");
            if reg.set_active(tab_key) {
                return ResponseEnvelope::ok(
                    id,
                    ResponsePayload::PaletteExecuted {
                        item_id: item_id.to_owned(),
                        ok: true,
                        action: "activate_tab".to_owned(),
                        message: format!("Activated daemon-tracked tab {tab_key}"),
                    },
                );
            }
            return ResponseEnvelope::error(
                id,
                ErrorCode::TabNotFound,
                format!(
                    "no tracked tab '{tab_key}' (and ravel-shell palette socket is not running)"
                ),
            );
        }

        ResponseEnvelope::error(
            id,
            ErrorCode::InvalidRequest,
            format!("cannot execute '{item_id}' while ravel-shell is not running"),
        )
    }

    fn handle_palette_launchers(&self, id: u64, cfg: &RavelConfig) -> ResponseEnvelope {
        let forward_env = RequestEnvelope::new(id, Command::PaletteLaunchers);
        if let Some(resp) = self.forward_to_live_palette_socket(&forward_env) {
            return resp;
        }

        let launchers = discover_launchers();
        let (effective_provider, builtin_active) =
            resolve_effective_palette_provider(&cfg.palette, &launchers);
        ResponseEnvelope::ok(
            id,
            ResponsePayload::PaletteLaunchers {
                configured_provider: cfg.palette.provider.as_str().to_owned(),
                effective_provider,
                builtin_active,
                launchers,
            },
        )
    }

    fn resolve_url_or_tab(
        &self,
        url: Option<&str>,
        tab_id: Option<&str>,
    ) -> Result<(Option<String>, String), (ErrorCode, String)> {
        if let Some(raw_url) = url {
            let normalized =
                validate_url(raw_url).map_err(|err| (ErrorCode::InvalidUrl, err.to_string()))?;
            return Ok((None, normalized));
        }

        let registry = self.tabs.lock().expect("tab registry lock poisoned");
        match registry.resolve_target(tab_id) {
            Some((tid, url)) => Ok((Some(tid), url)),
            None => {
                let msg = match tab_id {
                    Some(id) => format!("no open tab with id '{id}'"),
                    None => "no open tabs available; pass a URL or open a tab first with `ravel open <url>`".to_owned(),
                };
                Err((ErrorCode::TabNotFound, msg))
            }
        }
    }
}

/// Agent-facing rule for anonymous (no Space) reads.
const ANONYMOUS_READ_RULE: &str = "reads without a Space only reach public websites, signed-out; localhost, private/internal network addresses, redirects or page requests to them, and file:, data: and ravel: URLs are always blocked";

fn is_automation_space_key(space: &str) -> bool {
    normalize_space_automation_key(space).is_ok_and(|k| k == "automation")
        || slugify_space_name(space) == "automation"
}

fn validate_live_tab_url(raw: &str) -> Result<(String, String), String> {
    validate_auth_http_url(raw)
        .or_else(|_| check_public_web_url(raw).map(|t| (t.url, t.host)))
        .map_err(|e| e.to_string())
}

fn space_allows_public_live_url(eff: &EffectiveSpaceAutomation, norm_url: &str) -> bool {
    eff.public_web && eff.logins.is_separate() && check_public_web_url(norm_url).is_ok()
}

fn plain_space_off_msg(space_name: &str) -> String {
    format!(
        "Access is turned off for {space_name}. To let agents use it, change {space_name} > Access from Off to Read-only or Full in Settings > Automation."
    )
}

fn plain_read_only_msg(space_name: &str) -> String {
    if is_automation_space_key(space_name) {
        "The Automation Space is set to Read-only, so I can open and read pages there but not click, type, or fill forms. To let me click or type, set Automation > Access to Full in Settings > Automation.".to_owned()
    } else {
        format!(
            "{space_name} is set to Read-only, so I can read pages there but not click, type, or change tabs. To let me interact there, set {space_name} > Access to Full in Settings > Automation."
        )
    }
}

fn plain_live_domain_denied_msg(
    eff: &EffectiveSpaceAutomation,
    space_name: &str,
    host: &str,
) -> String {
    let is_auto = is_automation_space_key(space_name);
    let logins = eff.effective_logins_str();
    let public_looking = check_public_web_url(&format!("https://{host}/")).is_ok();
    match logins {
        "shared" => {
            if eff.public_web {
                if is_auto {
                    "Automation is set to Share saved logins, so live tabs only open websites in Allowed websites. To read any public website signed out, use ravel_read, or set Automation > Logins to \"Its own, kept\" or Private in Settings > Automation.".to_owned()
                } else {
                    format!(
                        "{space_name} is set to Share saved logins, so live tabs only open websites in Allowed websites. To read any public website signed out, use ravel_read, or set {space_name} > Logins to Sandboxed (no logins) in Settings > Automation."
                    )
                }
            } else if public_looking {
                if is_auto {
                    "That website is not in Automation's Allowed websites. Add it to Allowed websites in Settings > Automation for signed-in access, or turn on \"Let agents browse public websites\" and set Automation > Logins to \"Its own, kept\" or Private to browse public websites without your logins.".to_owned()
                } else {
                    format!(
                        "That website is not in {space_name}'s Allowed websites. Add it to Allowed websites in Settings > Automation for signed-in access, or turn on \"Let agents browse public websites\" and set {space_name} > Logins to Sandboxed (no logins) to browse public websites signed out."
                    )
                }
            } else {
                "Local, private, and internal addresses are blocked unless explicitly added to Allowed websites in Settings > Automation.".to_owned()
            }
        }
        "off" if !is_auto => {
            if eff.public_web {
                format!(
                    "Logins is set to Off for {space_name}, so agents cannot browse live tabs in your signed-in session there. To read any public website signed out, use ravel_read, or set {space_name} > Logins to Sandboxed (no logins) in Settings > Automation (or use the Automation Space)."
                )
            } else if public_looking {
                format!(
                    "Logins is set to Off and public web browsing is turned off for {space_name}. To let agents browse public websites signed out there, turn on Settings > Automation > {space_name} > \"Let agents browse public websites\" and set {space_name} > Logins to Sandboxed (no logins) (or use the Automation Space)."
                )
            } else {
                format!(
                    "Logins is set to Off for {space_name}, and local, private, and internal addresses are blocked unless explicitly added to Allowed websites in Settings > Automation."
                )
            }
        }
        _ => {
            if eff.public_web {
                format!(
                    "Public websites are allowed in {space_name}, but local, private, and internal addresses (such as localhost, LAN IPs, file:, and ravel:) are always blocked."
                )
            } else if public_looking {
                format!(
                    "Public web browsing is turned off for {space_name}. Turn on Settings > Automation > {space_name} > \"Let agents browse public websites\" to open public websites signed out without listing each one."
                )
            } else {
                "Local, private, and internal addresses are blocked unless explicitly added to Allowed websites in Settings > Automation.".to_owned()
            }
        }
    }
}

fn engine_error_response(id: u64, err: EngineError) -> ResponseEnvelope {
    match err {
        EngineError::Timeout(_) => ResponseEnvelope::error(id, ErrorCode::Timeout, err.to_string()),
        EngineError::Blocked { reason, message } => ResponseEnvelope::error(
            id,
            ErrorCode::DomainNotAllowed,
            format!("{reason}: {message} (the page or a redirect left the public web; {ANONYMOUS_READ_RULE})"),
        ),
        _ => ResponseEnvelope::error(id, ErrorCode::EngineError, err.to_string()),
    }
}

fn truncate_chars(text: &str, max_chars: usize) -> (String, bool) {
    match text.char_indices().nth(max_chars) {
        Some((byte_idx, _)) => (text[..byte_idx].to_owned(), true),
        None => (text.to_owned(), false),
    }
}

fn palette_fallback_score(query_lower: &str, title: &str, subtitle: &str, workspace: &str) -> i32 {
    if query_lower.is_empty() {
        return 400;
    }
    let t = title.to_ascii_lowercase();
    if t == query_lower {
        return 1000;
    }
    if t.starts_with(query_lower) {
        return 850;
    }
    if t.contains(query_lower) {
        return 600;
    }
    let s = subtitle.to_ascii_lowercase();
    if s.contains(query_lower) {
        return 420;
    }
    let w = workspace.to_ascii_lowercase();
    if w.contains(query_lower) {
        return 320;
    }
    0
}

struct BoundSocket {
    listener: UnixListener,
    path: PathBuf,
    dev: u64,
    ino: u64,
}

impl Drop for BoundSocket {
    fn drop(&mut self) {
        if let Ok(meta) = fs::symlink_metadata(&self.path) {
            if meta.dev() == self.dev && meta.ino() == self.ino {
                let _ = fs::remove_file(&self.path);
            }
        }
    }
}

/// Local Unix socket server for `raveld`.
pub struct DaemonServer {
    bound: BoundSocket,
    state: Arc<DaemonState>,
    shutdown_read_fd: OwnedFd,
    signal_guard: Option<SignalGuard>,
    shutdown_handle: ShutdownHandle,
}

impl DaemonServer {
    /// Binds `$XDG_RUNTIME_DIR/ravel/socket` (or explicit `socket_path`) with
    /// `0700` parent directory and `0600` socket permissions, refusing to clobber
    /// any live `raveld` daemon.
    pub fn bind(
        socket_path: PathBuf,
        config: RavelConfig,
        engine: Arc<dyn EngineBridge>,
        install_signals: bool,
    ) -> Result<Self, ServerError> {
        Self::bind_with_config_watch(socket_path, config, None, true, engine, install_signals)
    }

    /// Binds `$XDG_RUNTIME_DIR/ravel/socket` and watches `config_path` (when provided) for live hot-reload.
    pub fn bind_with_config_watch(
        socket_path: PathBuf,
        config: RavelConfig,
        config_path: Option<PathBuf>,
        cli_enable_automation: bool,
        engine: Arc<dyn EngineBridge>,
        install_signals: bool,
    ) -> Result<Self, ServerError> {
        Self::bind_with_palette_target(
            socket_path,
            config,
            config_path,
            cli_enable_automation,
            PaletteSocketTarget::Auto,
            engine,
            install_signals,
        )
    }

    /// Binds `$XDG_RUNTIME_DIR/ravel/socket` with explicit control over palette socket forwarding.
    pub fn bind_with_palette_target(
        socket_path: PathBuf,
        config: RavelConfig,
        config_path: Option<PathBuf>,
        cli_enable_automation: bool,
        palette_socket_target: PaletteSocketTarget,
        engine: Arc<dyn EngineBridge>,
        install_signals: bool,
    ) -> Result<Self, ServerError> {
        Self::bind_with_socket_targets(
            socket_path,
            config,
            config_path,
            cli_enable_automation,
            palette_socket_target,
            AutomationSocketTarget::Auto,
            engine,
            install_signals,
        )
    }

    /// Binds `$XDG_RUNTIME_DIR/ravel/socket` with explicit control over both palette and live automation socket forwarding.
    #[allow(clippy::too_many_arguments)]
    pub fn bind_with_socket_targets(
        socket_path: PathBuf,
        config: RavelConfig,
        config_path: Option<PathBuf>,
        cli_enable_automation: bool,
        palette_socket_target: PaletteSocketTarget,
        automation_socket_target: AutomationSocketTarget,
        engine: Arc<dyn EngineBridge>,
        install_signals: bool,
    ) -> Result<Self, ServerError> {
        let (read_fd, write_fd) = create_nonblocking_pipe()?;
        let write_raw = write_fd.as_raw_fd();
        let shutdown_handle = ShutdownHandle {
            triggered: Arc::new(AtomicBool::new(false)),
            write_fd: Arc::new(Mutex::new(Some(write_fd))),
        };

        // Install signal handlers before binding the socket so a signal arriving
        // during startup cannot leave behind an orphaned socket file.
        let signal_guard = if install_signals {
            Some(SignalGuard::install(write_raw)?)
        } else {
            None
        };

        let parent_dir = ensure_socket_dir(&socket_path)?;
        cleanup_stale_socket_if_dead(&socket_path)?;
        let bound = bind_socket_0600(&parent_dir, &socket_path)?;
        bound.listener.set_nonblocking(true)?;

        let state = Arc::new(DaemonState {
            config: RwLock::new(config),
            config_path,
            cli_enable_automation,
            socket_path,
            palette_socket_target,
            automation_socket_target,
            daemon_pid: std::process::id(),
            engine,
            tabs: Mutex::new(TabRegistry::new()),
        });

        Ok(Self {
            bound,
            state,
            shutdown_read_fd: read_fd,
            signal_guard,
            shutdown_handle,
        })
    }

    /// Returns the bound Unix socket path.
    #[must_use]
    pub fn socket_path(&self) -> &Path {
        &self.bound.path
    }

    /// Returns a clonable handle to trigger graceful shutdown programmatically.
    #[must_use]
    pub fn shutdown_handle(&self) -> ShutdownHandle {
        self.shutdown_handle.clone()
    }

    /// Runs the accept loop until `SIGINT`, `SIGTERM`, or [`ShutdownHandle::trigger`].
    /// Immediately terminates all in-flight headless process groups and visible
    /// child processes, reaps worker threads, and removes the Unix socket on exit.
    pub fn run(self) -> Result<(), ServerError> {
        let Self {
            bound,
            state,
            shutdown_read_fd,
            signal_guard,
            shutdown_handle,
        } = self;

        let active_clients = Arc::new(AtomicUsize::new(0));
        let slots = Arc::new(ClientSlots::default());
        let listener_fd = bound.listener.as_raw_fd();
        let shutdown_fd = shutdown_read_fd.as_raw_fd();
        let mut last_config_stamp = state.config_path.as_deref().map(stat_config_file);

        while !shutdown_handle.is_triggered() {
            if let Some(ref cfg_path) = state.config_path {
                let current_stamp = stat_config_file(cfg_path);
                if last_config_stamp.as_ref() != Some(&current_stamp) {
                    last_config_stamp = Some(current_stamp);
                    state.reload_config_if_valid();
                }
            }

            let mut fds = [
                libc::pollfd {
                    fd: listener_fd,
                    events: libc::POLLIN,
                    revents: 0,
                },
                libc::pollfd {
                    fd: shutdown_fd,
                    events: libc::POLLIN,
                    revents: 0,
                },
            ];

            // SAFETY: `fds` points to 2 valid `pollfd` structs.
            let poll_rc = unsafe { libc::poll(fds.as_mut_ptr(), 2, 250) };
            if poll_rc < 0 {
                let err = io::Error::last_os_error();
                if err.kind() == ErrorKind::Interrupted {
                    continue;
                }
                return Err(ServerError::Io(err));
            }

            if (fds[1].revents & libc::POLLIN) != 0 {
                drain_pipe(shutdown_fd);
                shutdown_handle.triggered.store(true, Ordering::Release);
                break;
            }

            if (fds[0].revents & libc::POLLIN) != 0 {
                loop {
                    match bound.listener.accept() {
                        Ok((stream, _addr)) => {
                            if !try_reserve_client_thread(&active_clients) {
                                // Over the thread cap: refuse (closes the connection).
                                drop(stream);
                                continue;
                            }
                            // Registered as pending here, on the accept thread, so the oldest
                            // waiting connection is closed before a new one is let in.
                            let Some(id) = slots.enter_pending(&stream) else {
                                active_clients.fetch_sub(1, Ordering::AcqRel);
                                continue;
                            };
                            let state = Arc::clone(&state);
                            let counter = Arc::clone(&active_clients);
                            let slots = Arc::clone(&slots);
                            thread::spawn(move || {
                                handle_client(stream, id, &state, &slots);
                                slots.leave_pending(id);
                                counter.fetch_sub(1, Ordering::AcqRel);
                            });
                        }
                        Err(err) if err.kind() == ErrorKind::WouldBlock => break,
                        Err(err) if err.kind() == ErrorKind::Interrupted => continue,
                        Err(_) => break,
                    }
                }
            }
        }

        // Immediately terminate all in-flight headless `ravel-shell` + `ladybird-*`
        // process groups (SIGTERM -> up to 1s grace -> SIGKILL), then wait for worker
        // threads to finish reaping them cleanly.
        state.engine.shutdown_in_flight();

        let wait_deadline = std::time::Instant::now() + Duration::from_secs(2);
        while active_clients.load(Ordering::Acquire) > 0
            && std::time::Instant::now() < wait_deadline
        {
            thread::sleep(Duration::from_millis(15));
        }

        state
            .tabs
            .lock()
            .expect("tab registry lock poisoned")
            .terminate_all_visible();

        // Explicit drop order: restore signal disposition before closing pipe,
        // and remove the socket file cleanly.
        drop(signal_guard);
        drop(shutdown_handle);
        drop(bound);
        Ok(())
    }
}

/// Takes one of the [`MAX_CLIENT_THREADS`] connection-thread slots; `false` when all are in use.
fn try_reserve_client_thread(active_clients: &AtomicUsize) -> bool {
    active_clients
        .try_update(Ordering::AcqRel, Ordering::Acquire, |n| {
            (n < MAX_CLIENT_THREADS).then_some(n + 1)
        })
        .is_ok()
}

/// RAV-57 L1: who is waiting for a request (pending) and how many requests are being handled
/// (busy). Pending connections are kept oldest first; going over [`MAX_PENDING_CLIENTS`] closes
/// the oldest one, so a flood of idle or slow connections can delay a real client by at most
/// one request's time, never lock it out.
#[derive(Default)]
struct ClientSlots {
    pending: Mutex<std::collections::VecDeque<(u64, UnixStream)>>,
    busy: AtomicUsize,
    next_id: AtomicU64,
}

impl ClientSlots {
    /// Registers a connection as waiting for a request and returns its id (`None` if the
    /// stream can't be tracked). Closes the oldest waiting connection when over the cap.
    fn enter_pending(&self, stream: &UnixStream) -> Option<u64> {
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        self.reenter_pending(id, stream).then_some(id)
    }

    fn reenter_pending(&self, id: u64, stream: &UnixStream) -> bool {
        let Ok(handle) = stream.try_clone() else {
            return false;
        };
        let evicted = {
            let mut pending = self.pending.lock().expect("client slots lock poisoned");
            pending.push_back((id, handle));
            if pending.len() > MAX_PENDING_CLIENTS {
                pending.pop_front()
            } else {
                None
            }
        };
        if let Some((_, oldest)) = evicted {
            // Wakes that connection's blocked read with EOF; its thread then exits.
            let _ = oldest.shutdown(std::net::Shutdown::Both);
        }
        true
    }

    fn leave_pending(&self, id: u64) {
        let mut pending = self.pending.lock().expect("client slots lock poisoned");
        pending.retain(|(pid, _)| *pid != id);
    }

    fn try_enter_busy(&self) -> bool {
        self.busy
            .try_update(Ordering::AcqRel, Ordering::Acquire, |n| {
                (n < MAX_CONCURRENT_CLIENTS).then_some(n + 1)
            })
            .is_ok()
    }

    fn leave_busy(&self) {
        self.busy.fetch_sub(1, Ordering::AcqRel);
    }
}

/// What reading one request line produced.
#[derive(Debug, PartialEq, Eq)]
enum RequestRead {
    Line(Vec<u8>),
    Eof,
    TooLarge,
    TimedOut,
    Failed,
}

/// Reads NDJSON request lines with an idle timeout before a request starts and a total
/// deadline once it has started (RAV-57 L1: a client dripping one byte at a time can't hold a
/// connection past [`REQUEST_READ_DEADLINE`]).
struct RequestReader {
    stream: UnixStream,
    buf: Vec<u8>,
    idle_timeout: Duration,
    request_deadline: Duration,
}

impl RequestReader {
    fn new(stream: UnixStream) -> Self {
        Self {
            stream,
            buf: Vec::new(),
            idle_timeout: CLIENT_IDLE_TIMEOUT,
            request_deadline: REQUEST_READ_DEADLINE,
        }
    }

    fn next_line(&mut self, max_bytes: usize) -> RequestRead {
        use std::io::Read;
        let mut started = (!self.buf.is_empty()).then(std::time::Instant::now);
        let mut scanned = 0;
        loop {
            if let Some(pos) = self.buf[scanned..].iter().position(|b| *b == b'\n') {
                let mut line: Vec<u8> = self.buf.drain(..=scanned + pos).collect();
                line.pop();
                if line.last() == Some(&b'\r') {
                    line.pop();
                }
                if line.len() > max_bytes {
                    return RequestRead::TooLarge;
                }
                return RequestRead::Line(line);
            }
            scanned = self.buf.len();
            if self.buf.len() > max_bytes {
                return RequestRead::TooLarge;
            }
            let timeout = match started {
                None => self.idle_timeout,
                Some(t0) => match self.request_deadline.checked_sub(t0.elapsed()) {
                    Some(left) if !left.is_zero() => left,
                    _ => return RequestRead::TimedOut,
                },
            };
            if self.stream.set_read_timeout(Some(timeout)).is_err() {
                return RequestRead::Failed;
            }
            let mut chunk = [0u8; 16 * 1024];
            match self.stream.read(&mut chunk) {
                Ok(0) if self.buf.is_empty() => return RequestRead::Eof,
                // A last request without its newline, then EOF: same as before (one request).
                Ok(0) => return RequestRead::Line(std::mem::take(&mut self.buf)),
                Ok(n) => {
                    started.get_or_insert_with(std::time::Instant::now);
                    self.buf.extend_from_slice(&chunk[..n]);
                }
                Err(err) if err.kind() == ErrorKind::Interrupted => {}
                Err(err) if matches!(err.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut) => {
                    return RequestRead::TimedOut;
                }
                Err(_) => return RequestRead::Failed,
            }
        }
    }
}

fn handle_client(stream: UnixStream, id: u64, state: &DaemonState, slots: &ClientSlots) {
    let _ = stream.set_nonblocking(false);
    let _ = stream.set_write_timeout(Some(CLIENT_WRITE_TIMEOUT));

    let Ok(write_stream) = stream.try_clone() else {
        return;
    };
    let mut reader = RequestReader::new(stream);
    let mut writer = BufWriter::new(write_stream);
    let mut first = true;

    loop {
        if !first && !slots.reenter_pending(id, &reader.stream) {
            break;
        }
        first = false;
        let read = reader.next_line(MAX_FRAME_BYTES);
        slots.leave_pending(id);
        let line = match read {
            RequestRead::Line(line) => line,
            RequestRead::Eof | RequestRead::TimedOut | RequestRead::Failed => break,
            RequestRead::TooLarge => {
                let resp = ResponseEnvelope::error(
                    0,
                    ErrorCode::FrameTooLarge,
                    format!("request exceeded maximum frame size of {MAX_FRAME_BYTES} bytes"),
                );
                let _ = write_ndjson_frame(&mut writer, &resp, MAX_FRAME_BYTES);
                break;
            }
        };
        let line = match String::from_utf8(line) {
            Ok(line) => line,
            Err(err) => {
                let resp = ResponseEnvelope::error(
                    0,
                    ErrorCode::InvalidRequest,
                    format!("request is not valid UTF-8: {err}"),
                );
                let _ = write_ndjson_frame(&mut writer, &resp, MAX_FRAME_BYTES);
                break;
            }
        };
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let response = if slots.try_enter_busy() {
            let response = match serde_json::from_str::<RequestEnvelope>(trimmed) {
                Ok(req) => state.handle_request(req),
                Err(err) => ResponseEnvelope::error(
                    0,
                    ErrorCode::InvalidRequest,
                    format!("malformed IPC request JSON: {err}"),
                ),
            };
            slots.leave_busy();
            response
        } else {
            overloaded_response()
        };
        if write_ndjson_frame(&mut writer, &response, MAX_FRAME_BYTES).is_err() {
            break;
        }
    }
}

fn overloaded_response() -> ResponseEnvelope {
    ResponseEnvelope::error(
        0,
        ErrorCode::Internal,
        "raveld busy: too many concurrent local IPC clients",
    )
}

fn cleanup_stale_socket_if_dead(socket_path: &Path) -> Result<(), ServerError> {
    let meta = match fs::symlink_metadata(socket_path) {
        Ok(m) => m,
        Err(err) if err.kind() == ErrorKind::NotFound => return Ok(()),
        Err(err) => return Err(ServerError::Io(err)),
    };

    if meta.file_type().is_symlink() || !meta.file_type().is_socket() {
        return Err(ServerError::NotASocket(socket_path.to_path_buf()));
    }

    // SAFETY: `geteuid` has no preconditions and cannot fail.
    let expected_uid = unsafe { libc::geteuid() };
    if meta.uid() != expected_uid {
        return Err(ServerError::Path(PathError::InsecureSocketPath {
            path: socket_path.to_path_buf(),
            reason: format!(
                "existing socket is owned by uid {}, expected {}",
                meta.uid(),
                expected_uid
            ),
        }));
    }

    // Probe the existing socket: NEVER clobber a live daemon.
    match UnixStream::connect(socket_path) {
        Ok(stream) => {
            let _ = stream.set_read_timeout(Some(STALE_PROBE_TIMEOUT));
            let _ = stream.set_write_timeout(Some(STALE_PROBE_TIMEOUT));
            Err(ServerError::AlreadyRunning(socket_path.to_path_buf()))
        }
        Err(err) if err.kind() == ErrorKind::ConnectionRefused => {
            fs::remove_file(socket_path)?;
            Ok(())
        }
        Err(err) if err.kind() == ErrorKind::NotFound => Ok(()),
        Err(err) => Err(ServerError::Bind {
            path: socket_path.to_path_buf(),
            source: err,
        }),
    }
}

fn bind_socket_0600(parent_dir: &Path, socket_path: &Path) -> Result<BoundSocket, ServerError> {
    let nonce = TMP_SOCKET_COUNTER.fetch_add(1, Ordering::Relaxed);
    let tmp_path = parent_dir.join(format!(".socket.{}.{nonce}", std::process::id()));
    let _ = fs::remove_file(&tmp_path);

    let listener = UnixListener::bind(&tmp_path).map_err(|source| ServerError::Bind {
        path: tmp_path.clone(),
        source,
    })?;

    if let Err(err) = fs::set_permissions(&tmp_path, fs::Permissions::from_mode(SOCKET_FILE_MODE)) {
        let _ = fs::remove_file(&tmp_path);
        return Err(ServerError::Bind {
            path: tmp_path,
            source: err,
        });
    }

    match fs::hard_link(&tmp_path, socket_path) {
        Ok(()) => {
            let _ = fs::remove_file(&tmp_path);
        }
        Err(err) if err.kind() == ErrorKind::AlreadyExists => {
            let _ = fs::remove_file(&tmp_path);
            return Err(ServerError::AlreadyRunning(socket_path.to_path_buf()));
        }
        Err(err) => {
            let _ = fs::remove_file(&tmp_path);
            return Err(ServerError::Bind {
                path: socket_path.to_path_buf(),
                source: err,
            });
        }
    }

    verify_socket_file(socket_path)?;
    let meta = fs::symlink_metadata(socket_path)?;

    Ok(BoundSocket {
        listener,
        path: socket_path.to_path_buf(),
        dev: meta.dev(),
        ino: meta.ino(),
    })
}

fn create_nonblocking_pipe() -> Result<(OwnedFd, OwnedFd), io::Error> {
    let mut fds: [RawFd; 2] = [-1, -1];
    // SAFETY: `fds` is a valid 2-element array for `pipe2`.
    let rc = unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_NONBLOCK | libc::O_CLOEXEC) };
    if rc != 0 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: `pipe2` returned 0, so both descriptors are valid and uniquely owned.
    let read_fd = unsafe { OwnedFd::from_raw_fd(fds[0]) };
    let write_fd = unsafe { OwnedFd::from_raw_fd(fds[1]) };
    Ok((read_fd, write_fd))
}

fn drain_pipe(fd: RawFd) {
    let mut buf = [0u8; 64];
    loop {
        // SAFETY: reading from our own non-blocking pipe fd into stack buffer.
        let n = unsafe { libc::read(fd, buf.as_mut_ptr().cast::<libc::c_void>(), buf.len()) };
        if n <= 0 {
            break;
        }
    }
}

extern "C" fn handle_termination_signal(_sig: libc::c_int) {
    let fd = SIGNAL_PIPE_WRITE_FD.load(Ordering::Acquire);
    if fd >= 0 {
        let byte: u8 = 1;
        // SAFETY: `write` is async-signal-safe per POSIX.
        unsafe {
            libc::write(fd, (&raw const byte).cast::<libc::c_void>(), 1);
        }
    }
}

struct SignalGuard;

impl SignalGuard {
    fn install(write_fd: RawFd) -> Result<Self, io::Error> {
        SIGNAL_PIPE_WRITE_FD.store(write_fd, Ordering::Release);
        for sig in [libc::SIGINT, libc::SIGTERM] {
            // SAFETY: installing a valid async-signal-safe handler with zeroed sa_mask.
            unsafe {
                let mut sa: libc::sigaction = std::mem::zeroed();
                sa.sa_sigaction = handle_termination_signal as *const () as usize;
                sa.sa_flags = libc::SA_RESTART;
                libc::sigemptyset(&raw mut sa.sa_mask);
                if libc::sigaction(sig, &raw const sa, std::ptr::null_mut()) != 0 {
                    SIGNAL_PIPE_WRITE_FD.store(-1, Ordering::Release);
                    return Err(io::Error::last_os_error());
                }
            }
        }
        Ok(Self)
    }
}

impl Drop for SignalGuard {
    fn drop(&mut self) {
        SIGNAL_PIPE_WRITE_FD.store(-1, Ordering::Release);
        for sig in [libc::SIGINT, libc::SIGTERM] {
            // SAFETY: restoring default signal disposition.
            unsafe {
                let mut sa: libc::sigaction = std::mem::zeroed();
                sa.sa_sigaction = libc::SIG_DFL;
                libc::sigemptyset(&raw mut sa.sa_mask);
                let _ = libc::sigaction(sig, &raw const sa, std::ptr::null_mut());
            }
        }
    }
}

#[cfg(test)]
mod forwarding_tests {
    use super::*;
    use crate::engine::ShellEngineBridge;
    use std::io::Write;

    fn tabs() -> RequestEnvelope {
        RequestEnvelope::new(1, Command::Tabs(ravel_ipc::LiveTabsRequest { space: None }))
    }

    fn server(path: &Path) -> DaemonServer {
        DaemonServer::bind_with_socket_targets(
            path.with_file_name("daemon.sock"),
            RavelConfig::default(),
            None,
            true,
            PaletteSocketTarget::Disabled,
            AutomationSocketTarget::Custom(path.to_owned()),
            Arc::new(ShellEngineBridge::default()),
            false,
        )
        .expect("bind daemon")
    }

    fn listen(path: &Path) -> UnixListener {
        let listener = UnixListener::bind(path).expect("bind automation socket");
        fs::set_permissions(path, fs::Permissions::from_mode(SOCKET_FILE_MODE)).expect("chmod");
        listener
    }

    #[test]
    fn missing_and_refused_sockets_allow_daemon_tabs() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("automation.sock");
        let server = server(&path);
        let check_absent = || {
            let err = server
                .state
                .forward_to_live_automation_socket(&tabs())
                .expect_err("absent");
            assert!(matches!(err, ForwardError::NotRunning));
            assert_eq!(err.reason(), "shell_not_running");
            assert!(matches!(
                server.state.handle_request(tabs()).result,
                ResponseResult::Ok {
                    payload: ResponsePayload::Tabs { .. }
                }
            ));
        };
        check_absent();
        drop(listen(&path));
        check_absent();
    }

    #[test]
    fn live_socket_failures_never_fall_back_to_daemon_tabs() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("automation.sock");
        let server = server(&path);
        let listener = listen(&path);
        let mut wrong_version = ResponseEnvelope::ok(1, ResponsePayload::Tabs { tabs: vec![] });
        wrong_version.version += 1;
        let shell_error = ResponseEnvelope::ok(
            1,
            ResponsePayload::Agent(Box::new(AgentResponse::error(
                "shell_not_running",
                "browser reply",
                None,
                None,
            ))),
        );
        for (reply, reason) in [
            ("bad json\n".to_owned(), "shell_protocol_error"),
            (String::new(), "shell_io_error"),
            (
                format!("{}\n", serde_json::to_string(&wrong_version).unwrap()),
                "shell_protocol_error",
            ),
            (
                format!("{}\n", serde_json::to_string(&shell_error).unwrap()),
                "shell_not_running",
            ),
        ] {
            let listener = listener.try_clone().expect("clone listener");
            let peer = thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                read_bounded_line(&mut BufReader::new(&stream), MAX_FRAME_BYTES)
                    .unwrap()
                    .unwrap();
                stream.write_all(reply.as_bytes()).expect("reply");
            });
            let response = server.state.handle_request(tabs());
            peer.join().expect("peer");
            let ResponseResult::Ok {
                payload: ResponsePayload::Agent(err),
            } = response.result
            else {
                panic!("expected browser error, got {response:?}");
            };
            assert!(!err.ok);
            assert_eq!(err.reason.as_deref(), Some(reason));
            assert!(err.message.is_some_and(|m| !m.is_empty()));
        }
    }

    #[test]
    fn silent_peer_times_out_and_oversized_frames_are_distinct() {
        let (stream, _silent_peer) = UnixStream::pair().expect("pair");
        let err =
            DaemonState::exchange_automation_request(stream, &tabs(), Duration::from_millis(50))
                .expect_err("timeout");
        assert_eq!(err.reason(), "shell_timeout");
        let err = ForwardError::from(FrameError::TooLarge {
            limit: MAX_FRAME_BYTES,
        });
        assert_eq!(err.reason(), "shell_frame_too_large");
    }
}

#[cfg(test)]
mod slow_client_tests {
    //! RAV-57 L1: idle or slow local clients can't lock others out of raveld.
    use super::*;
    use std::io::{Read, Write};
    use std::time::Instant;

    #[test]
    fn request_reader_returns_lines_and_a_final_line_without_newline() {
        let (mut client, server) = UnixStream::pair().expect("pair");
        client
            .write_all(b"{\"a\":1}\r\n{\"b\":2}\n{\"c\":3}")
            .expect("write");
        client
            .shutdown(std::net::Shutdown::Write)
            .expect("shutdown");
        let mut reader = RequestReader::new(server);
        assert_eq!(
            reader.next_line(1024),
            RequestRead::Line(b"{\"a\":1}".to_vec())
        );
        assert_eq!(
            reader.next_line(1024),
            RequestRead::Line(b"{\"b\":2}".to_vec())
        );
        assert_eq!(
            reader.next_line(1024),
            RequestRead::Line(b"{\"c\":3}".to_vec())
        );
        assert_eq!(reader.next_line(1024), RequestRead::Eof);
    }

    #[test]
    fn request_reader_refuses_an_oversized_line() {
        let (mut client, server) = UnixStream::pair().expect("pair");
        client.write_all(&[b'x'; 64]).expect("write");
        let mut reader = RequestReader::new(server);
        assert_eq!(reader.next_line(16), RequestRead::TooLarge);
    }

    #[test]
    fn a_dripping_request_times_out_at_its_deadline() {
        let (mut client, server) = UnixStream::pair().expect("pair");
        let mut reader = RequestReader::new(server);
        reader.request_deadline = Duration::from_millis(400);
        let dripper = thread::spawn(move || {
            for _ in 0..40 {
                if client.write_all(b" ").is_err() {
                    break;
                }
                thread::sleep(Duration::from_millis(50));
            }
        });
        let t0 = Instant::now();
        assert_eq!(reader.next_line(1024), RequestRead::TimedOut);
        let took = t0.elapsed();
        assert!(
            took < Duration::from_millis(1500),
            "a byte every 50 ms must not extend the deadline (took {took:?})"
        );
        drop(reader);
        dripper.join().expect("dripper");
    }

    #[test]
    fn an_idle_connection_times_out() {
        let (_client, server) = UnixStream::pair().expect("pair");
        let mut reader = RequestReader::new(server);
        reader.idle_timeout = Duration::from_millis(200);
        assert_eq!(reader.next_line(1024), RequestRead::TimedOut);
    }

    #[test]
    fn going_over_the_pending_cap_closes_the_oldest_waiting_connection() {
        let slots = ClientSlots::default();
        let mut clients = Vec::new();
        let mut ids = Vec::new();
        for _ in 0..=MAX_PENDING_CLIENTS {
            let (client, server) = UnixStream::pair().expect("pair");
            ids.push(slots.enter_pending(&server).expect("tracked"));
            clients.push((client, server));
        }
        // The first (oldest) server end was shut down: reading it gives EOF at once.
        let (_, oldest) = &mut clients[0];
        oldest
            .set_read_timeout(Some(Duration::from_secs(2)))
            .expect("timeout");
        let mut byte = [0u8; 1];
        assert_eq!(oldest.read(&mut byte).expect("read"), 0);
        // The newest is untouched.
        let (newest_client, newest_server) = clients.last_mut().expect("newest");
        newest_client.write_all(b"x").expect("write newest");
        newest_server
            .set_read_timeout(Some(Duration::from_secs(2)))
            .expect("timeout");
        assert_eq!(newest_server.read(&mut byte).expect("read newest"), 1);
        assert_eq!(
            slots.pending.lock().expect("lock").len(),
            MAX_PENDING_CLIENTS
        );
        for id in ids {
            slots.leave_pending(id);
        }
        assert!(slots.pending.lock().expect("lock").is_empty());
    }

    #[test]
    fn busy_slots_are_capped() {
        let slots = ClientSlots::default();
        for _ in 0..MAX_CONCURRENT_CLIENTS {
            assert!(slots.try_enter_busy());
        }
        assert!(!slots.try_enter_busy());
        slots.leave_busy();
        assert!(slots.try_enter_busy());
    }

    #[test]
    fn connection_threads_are_capped() {
        let active = AtomicUsize::new(0);
        for _ in 0..MAX_CLIENT_THREADS {
            assert!(try_reserve_client_thread(&active));
        }
        assert!(!try_reserve_client_thread(&active));
        assert_eq!(active.load(Ordering::Acquire), MAX_CLIENT_THREADS);
        active.fetch_sub(1, Ordering::AcqRel);
        assert!(try_reserve_client_thread(&active));
    }
}
