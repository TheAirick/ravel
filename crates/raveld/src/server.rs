use crate::engine::{EngineBridge, EngineError, VisibleProcess};
use ravel_ipc::auth_read::{
    allows_logins, apply_max_chars_to_auth_read, enforce_space_read_policy, plain_space_off_msg,
    truncate_chars, ReadPolicyMessages,
};
use ravel_ipc::{
    check_public_web_url, discover_launchers, ensure_socket_dir, host_matches_automation_allowlist,
    is_allowed_automation_key, is_mutating_automation_action, normalize_space_automation_key,
    read_bounded_line, resolve_automation_socket_path, resolve_effective_palette_provider,
    resolve_palette_socket_path, validate_auth_http_url, validate_url, validate_visible_url,
    verify_socket_file, write_ndjson_frame, AgentResponse, AuthReadResponse, AutomationTrust,
    Command, EffectiveSpaceAutomation, ErrorCode, FrameError, OpenRequest, OpenVisibleRequest,
    OpenVisibleResponse, PaletteExecRequest, PaletteItem, PaletteItemKind, PaletteListRequest,
    PathError, RavelConfig, ReadFormat, ReadRequest, RequestEnvelope, ResponseEnvelope,
    ResponsePayload, SnapshotRequest, SpaceActionRequest, TabInfo, TabMode, MAX_FRAME_BYTES,
    PROTOCOL_VERSION, SOCKET_FILE_MODE,
};
use std::collections::BTreeMap;
use std::fs;
use std::io::{self, BufReader, BufWriter, ErrorKind};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
#[cfg(test)]
use std::os::unix::fs::PermissionsExt;
use std::os::unix::fs::{FileTypeExt, MetadataExt};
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

static SIGNAL_PIPE_WRITE_FD: AtomicI32 = AtomicI32::new(-1);
const MAX_TABS: usize = 128;
const MAX_VISIBLE: usize = 8;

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
        self.tabs.retain(|_, entry| {
            entry
                .visible_process
                .as_mut()
                .is_none_or(|proc| proc.is_alive())
        });
        if self
            .active_tab_id
            .as_ref()
            .is_some_and(|id| !self.tabs.contains_key(id))
        {
            self.active_tab_id = None;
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

/// How to locate a live Ravel shell socket.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub enum SocketTarget {
    /// Resolve the corresponding environment override or runtime directory path.
    #[default]
    Auto,
    /// Use the palette fallback or report that automation is unavailable.
    Disabled,
    Custom(PathBuf),
}

/// Optional daemon settings. Automation follows the config unless explicitly enabled.
#[derive(Debug, Default)]
pub struct DaemonServerOptions {
    /// Watch this file for live configuration changes when set.
    pub config_path: Option<PathBuf>,
    pub cli_enable_automation: bool,
    pub palette_socket_target: SocketTarget,
    pub automation_socket_target: SocketTarget,
    pub install_signals: bool,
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

#[derive(Clone, Copy)]
enum LiveAccess {
    ReadOnly,
    FullControl,
    FullOutsideAutomation,
}

fn is_live_tab_id(id: &str) -> bool {
    !id.is_empty() && id.bytes().all(|b| b.is_ascii_digit())
}

fn named_space(space: Option<&str>) -> Option<&str> {
    space.map(str::trim).filter(|s| !s.is_empty())
}

fn local_space_policy(cfg: &RavelConfig, name: &str) -> Option<EffectiveSpaceAutomation> {
    let policy = cfg.effective_space_automation(name);
    (policy.has_explicit_policy
        || cfg.automation.spaces.is_empty()
        || name.eq_ignore_ascii_case("default"))
    .then_some(policy)
}

thread_local! { static CLIENT: std::cell::RefCell<Option<(UnixStream, bool)>> = const { std::cell::RefCell::new(None) }; }

// One JSON whitespace byte carries a duplicate of the accepted connection.
// The browser reads SO_PEERCRED on it and closes it without reading client data.
// A missing or truncated descriptor on this marker must fail closed.
fn send_client_proof(browser: &UnixStream, client: &UnixStream) -> io::Result<()> {
    let mut byte = b'\t';
    let mut iov = libc::iovec {
        iov_base: std::ptr::from_mut(&mut byte).cast(),
        iov_len: 1,
    };
    // SAFETY: the aligned buffer has room for the header and one descriptor.
    // Both streams, iov and control remain live throughout sendmsg.
    unsafe {
        let mut control = [0_usize; 4];
        let mut msg: libc::msghdr = std::mem::zeroed();
        msg.msg_iov = &mut iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control.as_mut_ptr().cast();
        let size = std::mem::size_of::<libc::c_int>() as u32;
        msg.msg_controllen = libc::CMSG_SPACE(size) as usize;
        assert!(msg.msg_controllen <= std::mem::size_of_val(&control));
        let header = libc::CMSG_FIRSTHDR(&msg);
        (*header).cmsg_level = libc::SOL_SOCKET;
        (*header).cmsg_type = libc::SCM_RIGHTS;
        (*header).cmsg_len = libc::CMSG_LEN(size) as usize;
        libc::CMSG_DATA(header)
            .cast::<libc::c_int>()
            .write_unaligned(client.as_raw_fd());
        if libc::sendmsg(browser.as_raw_fd(), &msg, libc::MSG_NOSIGNAL) != 1 {
            return Err(io::Error::last_os_error());
        }
    }
    Ok(())
}

pub(crate) fn client_gone() -> bool {
    CLIENT.with_borrow(|stream| {
        stream.as_ref().is_some_and(|(s, _)| {
            let mut fd = libc::pollfd {
                fd: s.as_raw_fd(),
                events: libc::POLLRDHUP,
                revents: 0,
            };
            // SAFETY: fd is live and the array has one element.
            unsafe {
                libc::poll(&mut fd, 1, 0) > 0
                    && fd.revents & (libc::POLLHUP | libc::POLLRDHUP | libc::POLLERR) != 0
            }
        })
    })
}
fn disconnected(id: u64) -> ResponseEnvelope {
    ResponseEnvelope::error(id, ErrorCode::AutomationDisabled, "operation cancelled")
}

static HEADLESS: (Mutex<usize>, std::sync::Condvar) = (Mutex::new(0), std::sync::Condvar::new());
struct HeadlessSlot;
impl HeadlessSlot {
    fn enter() -> Option<Self> {
        let mut n = HEADLESS
            .0
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        while *n >= 4 && !client_gone() {
            n = HEADLESS
                .1
                .wait_timeout(n, Duration::from_millis(100))
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .0;
        }
        if client_gone() {
            return None;
        }
        *n += 1;
        Some(Self)
    }
}
impl Drop for HeadlessSlot {
    fn drop(&mut self) {
        *HEADLESS
            .0
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) -= 1;
        HEADLESS.1.notify_one();
    }
}

struct DaemonState {
    config: RwLock<RavelConfig>,
    config_path: Option<PathBuf>,
    cli_enable_automation: AtomicBool,
    socket_path: PathBuf,
    palette_socket_target: SocketTarget,
    automation_socket_target: SocketTarget,
    daemon_pid: u32,
    engine: Arc<dyn EngineBridge>,
    tabs: Mutex<TabRegistry>,
}

impl DaemonState {
    fn snapshot_config(&self) -> RavelConfig {
        self.config
            .read()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .clone()
    }

    fn effective_automation_enabled(&self, cfg: &RavelConfig) -> bool {
        self.cli_enable_automation.load(Ordering::Acquire) || cfg.automation.enabled
    }

    fn reload_config_if_valid(&self) {
        let Some(ref path) = self.config_path else {
            return;
        };
        self.cli_enable_automation.store(false, Ordering::Release);
        match RavelConfig::load_from_path_compat(path) {
            Ok(loaded) => {
                if let Some(warning) = loaded.warning_message() {
                    eprintln!("raveld: {warning}");
                }
                let mut guard = self
                    .config
                    .write()
                    .unwrap_or_else(std::sync::PoisonError::into_inner);
                if *guard != loaded.config {
                    *guard = loaded.config;
                    eprintln!("raveld: reloaded configuration from {}", path.display());
                }
            }
            Err(err) => {
                eprintln!("raveld: disabling automation after invalid configuration ({err})");
                let mut cfg = self
                    .config
                    .write()
                    .unwrap_or_else(std::sync::PoisonError::into_inner);
                cfg.automation.enabled = false;
                cfg.palette.enabled = false;
            }
        }
    }

    fn handle_request(&self, req: RequestEnvelope) -> ResponseEnvelope {
        if let Err(err) = req.validate_version() {
            return ResponseEnvelope::error(req.id, ErrorCode::ProtocolMismatch, err.to_string());
        }

        let cfg = self.snapshot_config();
        let automation_enabled = self.effective_automation_enabled(&cfg);

        let disabled = || {
            ResponseEnvelope::error(
                req.id,
                ErrorCode::AutomationDisabled,
                "local automation was disabled in config.toml".to_owned(),
            )
        };

        use LiveAccess::*;
        let (space, access) = match req.command {
            Command::Ping => return self.handle_ping(req.id, automation_enabled),
            Command::Status => return self.handle_status(req.id, &cfg, automation_enabled),
            Command::PaletteList(list) => return self.handle_palette_list(req.id, list, &cfg),
            Command::PaletteExec(exec) => return self.handle_palette_exec(req.id, exec, &cfg),
            Command::PaletteLaunchers => return self.handle_palette_launchers(req.id, &cfg),
            Command::Open(_) | Command::ListTabs if !automation_enabled => return disabled(),
            Command::Open(open) => return self.handle_open(req.id, open, &cfg),
            Command::ListTabs => return self.handle_list_tabs(req.id),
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
                return self.handle_open_visible(req.id, open_vis, &cfg);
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
                return self.handle_space_action(req.id, action_req, &cfg);
            }
            Command::AgentModeV1(ref research) => {
                if !research.valid() {
                    return ResponseEnvelope::error(
                        req.id,
                        ErrorCode::InvalidRequest,
                        "Invalid agent mode request.",
                    );
                }
                (None, ReadOnly)
            }
            Command::Read(mut read) => {
                // Only reads accept whitespace around a live tab ID.
                let is_live_tab = read
                    .tab_id
                    .as_deref()
                    .is_some_and(|t| is_live_tab_id(t.trim()));
                let has_space = named_space(read.space.as_deref()).is_some()
                    || named_space(read.space_id.as_deref()).is_some();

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

                if is_live_tab || read.auth {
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
                    if !is_live_tab {
                        if let Some(url) = read.url.take_if(|u| !u.trim().is_empty()) {
                            return self.handle_auth_read(req.id, read, url, &cfg);
                        }
                    }
                    return self.handle_live_tab_read(req.id, read);
                }
                if !automation_enabled {
                    return disabled();
                }
                return self.handle_read(req.id, read);
            }
            Command::Snapshot(ref snap) if !automation_enabled && snap.space.is_none() => {
                return disabled()
            }
            Command::Snapshot(snap)
                if snap.space.is_none()
                    && (snap.url.is_some()
                        || !snap.tab_id.as_deref().is_some_and(is_live_tab_id)) =>
            {
                return self.handle_snapshot(req.id, snap);
            }
            Command::CloseTab(close) if !is_live_tab_id(&close.tab_id) => {
                if !automation_enabled {
                    return disabled();
                }
                return self.handle_close_tab(req.id, &close.tab_id);
            }

            Command::Snapshot(ref r) => (r.space.clone(), ReadOnly),
            Command::Scroll(ref r) => (r.space.clone(), ReadOnly),
            Command::CreateFolder(ref r) => (r.space.clone(), FullOutsideAutomation),
            Command::OpenFolderTab(ref r) => (r.space.clone(), FullOutsideAutomation),
            Command::ListFolders(ref r) | Command::Tabs(ref r) => (r.space.clone(), ReadOnly),
            Command::Screenshot(ref r) => (r.space.clone(), ReadOnly),
            Command::Console(ref r) => (r.space.clone(), ReadOnly),
            Command::Crashes(_) | Command::FinishTask(_) => (None, ReadOnly),
            Command::Click(ref r) => (r.space.clone(), FullControl),
            Command::Fill(ref r) => (r.space.clone(), FullControl),
            Command::Upload(ref r) => (r.space.clone(), FullControl),
            Command::Type(ref r) => (r.space.clone(), FullControl),
            Command::Key(ref r) => (r.space.clone(), FullControl),
            Command::Split(ref r) => (r.space.clone(), FullControl),
            Command::SwitchSpace(ref r) => (Some(r.space.clone()), FullControl),
            Command::SleepTab(ref r) => (r.space.clone(), FullControl),
            Command::Wait(ref r) => (r.space.clone(), FullOutsideAutomation),
            Command::LeaveForUser(ref r) => (r.space.clone(), FullOutsideAutomation),
            Command::OpenTab(ref r) => (r.space.clone(), FullOutsideAutomation),
            Command::Navigate(ref r) => (r.space.clone(), FullOutsideAutomation),
            Command::CloseTab(ref r) => (r.space.clone(), FullOutsideAutomation),
        };
        self.handle_live_agent_command(req.id, req.command, space, access, &cfg)
    }

    fn handle_ping(&self, id: u64, automation_enabled: bool) -> ResponseEnvelope {
        let (active_tabs, shell_connected) = self
            .tabs
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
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
            .unwrap_or_else(std::sync::PoisonError::into_inner)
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

        if let Err(err) = self.engine.egress_policy().vet_url(&normalized_url) {
            return ResponseEnvelope::error(id, ErrorCode::DomainNotAllowed, err.message());
        }
        let workspace = req
            .workspace
            .filter(|w| !w.trim().is_empty())
            .unwrap_or_else(|| cfg.workspaces.default_workspace.clone());

        let full = || ResponseEnvelope::error(id, ErrorCode::EngineError, "tab limit reached");
        let checked = if req.mode == TabMode::Offscreen {
            let Some(_slot) = HeadlessSlot::enter() else {
                return disconnected(id);
            };
            match self.engine.headless_check(&normalized_url) {
                Ok(checked) => Some(checked),
                Err(err) => return engine_error_response(id, err),
            }
        } else {
            None
        };
        let mut tabs = self
            .tabs
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        tabs.reap_exited_visible_processes();
        if tabs.tabs.len() >= MAX_TABS {
            return full();
        }
        if !self.effective_automation_enabled(&self.snapshot_config()) || client_gone() {
            return disconnected(id);
        }
        let info = if let Some(result) = checked {
            tabs.insert(
                result.url,
                result.title,
                TabMode::Offscreen,
                workspace,
                None,
            )
        } else {
            if tabs
                .tabs
                .values()
                .filter(|e| e.visible_process.is_some())
                .count()
                >= MAX_VISIBLE
            {
                return full();
            }
            match self.engine.spawn_visible(&normalized_url) {
                Ok(proc) => tabs.insert(
                    normalized_url,
                    String::new(),
                    TabMode::Visible,
                    workspace,
                    Some(proc),
                ),
                Err(err) => return engine_error_response(id, err),
            }
        };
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

        let Some(_slot) = HeadlessSlot::enter() else {
            return disconnected(id);
        };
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
            Ok((url, title, mut content)) => {
                if let Some(ref tid) = resolved_tab_id {
                    self.tabs
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner)
                        .update_metadata(tid, &url, &title);
                }

                let truncated = req
                    .max_chars
                    .is_some_and(|limit| truncate_chars(&mut content, limit));

                ResponseEnvelope::ok(
                    id,
                    ResponsePayload::Read {
                        tab_id: resolved_tab_id,
                        url,
                        title,
                        markdown: content,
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

        if let Err(err) = self.engine.egress_policy().vet_url(&target_url) {
            return ResponseEnvelope::error(id, ErrorCode::DomainNotAllowed, err.message());
        }
        let Some(_slot) = HeadlessSlot::enter() else {
            return disconnected(id);
        };
        match self.engine.headless_snapshot(&target_url) {
            Ok(output) => {
                if let Some(ref tid) = resolved_tab_id {
                    self.tabs
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner)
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
        let tabs = self
            .tabs
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .list();
        ResponseEnvelope::ok(id, ResponsePayload::Tabs { tabs })
    }

    fn handle_close_tab(&self, id: u64, tab_id: &str) -> ResponseEnvelope {
        let removed = self
            .tabs
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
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
        Self::forward_to_unix_socket(
            &self.automation_socket_target,
            resolve_automation_socket_path,
            AUTOMATION_IO_TIMEOUT,
            req,
        )
    }

    fn forward_to_live_palette_socket(&self, req: &RequestEnvelope) -> Option<ResponseEnvelope> {
        Self::forward_to_unix_socket(
            &self.palette_socket_target,
            resolve_palette_socket_path,
            Duration::from_secs(2),
            req,
        )
        .ok()
    }

    fn forward_to_unix_socket(
        target: &SocketTarget,
        resolve: fn() -> Result<PathBuf, PathError>,
        timeout: Duration,
        req: &RequestEnvelope,
    ) -> Result<ResponseEnvelope, ForwardError> {
        let path = match target {
            SocketTarget::Disabled => return Err(ForwardError::NotRunning),
            SocketTarget::Custom(path) => path.clone(),
            SocketTarget::Auto => {
                resolve().map_err(|err| ForwardError::IoError(err.to_string()))?
            }
        };
        verify_socket_file(&path).map_err(|err| match err {
            PathError::Io { source, .. } if source.kind() == ErrorKind::NotFound => {
                ForwardError::NotRunning
            }
            _ => ForwardError::IoError(err.to_string()),
        })?;
        let stream = UnixStream::connect(&path).map_err(|err| match err.kind() {
            ErrorKind::NotFound | ErrorKind::ConnectionRefused => ForwardError::NotRunning,
            _ => err.into(),
        })?;
        Self::exchange_request(stream, req, timeout)
    }

    fn exchange_request(
        stream: UnixStream,
        req: &RequestEnvelope,
        timeout: Duration,
    ) -> Result<ResponseEnvelope, ForwardError> {
        ravel_ipc::paths::verify_peer_euid(&stream)?;
        stream.set_read_timeout(Some(timeout))?;
        stream.set_write_timeout(Some(timeout))?;
        // Preserve the kernel-authenticated caller across the daemon hop.
        // No client-supplied PID, name or folder ID can stand in for a job.
        let mut forwarded = req.clone();
        if matches!(
            req.command,
            Command::AgentModeV1(_)
                | Command::CreateFolder(_)
                | Command::OpenFolderTab(_)
                | Command::Navigate(_)
                | Command::FinishTask(_)
                | Command::OpenTab(_)
                | Command::ListFolders(_)
                | Command::Tabs(_)
                | Command::Read(_)
                | Command::Snapshot(_)
                | Command::Click(_)
                | Command::Fill(_)
                | Command::Type(_)
                | Command::Scroll(_)
                | Command::SleepTab(_)
                | Command::Key(_)
                | Command::Wait(_)
        ) {
            CLIENT.with_borrow(|client| -> io::Result<()> {
                if let Some((peer, parent_job)) = client {
                    send_client_proof(&stream, peer)?;
                    forwarded.parent_job = *parent_job;
                }
                Ok(())
            })?;
        }
        write_ndjson_frame(&mut BufWriter::new(&stream), &forwarded, MAX_FRAME_BYTES)?;
        // Drop the downstream connection as soon as the caller disappears, even
        // while the shell is still evaluating a long wait or read.
        let until = std::time::Instant::now() + timeout;
        loop {
            if client_gone() {
                return Err(ForwardError::IoError("request cancelled".into()));
            }
            if std::time::Instant::now() >= until {
                return Err(io::Error::from(ErrorKind::TimedOut).into());
            }
            let mut fd = libc::pollfd {
                fd: stream.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            // SAFETY: stream outlives the poll and fd is a single valid record.
            let n = unsafe { libc::poll(&mut fd, 1, 50) };
            if n > 0 {
                break;
            }
            if n < 0 && io::Error::last_os_error().kind() != ErrorKind::Interrupted {
                return Err(io::Error::last_os_error().into());
            }
        }
        let line =
            read_bounded_line(&mut BufReader::new(stream), MAX_FRAME_BYTES)?.ok_or_else(|| {
                ForwardError::IoError("browser closed the connection without replying".into())
            })?;
        let resp: ResponseEnvelope = serde_json::from_str(&line).map_err(FrameError::Json)?;
        resp.validate_version()
            .map_err(|err| ForwardError::ProtocolError(err.to_string()))?;
        if resp.id != req.id {
            return Err(ForwardError::ProtocolError("unexpected response ID".into()));
        }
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

        self.forward_read(
            id,
            ReadRequest {
                tab_id: req.tab_id.map(|t| t.trim().to_owned()),
                url: None,
                ..req
            },
        )
    }

    fn handle_auth_read(
        &self,
        id: u64,
        req: ReadRequest,
        url: String,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        let space = named_space(req.space.as_deref()).map(str::to_owned);
        let Some(space_name) = space else {
            return ResponseEnvelope::ok(
                id,
                ResponsePayload::AuthRead(Box::new(AuthReadResponse::error(
                    "space_not_found",
                    "signed-in reads require --space <name>",
                    None,
                    Some(url),
                ))),
            );
        };

        let raw_url = url.trim();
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

        if let Some(denied) = enforce_space_read_policy(
            cfg,
            &space_name,
            &normalized_url,
            &host,
            ReadPolicyMessages::Daemon,
        ) {
            return ResponseEnvelope::ok(id, ResponsePayload::AuthRead(Box::new(denied)));
        }

        self.forward_read(
            id,
            ReadRequest {
                url: Some(normalized_url),
                space: Some(space_name),
                ..req
            },
        )
    }

    fn forward_read(&self, id: u64, req: ReadRequest) -> ResponseEnvelope {
        let max_chars = req.max_chars;
        let space = req.space.clone();
        let url = req.url.clone();
        let forward_req = RequestEnvelope::new(id, Command::Read(req));
        let mut resp = match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(err) => return err.auth_response(id, space, url),
        };
        apply_max_chars_to_auth_read(&mut resp, max_chars);
        resp
    }

    fn handle_open_visible(
        &self,
        id: u64,
        req: OpenVisibleRequest,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        let space_name = named_space(req.space.as_deref())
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
        {
            let eff = cfg.effective_space_automation(&space_name);
            if eff.shared_only || eff.trust != AutomationTrust::FullControl || !allows_logins(&eff)
            {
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
            if !(eff.public_web && is_public_https
                || host_matches_automation_allowlist(&host, &eff.allowed_domains))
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
        if eff.shared_only || eff.trust == AutomationTrust::Off {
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
        mut command: Command,
        space: Option<String>,
        access: LiveAccess,
        cfg: &RavelConfig,
    ) -> ResponseEnvelope {
        let denied = |reason: &str, message: String, space, url| {
            ResponseEnvelope::ok(
                id,
                ResponsePayload::Agent(Box::new(AgentResponse::denied(
                    reason, message, space, url,
                ))),
            )
        };
        if !self.effective_automation_enabled(cfg) {
            let url = match command {
                Command::Snapshot(r) => r.url,
                Command::Split(r) => r.url,
                _ => None,
            };
            return denied(
                "automation_disabled",
                "local automation is disabled in config.toml".to_owned(),
                space,
                url,
            );
        }

        match &command {
            Command::FinishTask(r) if !r.valid() => {
                return denied(
                    "invalid_request",
                    "Choose one available tab or folder.".into(),
                    None,
                    None,
                )
            }
            Command::CreateFolder(r) if !ravel_ipc::valid_folder_name(&r.name) => {
                return denied("invalid_request", "Invalid folder name.".into(), None, None)
            }
            Command::OpenFolderTab(r) if !ravel_ipc::valid_folder_id(&r.folder_id) => {
                return denied(
                    "folder_unavailable",
                    "This folder is unavailable.".into(),
                    None,
                    None,
                )
            }
            _ => {}
        }
        // An explicit folder determines its own Space in the live browser.
        // Keep the original Space on denials and the forwarded command.
        let effective_space = if matches!(command, Command::OpenTab(_) | Command::CreateFolder(_)) {
            Some(named_space(space.as_deref()).unwrap_or("automation"))
        } else {
            space.as_deref()
        };
        let folder_write = matches!(
            command,
            Command::OpenFolderTab(_) | Command::CreateFolder(_)
        );
        // The shell alone can resolve an opaque share handle. It checks both the
        // current grant and the actual Space before any page action or request.
        let share_handle = match &command {
            Command::Wait(r) => r.tab_id.as_deref(),
            Command::SleepTab(r) => Some(r.tab_id.as_str()),
            Command::Navigate(r) => Some(r.tab_id.as_str()),
            _ => None,
        }
        .and_then(|id| id.parse::<u32>().ok())
        .is_some_and(|id| (1_100_000_000..2_100_000_000).contains(&id));
        let url_info = match &mut command {
            Command::Scroll(r) if !r.valid() => {
                return denied(
                    "invalid_request",
                    "Invalid scroll direction or distance.".into(),
                    space,
                    None,
                );
            }
            Command::Key(r) if !is_allowed_automation_key(r.key.trim()) => {
                return denied(
                    "invalid_key",
                    format!("key '{}' is not in the safe allow-list", r.key),
                    space,
                    None,
                );
            }
            Command::OpenTab(ravel_ipc::OpenTabRequest { url, .. })
            | Command::OpenFolderTab(ravel_ipc::OpenFolderTabRequest { url, .. })
            | Command::Navigate(ravel_ipc::NavigateRequest { url, .. }) => {
                let (norm, host) = match validate_live_tab_url(url) {
                    Ok(pair) => pair,
                    Err(msg) => return denied("domain_not_allowed", msg, space, None),
                };
                *url = norm;
                Some((url.as_str(), host))
            }
            Command::Split(r) => match &mut r.url {
                Some(url) => {
                    let (norm, host) = match validate_auth_http_url(url) {
                        Ok(pair) => pair,
                        Err(msg) => {
                            return denied("domain_not_allowed", msg, space, Some(url.clone()))
                        }
                    };
                    *url = norm;
                    Some((url.as_str(), host))
                }
                None => None,
            },
            _ => None,
        };

        if let Some(space_name) = named_space(effective_space) {
            if let Some(eff) = local_space_policy(cfg, space_name) {
                if eff.shared_only && folder_write {
                    return denied(
                        "folder_unavailable",
                        "This folder is unavailable.".into(),
                        None,
                        None,
                    );
                }
                let require_full_control = match access {
                    LiveAccess::ReadOnly => false,
                    LiveAccess::FullControl => true,
                    LiveAccess::FullOutsideAutomation => !is_automation_space_key(space_name),
                };
                if eff.trust == AutomationTrust::Off {
                    return denied(
                        "space_trust_off",
                        plain_space_off_msg(space_name),
                        Some(space_name.to_owned()),
                        None,
                    );
                }
                if !share_handle
                    && require_full_control
                    && eff.trust != AutomationTrust::FullControl
                {
                    return denied(
                        "read_only_violation",
                        plain_read_only_msg(space_name),
                        Some(space_name.to_owned()),
                        None,
                    );
                }
                if let Some((norm_url, host)) = url_info {
                    let allowlisted = validate_auth_http_url(norm_url).is_ok()
                        && host_matches_automation_allowlist(&host, &eff.allowed_domains);
                    let public_allowed = space_allows_public_live_url(&eff, norm_url);
                    if !share_handle && !allowlisted && !public_allowed {
                        return denied(
                            "domain_not_allowed",
                            plain_live_domain_denied_msg(&eff, space_name, &host),
                            Some(space_name.to_owned()),
                            None,
                        );
                    }
                }
            }
        }

        let forward_req = RequestEnvelope::new(id, command);
        match self.forward_to_live_automation_socket(&forward_req) {
            Ok(resp) => resp,
            Err(ForwardError::NotRunning)
                if effective_space.is_none() && matches!(forward_req.command, Command::Tabs(_)) =>
            {
                self.handle_list_tabs(id)
            }
            Err(err) => ResponseEnvelope::ok(
                id,
                ResponsePayload::Agent(Box::new(AgentResponse::error(
                    err.reason(),
                    err.to_string(),
                    effective_space.map(str::to_owned),
                    None,
                ))),
            ),
        }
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
            let mut reg = self
                .tabs
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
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
            let mut reg = self
                .tabs
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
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

        let registry = self
            .tabs
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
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
}

fn validate_live_tab_url(raw: &str) -> Result<(String, String), String> {
    validate_auth_http_url(raw)
        .or_else(|_| check_public_web_url(raw).map(|t| (t.url, t.host)))
        .map_err(|e| e.to_string())
}

fn space_allows_public_live_url(eff: &EffectiveSpaceAutomation, norm_url: &str) -> bool {
    eff.public_web
        && eff.allow_agent_auth
        && eff.logins.is_separate()
        && check_public_web_url(norm_url).is_ok()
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
        options: DaemonServerOptions,
    ) -> Result<Self, ServerError> {
        let DaemonServerOptions {
            config_path,
            cli_enable_automation,
            palette_socket_target,
            automation_socket_target,
            install_signals,
        } = options;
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
            cli_enable_automation: AtomicBool::new(cli_enable_automation),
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
                    let was_enabled = state.effective_automation_enabled(&state.snapshot_config());
                    state.reload_config_if_valid();
                    if was_enabled && !state.effective_automation_enabled(&state.snapshot_config())
                    {
                        break;
                    }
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
                            if ravel_ipc::paths::verify_peer_euid(&stream).is_err()
                                || !try_reserve_client_thread(&active_clients)
                            {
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

        drop(bound);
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
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .terminate_all_visible();

        // Explicit drop order: restore signal disposition before closing pipe,
        // and remove the socket file cleanly.
        drop(signal_guard);
        drop(shutdown_handle);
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
            let mut pending = self
                .pending
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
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
        let mut pending = self
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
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
                Ok(req) => {
                    let Ok(connection) = reader.stream.try_clone() else {
                        slots.leave_busy();
                        return;
                    };
                    CLIENT.with(|slot| slot.replace(Some((connection, req.parent_job))));
                    let reply = state.handle_request(req);
                    CLIENT.with(|slot| slot.take());
                    reply
                }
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
        Ok(_) => Err(ServerError::AlreadyRunning(socket_path.to_path_buf())),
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

fn bind_private(path: &Path) -> io::Result<UnixListener> {
    use std::os::unix::ffi::OsStrExt;
    let bytes = path.as_os_str().as_bytes();
    // SAFETY: sockaddr_un can be zeroed. The path fits including its NUL terminator.
    let mut addr: libc::sockaddr_un = unsafe { std::mem::zeroed() };
    if bytes.len() >= addr.sun_path.len() || bytes.contains(&0) {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    addr.sun_family = libc::AF_UNIX as _;
    for (dst, src) in addr.sun_path.iter_mut().zip(bytes) {
        *dst = *src as _;
    }
    let len =
        (std::mem::offset_of!(libc::sockaddr_un, sun_path) + bytes.len() + 1) as libc::socklen_t;
    // SAFETY: the fresh fd is adopted once and closed on every failure. Linux copies
    // the socket mode to its filesystem inode at bind time.
    unsafe {
        let fd = libc::socket(libc::AF_UNIX, libc::SOCK_STREAM | libc::SOCK_CLOEXEC, 0);
        if fd < 0 {
            return Err(io::Error::last_os_error());
        }
        let listener = UnixListener::from_raw_fd(fd);
        if libc::fchmod(fd, SOCKET_FILE_MODE) != 0
            || libc::bind(fd, (&raw const addr).cast(), len) != 0
        {
            return Err(io::Error::last_os_error());
        }
        if libc::listen(fd, 128) != 0 {
            let err = io::Error::last_os_error();
            let _ = fs::remove_file(path);
            return Err(err);
        }
        Ok(listener)
    }
}

fn bind_socket_0600(parent_dir: &Path, socket_path: &Path) -> Result<BoundSocket, ServerError> {
    let nonce = getrandom::u64().map_err(|_| io::Error::other("socket randomness unavailable"))?;
    let tmp_path = parent_dir.join(format!(".socket.{nonce:016x}"));
    let listener = bind_private(&tmp_path).map_err(|source| ServerError::Bind {
        path: tmp_path.clone(),
        source,
    })?;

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
    use ravel_ipc::ResponseResult;
    use std::io::Write;

    fn tabs() -> RequestEnvelope {
        RequestEnvelope::new(1, Command::Tabs(ravel_ipc::LiveTabsRequest { space: None }))
    }

    fn server(path: &Path) -> DaemonServer {
        DaemonServer::bind(
            path.with_file_name("daemon.sock"),
            RavelConfig::default(),
            Arc::new(ShellEngineBridge::default()),
            DaemonServerOptions {
                cli_enable_automation: true,
                palette_socket_target: SocketTarget::Disabled,
                automation_socket_target: SocketTarget::Custom(path.to_owned()),
                ..Default::default()
            },
        )
        .expect("bind daemon")
    }

    fn listen(path: &Path) -> UnixListener {
        let listener = UnixListener::bind(path).expect("bind automation socket");
        fs::set_permissions(path, fs::Permissions::from_mode(SOCKET_FILE_MODE)).expect("chmod");
        listener
    }

    #[test]
    fn disabled_commands_keep_their_reply_types_and_context() {
        let dir = tempfile::tempdir().unwrap();
        let server = DaemonServer::bind(
            dir.path().join("daemon.sock"),
            RavelConfig::default(),
            Arc::new(ShellEngineBridge::default()),
            DaemonServerOptions {
                automation_socket_target: SocketTarget::Disabled,
                ..Default::default()
            },
        )
        .unwrap();
        let dispatch = |command| {
            server
                .state
                .handle_request(RequestEnvelope::new(1, command))
        };

        // The kill switch precedes key and URL validation. Split and Snapshot
        // echo the requested URL, while OpenTab omits it and has no default Space yet.
        let url = Some("invalid".to_owned());
        let space = Some("Work".to_owned());
        for (command, expected_space, expected_url) in [
            (
                Command::Key(ravel_ipc::KeyRequest {
                    space: space.clone(),
                    ..Default::default()
                }),
                space.clone(),
                None,
            ),
            (
                Command::OpenTab(ravel_ipc::OpenTabRequest::default()),
                None,
                None,
            ),
            (
                Command::Split(ravel_ipc::SplitRequest {
                    space: space.clone(),
                    url: url.clone(),
                    ..Default::default()
                }),
                space.clone(),
                url.clone(),
            ),
            (
                Command::Snapshot(SnapshotRequest {
                    space: space.clone(),
                    url: url.clone(),
                    ..Default::default()
                }),
                space,
                url,
            ),
            (
                Command::CloseTab(ravel_ipc::CloseTabRequest {
                    tab_id: "42".into(),
                    space: None,
                }),
                None,
                None,
            ),
        ] {
            let response = dispatch(command);
            let ResponseResult::Ok {
                payload: ResponsePayload::Agent(agent),
            } = response.result
            else {
                panic!("expected disabled agent reply, got {response:?}");
            };
            assert_eq!(agent.status, "denied");
            assert_eq!(agent.reason.as_deref(), Some("automation_disabled"));
            assert_eq!(agent.space, expected_space);
            assert_eq!(agent.url, expected_url);
        }
        for command in [
            Command::Snapshot(SnapshotRequest {
                tab_id: Some("42".into()),
                ..Default::default()
            }),
            Command::CloseTab(ravel_ipc::CloseTabRequest {
                tab_id: " 42 ".into(),
                space: None,
            }),
        ] {
            assert!(matches!(
                dispatch(command).result,
                ResponseResult::Error {
                    code: ErrorCode::AutomationDisabled,
                    ..
                }
            ));
        }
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
        let err = DaemonState::exchange_request(stream, &tabs(), Duration::from_millis(50))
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
    fn fifth_renderer_waits_until_one_slot_is_released() {
        let mut slots: Vec<_> = (0..4)
            .map(|_| super::HeadlessSlot::enter().unwrap())
            .collect();
        let (tx, rx) = std::sync::mpsc::channel();
        let worker = std::thread::spawn(move || {
            let _slot = super::HeadlessSlot::enter().unwrap();
            tx.send(()).unwrap();
        });
        assert!(rx
            .recv_timeout(std::time::Duration::from_millis(100))
            .is_err());
        slots.pop();
        rx.recv_timeout(std::time::Duration::from_secs(3)).unwrap();
        worker.join().unwrap();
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
