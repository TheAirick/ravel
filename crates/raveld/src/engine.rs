use crate::egress::{EgressPolicy, EgressProxy, EgressReport};
use ravel_ipc::{SnapshotElement, MAX_FRAME_BYTES};
use serde::Deserialize;
use std::collections::BTreeSet;
use std::env;
use std::io::{self, Read};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus, Stdio};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};
use thiserror::Error;

/// Default timeout for a single headless `ravel-shell` invocation.
pub const DEFAULT_ENGINE_TIMEOUT: Duration = Duration::from_secs(25);

const SHUTDOWN_GRACE_PERIOD: Duration = Duration::from_millis(1000);

/// Result of a headless check (`--headless-check`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HeadlessCheckOutput {
    pub url: String,
    pub title: String,
    pub text: String,
}

/// Result of a headless read (`--headless-read`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HeadlessReadOutput {
    pub url: String,
    pub title: String,
    pub markdown: String,
}

/// Result of a public-web headless read (`--headless-public-read`, RAV-49).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HeadlessPublicReadOutput {
    pub url: String,
    pub title: String,
    pub markdown: String,
    pub hidden_text_filtered: u32,
    /// Requests (subresources, fetches, sockets, navigations) the egress filter refused.
    pub blocked_requests: u32,
}

/// Result of a headless snapshot (`--headless-snapshot`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HeadlessSnapshotOutput {
    pub url: String,
    pub title: String,
    pub elements: Vec<SnapshotElement>,
}

/// Errors produced while locating or running `ravel-shell`.
#[derive(Debug, Error)]
pub enum EngineError {
    #[error("could not locate ravel-shell binary: {0}")]
    ShellNotFound(String),
    #[error("failed to spawn ravel-shell at '{path}': {source}")]
    Spawn {
        path: PathBuf,
        #[source]
        source: io::Error,
    },
    #[error("ravel-shell timed out after {0:?}")]
    Timeout(Duration),
    #[error("ravel-shell aborted due to daemon shutdown")]
    ShuttingDown,
    #[error("ravel-shell failed: {0}")]
    Execution(String),
    #[error("ravel-shell returned invalid JSON output: {0}")]
    InvalidOutput(String),
    /// The public-web guard refused the URL or a redirect hop (RAV-49).
    #[error("{message}")]
    Blocked { reason: String, message: String },
    /// The installed `ravel-shell` is too old for the requested headless mode.
    #[error("{0}")]
    Unsupported(String),
    /// The per-run network egress filter could not start, so nothing was loaded (fail closed).
    #[error("could not start Ravel's network filter for the headless engine: {0}")]
    EgressUnavailable(String),
}

/// Environment variables that could route (or un-route) engine traffic around the filter.
const PROXY_ENV_TO_CLEAR: &[&str] = &["no_proxy", "NO_PROXY"];
const PROXY_ENV_TO_SET: &[&str] = &[
    "http_proxy",
    "https_proxy",
    "HTTP_PROXY",
    "HTTPS_PROXY",
    "all_proxy",
    "ALL_PROXY",
];

/// Applies the filtering proxy to a headless `ravel-shell` command (RAV-49).
///
/// Sets every proxy variable libcurl / Ladybird read to `proxy_url` and strips `NO_PROXY`
/// so nothing (not even `localhost`) bypasses it.
pub fn apply_egress_env(cmd: &mut Command, proxy_url: &str) {
    for name in PROXY_ENV_TO_CLEAR {
        cmd.env_remove(name);
    }
    for name in PROXY_ENV_TO_SET {
        cmd.env(name, proxy_url);
    }
}

static RUN_DIR_COUNTER: AtomicU64 = AtomicU64::new(0);

/// A Ravel-owned per-run temp dir (the child's `TMPDIR`, which holds Ladybird's
/// `--temporary-profile`). Removed after the process group exits, even after a timeout kill.
struct RunTempDir(PathBuf);

impl RunTempDir {
    fn create() -> io::Result<Self> {
        use std::os::unix::fs::DirBuilderExt;
        let base = env::temp_dir();
        for _ in 0..16 {
            let n = RUN_DIR_COUNTER.fetch_add(1, Ordering::Relaxed);
            let nanos = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.subsec_nanos())
                .unwrap_or_default();
            let path = base.join(format!("ravel-h-{}-{n}-{nanos:x}", std::process::id()));
            match std::fs::DirBuilder::new().mode(0o700).create(&path) {
                Ok(()) => return Ok(Self(path)),
                Err(err) if err.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(err) => return Err(err),
            }
        }
        Err(io::Error::new(
            io::ErrorKind::AlreadyExists,
            "could not create a unique temp dir",
        ))
    }
}

impl Drop for RunTempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

/// Thread-safe registry of active in-flight headless process group IDs (`pgid`).
///
/// Serializes process-group reaping (`try_wait`) against shutdown signaling so
/// `kill(-pgid, ...)` can never race with PID reuse and every in-flight
/// `ravel-shell` + `ladybird-*` process tree is terminated promptly on daemon
/// shutdown.
#[derive(Debug, Default)]
pub struct ActiveProcessGroups {
    shutting_down: AtomicBool,
    pgids: Mutex<BTreeSet<libc::pid_t>>,
}

impl ActiveProcessGroups {
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    #[must_use]
    pub fn is_shutting_down(&self) -> bool {
        self.shutting_down.load(Ordering::Acquire)
    }

    /// Registers a newly spawned process group. Returns `false` if daemon
    /// shutdown has already started (in which case the caller must immediately
    /// terminate the process group).
    pub fn register(&self, pgid: libc::pid_t) -> bool {
        let mut guard = self.pgids.lock().expect("active pgids lock poisoned");
        if self.shutting_down.load(Ordering::Acquire) {
            return false;
        }
        guard.insert(pgid);
        true
    }

    /// Non-blocking `try_wait` synchronized with the registry so a reaped PID
    /// is removed from the registry before any shutdown signal can target it.
    pub fn try_wait_and_unregister(
        &self,
        child: &mut Child,
        pgid: libc::pid_t,
    ) -> io::Result<Option<ExitStatus>> {
        let mut guard = self.pgids.lock().expect("active pgids lock poisoned");
        let res = child.try_wait()?;
        if res.is_some() {
            guard.remove(&pgid);
        }
        Ok(res)
    }

    /// Terminates a single child process group cleanly (`SIGTERM` -> grace ->
    /// `SIGKILL`), unregistering it before final `wait()`.
    pub fn terminate_child_and_unregister(&self, child: &mut Child, pgid: libc::pid_t) {
        if matches!(self.try_wait_and_unregister(child, pgid), Ok(Some(_))) {
            return;
        }

        if pgid > 0 {
            let guard = self.pgids.lock().expect("active pgids lock poisoned");
            if guard.contains(&pgid) {
                // SAFETY: `pgid` is still an unreaped child process group owned by us.
                unsafe {
                    libc::kill(-pgid, libc::SIGTERM);
                }
            }
        }

        let grace_deadline = Instant::now() + Duration::from_millis(500);
        while Instant::now() < grace_deadline {
            if matches!(self.try_wait_and_unregister(child, pgid), Ok(Some(_))) {
                return;
            }
            thread::sleep(Duration::from_millis(20));
        }

        {
            let mut guard = self.pgids.lock().expect("active pgids lock poisoned");
            if pgid > 0 {
                // SAFETY: `pgid` has not yet been reaped so PID reuse is impossible.
                unsafe {
                    libc::kill(-pgid, libc::SIGKILL);
                }
            }
            guard.remove(&pgid);
        }

        let _ = child.kill();
        let _ = child.wait();
    }

    /// Marks the daemon as shutting down and terminates all active in-flight
    /// process groups (`SIGTERM`, wait up to 1s, then `SIGKILL` any survivors).
    pub fn terminate_all(&self) {
        {
            let guard = self.pgids.lock().expect("active pgids lock poisoned");
            self.shutting_down.store(true, Ordering::Release);
            for &pgid in guard.iter() {
                if pgid > 0 {
                    // SAFETY: every `pgid` in the locked set is unreaped.
                    unsafe {
                        libc::kill(-pgid, libc::SIGTERM);
                    }
                }
            }
        }

        let deadline = Instant::now() + SHUTDOWN_GRACE_PERIOD;
        while Instant::now() < deadline {
            let empty = self
                .pgids
                .lock()
                .expect("active pgids lock poisoned")
                .is_empty();
            if empty {
                return;
            }
            thread::sleep(Duration::from_millis(20));
        }

        let guard = self.pgids.lock().expect("active pgids lock poisoned");
        for &pgid in guard.iter() {
            if pgid > 0 {
                // SAFETY: every `pgid` remaining in the locked set is unreaped.
                unsafe {
                    libc::kill(-pgid, libc::SIGKILL);
                }
            }
        }
    }
}

/// Trait abstracting Ladybird engine execution so unit tests can mock it
/// while production and integration tests run real `ravel-shell`.
pub trait EngineBridge: Send + Sync {
    fn headless_check(&self, url: &str) -> Result<HeadlessCheckOutput, EngineError>;
    fn headless_read(&self, url: &str) -> Result<HeadlessReadOutput, EngineError>;
    fn headless_snapshot(&self, url: &str) -> Result<HeadlessSnapshotOutput, EngineError>;
    fn spawn_visible(&self, url: &str) -> Result<VisibleProcess, EngineError>;

    /// Immediately signals and tears down all in-flight headless process groups
    /// during daemon shutdown (`SIGINT` / `SIGTERM`).
    fn shutdown_in_flight(&self) {}

    /// The egress policy for this engine (RAV-49). Anonymous URL reads are checked with it
    /// before the engine starts, and the engine's network filter enforces it per request.
    fn egress_policy(&self) -> EgressPolicy {
        EgressPolicy::public_only()
    }
}

/// Tracked visible `ravel-shell` child process with process-group cleanup.
pub struct VisibleProcess {
    child: Child,
    pgid: libc::pid_t,
}

impl std::fmt::Debug for VisibleProcess {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("VisibleProcess")
            .field("pid", &self.child.id())
            .field("pgid", &self.pgid)
            .finish()
    }
}

impl VisibleProcess {
    /// Returns true if the visible shell process is still running.
    pub fn is_alive(&mut self) -> bool {
        matches!(self.child.try_wait(), Ok(None))
    }

    /// Gracefully terminates the visible shell process group and reaps it.
    pub fn terminate(&mut self) {
        terminate_process_group(&mut self.child, self.pgid);
    }
}

impl Drop for VisibleProcess {
    fn drop(&mut self) {
        self.terminate();
    }
}

/// Production bridge that invokes the real Qt Quick / Ladybird `ravel-shell` binary.
#[derive(Debug, Clone)]
pub struct ShellEngineBridge {
    shell_bin_override: Option<PathBuf>,
    timeout: Duration,
    active_pgids: Arc<ActiveProcessGroups>,
    egress_policy: EgressPolicy,
}

impl Default for ShellEngineBridge {
    fn default() -> Self {
        Self::new(None, DEFAULT_ENGINE_TIMEOUT)
    }
}

impl ShellEngineBridge {
    #[must_use]
    pub fn new(shell_bin_override: Option<PathBuf>, timeout: Duration) -> Self {
        Self {
            shell_bin_override,
            timeout,
            active_pgids: Arc::new(ActiveProcessGroups::new()),
            egress_policy: EgressPolicy::public_only(),
        }
    }

    /// Replaces the egress policy (tests inject a resolver stub or a local test listener).
    #[must_use]
    pub fn with_egress_policy(mut self, policy: EgressPolicy) -> Self {
        self.egress_policy = policy;
        self
    }

    /// Resolves the `ravel-shell` binary path without any hard-coded user paths.
    pub fn resolve_shell_binary(&self) -> Result<PathBuf, EngineError> {
        if let Some(ref explicit) = self.shell_bin_override {
            if is_executable_file(explicit) {
                return Ok(explicit.clone());
            }
            return Err(EngineError::ShellNotFound(format!(
                "configured shell binary '{}' does not exist or is not executable",
                explicit.display()
            )));
        }

        resolve_shell_binary_default()
    }

    fn run_headless_json(&self, flag: &str, url: &str) -> Result<serde_json::Value, EngineError> {
        self.run_headless_json_with_env(flag, url, &[])
            .map(|(value, _)| value)
    }

    /// Runs one headless `ravel-shell` behind a fresh egress filter (RAV-49) and a Ravel-owned
    /// temp dir. Fails closed when the filter cannot start. If the page ended on a target the
    /// filter refused, returns [`EngineError::Blocked`] instead of the filter's error page.
    fn run_headless_json_with_env(
        &self,
        flag: &str,
        url: &str,
        extra_env: &[(&str, &str)],
    ) -> Result<(serde_json::Value, EgressReport), EngineError> {
        if self.active_pgids.is_shutting_down() {
            return Err(EngineError::ShuttingDown);
        }
        let shell_bin = self.resolve_shell_binary()?;
        let run_dir = RunTempDir::create()
            .map_err(|err| EngineError::EgressUnavailable(format!("temp dir: {err}")))?;
        let proxy = EgressProxy::start(self.egress_policy.clone())
            .map_err(|err| EngineError::EgressUnavailable(err.to_string()))?;
        let result =
            self.run_headless_json_inner(&shell_bin, flag, url, extra_env, &proxy, &run_dir);
        let report = proxy.stop();
        drop(run_dir);
        if !report.blocked.is_empty() {
            let list: Vec<String> = report
                .blocked
                .iter()
                .map(|b| format!("{}:{} ({})", b.host, b.port, b.reason))
                .collect();
            eprintln!(
                "ravel: network filter refused {} request(s) from the headless engine: {}",
                list.len(),
                list.join(", ")
            );
        }
        let value = result?;
        for candidate in [
            value.get("url").and_then(serde_json::Value::as_str),
            Some(url),
        ]
        .into_iter()
        .flatten()
        {
            if let Some(block) = report.blocked_for_url(candidate) {
                return Err(EngineError::Blocked {
                    reason: block.reason.to_owned(),
                    message: block.message.clone(),
                });
            }
        }
        Ok((value, report))
    }

    fn run_headless_json_inner(
        &self,
        shell_bin: &Path,
        flag: &str,
        url: &str,
        extra_env: &[(&str, &str)],
        proxy: &EgressProxy,
        run_dir: &RunTempDir,
    ) -> Result<serde_json::Value, EngineError> {
        let shell_bin = shell_bin.to_path_buf();
        let parent_pid = std::process::id() as libc::pid_t;
        let mut cmd = Command::new(&shell_bin);
        cmd.arg(flag)
            .arg(url)
            .envs(extra_env.iter().copied())
            .env("TMPDIR", &run_dir.0)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        apply_egress_env(&mut cmd, &proxy.proxy_url());

        // SAFETY: `setpgid`, `prctl(PR_SET_PDEATHSIG, ...)`, `getppid`, and `_exit`
        // are async-signal-safe. Isolates `ravel-shell` + its `ladybird-*` helpers
        // into a dedicated process group and ensures even `SIGKILL` of `raveld`
        // tears down `ravel-shell`.
        unsafe {
            cmd.pre_exec(move || {
                if libc::setpgid(0, 0) != 0 {
                    return Err(io::Error::last_os_error());
                }
                if libc::getppid() != parent_pid {
                    libc::_exit(128 + libc::SIGKILL);
                }
                if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL) != 0 {
                    return Err(io::Error::last_os_error());
                }
                // Re-check after `prctl` to close the parent-death race window.
                if libc::getppid() != parent_pid {
                    libc::_exit(128 + libc::SIGKILL);
                }
                Ok(())
            });
        }

        let mut child = cmd.spawn().map_err(|source| EngineError::Spawn {
            path: shell_bin.clone(),
            source,
        })?;
        let pgid = child.id() as libc::pid_t;

        if !self.active_pgids.register(pgid) {
            terminate_process_group(&mut child, pgid);
            return Err(EngineError::ShuttingDown);
        }

        let stdout_pipe = child.stdout.take();
        let stderr_pipe = child.stderr.take();

        let stdout_handle =
            thread::spawn(move || read_bounded_stream(stdout_pipe, MAX_FRAME_BYTES));
        let stderr_handle = thread::spawn(move || read_bounded_stream(stderr_pipe, 256 * 1024));

        let mut guard = ChildGroupGuard {
            child: Some(child),
            pgid,
            registry: Arc::clone(&self.active_pgids),
        };

        let deadline = Instant::now() + self.timeout;
        let status = loop {
            let try_res = {
                let child_ref = guard.child.as_mut().expect("child present");
                self.active_pgids.try_wait_and_unregister(child_ref, pgid)
            };
            match try_res {
                Ok(Some(exit_status)) => {
                    // Already reaped and unregistered; clear guard so Drop is a no-op.
                    guard.child = None;
                    break exit_status;
                }
                Ok(None) => {
                    if self.active_pgids.is_shutting_down() {
                        drop(guard);
                        let _ = stdout_handle.join();
                        let _ = stderr_handle.join();
                        return Err(EngineError::ShuttingDown);
                    }
                    if Instant::now() >= deadline {
                        // Drop guard triggers graceful SIGTERM -> SIGKILL + reap on process group.
                        drop(guard);
                        let _ = stdout_handle.join();
                        let _ = stderr_handle.join();
                        return Err(EngineError::Timeout(self.timeout));
                    }
                    thread::sleep(Duration::from_millis(15));
                }
                Err(err) => {
                    drop(guard);
                    let _ = stdout_handle.join();
                    let _ = stderr_handle.join();
                    return Err(EngineError::Execution(format!(
                        "failed while waiting for ravel-shell: {err}"
                    )));
                }
            }
        };

        let stdout_bytes = stdout_handle.join().unwrap_or_default();
        let stderr_bytes = stderr_handle.join().unwrap_or_default();
        let stdout_str = String::from_utf8_lossy(&stdout_bytes);
        let stderr_str = String::from_utf8_lossy(&stderr_bytes);

        if let Some(value) = parse_json_from_stdout(&stdout_str) {
            if value.get("ok").and_then(serde_json::Value::as_bool) == Some(true) {
                return Ok(value);
            }
            if value.get("blocked").and_then(serde_json::Value::as_bool) == Some(true) {
                return Err(EngineError::Blocked {
                    reason: value
                        .get("reason")
                        .and_then(serde_json::Value::as_str)
                        .unwrap_or("not_public")
                        .to_owned(),
                    message: value
                        .get("error")
                        .and_then(serde_json::Value::as_str)
                        .unwrap_or("blocked by the public web guard")
                        .to_owned(),
                });
            }
            let msg = value
                .get("error")
                .and_then(serde_json::Value::as_str)
                .unwrap_or("unknown headless engine error");
            return Err(EngineError::Execution(msg.to_owned()));
        }

        if !status.success() {
            let detail = stderr_str.trim();
            if detail.contains("Unknown option") && detail.contains(flag.trim_start_matches('-')) {
                return Err(EngineError::Unsupported(format!(
                    "the installed ravel-shell ({}) does not support {flag}; update Ravel",
                    shell_bin.display()
                )));
            }
            if detail.is_empty() {
                return Err(EngineError::Execution(format!(
                    "ravel-shell exited with {status} without JSON output"
                )));
            }
            return Err(EngineError::Execution(format!(
                "ravel-shell exited with {status}: {detail}"
            )));
        }

        Err(EngineError::InvalidOutput(format!(
            "expected JSON object from ravel-shell, got: {}",
            stdout_str.trim()
        )))
    }
}

impl ShellEngineBridge {
    /// RAV-49: reads a PUBLIC `http(s)` page in a fresh, signed-out, throwaway profile via
    /// `ravel-shell --headless-public-read`, which refuses local/private hosts on the first URL
    /// and on every redirect hop. Never touches a running browser or its sessions.
    pub fn headless_public_read(&self, url: &str) -> Result<HeadlessPublicReadOutput, EngineError> {
        #[derive(Deserialize)]
        struct RawPublicRead {
            url: String,
            #[serde(default)]
            title: String,
            #[serde(default)]
            markdown: String,
            #[serde(default)]
            hidden_text_filtered: u32,
        }

        // `offscreen` guarantees an older shell that does not know the flag can never open a window.
        let (value, report) = self.run_headless_json_with_env(
            "--headless-public-read",
            url,
            &[("QT_QPA_PLATFORM", "offscreen")],
        )?;
        let parsed: RawPublicRead = serde_json::from_value(value)
            .map_err(|err| EngineError::InvalidOutput(err.to_string()))?;
        Ok(HeadlessPublicReadOutput {
            url: parsed.url,
            title: parsed.title,
            markdown: parsed.markdown,
            hidden_text_filtered: parsed.hidden_text_filtered,
            blocked_requests: report.policy_blocked_count(),
        })
    }
}

impl EngineBridge for ShellEngineBridge {
    fn headless_check(&self, url: &str) -> Result<HeadlessCheckOutput, EngineError> {
        #[derive(Deserialize)]
        struct RawCheck {
            url: String,
            #[serde(default)]
            title: String,
            #[serde(default)]
            text: String,
        }

        let value = self.run_headless_json("--headless-check", url)?;
        let parsed: RawCheck = serde_json::from_value(value)
            .map_err(|err| EngineError::InvalidOutput(err.to_string()))?;
        Ok(HeadlessCheckOutput {
            url: parsed.url,
            title: parsed.title,
            text: parsed.text,
        })
    }

    fn headless_read(&self, url: &str) -> Result<HeadlessReadOutput, EngineError> {
        #[derive(Deserialize)]
        struct RawRead {
            url: String,
            #[serde(default)]
            title: String,
            #[serde(default)]
            markdown: String,
        }

        let value = self.run_headless_json("--headless-read", url)?;
        let parsed: RawRead = serde_json::from_value(value)
            .map_err(|err| EngineError::InvalidOutput(err.to_string()))?;
        Ok(HeadlessReadOutput {
            url: parsed.url,
            title: parsed.title,
            markdown: parsed.markdown,
        })
    }

    fn headless_snapshot(&self, url: &str) -> Result<HeadlessSnapshotOutput, EngineError> {
        #[derive(Deserialize)]
        struct RawSnapshot {
            url: String,
            #[serde(default)]
            title: String,
            #[serde(default)]
            elements: Vec<SnapshotElement>,
        }

        let value = self.run_headless_json("--headless-snapshot", url)?;
        let parsed: RawSnapshot = serde_json::from_value(value)
            .map_err(|err| EngineError::InvalidOutput(err.to_string()))?;
        Ok(HeadlessSnapshotOutput {
            url: parsed.url,
            title: parsed.title,
            elements: parsed.elements,
        })
    }

    fn spawn_visible(&self, url: &str) -> Result<VisibleProcess, EngineError> {
        let shell_bin = self.resolve_shell_binary()?;
        let mut cmd = Command::new(&shell_bin);
        cmd.arg(url)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null());

        // SAFETY: `setpgid(0, 0)` is async-signal-safe and isolates the visible
        // window process group for clean teardown on `close_tab` / daemon shutdown.
        // Note: Do NOT set `PR_SET_PDEATHSIG` here because Linux triggers it when
        // the spawning client-handler thread exits, whereas a visible window is
        // intentionally owned by `TabRegistry` beyond that request thread's lifetime.
        unsafe {
            cmd.pre_exec(|| {
                if libc::setpgid(0, 0) != 0 {
                    return Err(io::Error::last_os_error());
                }
                Ok(())
            });
        }

        let child = cmd.spawn().map_err(|source| EngineError::Spawn {
            path: shell_bin,
            source,
        })?;
        let pgid = child.id() as libc::pid_t;
        Ok(VisibleProcess { child, pgid })
    }

    fn egress_policy(&self) -> EgressPolicy {
        self.egress_policy.clone()
    }

    fn shutdown_in_flight(&self) {
        self.active_pgids.terminate_all();
    }
}

/// Resolves `ravel-shell` via `RAVEL_SHELL_BIN`, sibling binary path, ancestor
/// `build/shell/ravel-shell`, or `$PATH`.
pub fn resolve_shell_binary_default() -> Result<PathBuf, EngineError> {
    if let Some(env_path) = env::var_os("RAVEL_SHELL_BIN") {
        if !env_path.is_empty() {
            let candidate = PathBuf::from(env_path);
            if is_executable_file(&candidate) {
                return Ok(candidate);
            }
            return Err(EngineError::ShellNotFound(format!(
                "RAVEL_SHELL_BIN='{}' does not exist or is not executable",
                candidate.display()
            )));
        }
    }

    // Sibling of the path we were launched by (e.g. a gc-root or profile `bin/ravel` symlink),
    // so `.../bin/ravel` always pairs with the `.../bin/ravel-shell` it was installed with.
    if let Some(arg0) = env::args_os().next() {
        let launched = PathBuf::from(arg0);
        if launched.components().count() > 1 {
            if let Some(dir) = launched.parent() {
                let sibling = dir.join("ravel-shell");
                if is_executable_file(&sibling) {
                    return Ok(sibling);
                }
            }
        }
    }

    if let Ok(exe) = env::current_exe() {
        if let Some(dir) = exe.parent() {
            let sibling = dir.join("ravel-shell");
            if is_executable_file(&sibling) {
                return Ok(sibling);
            }
        }
        if let Some(found) = find_in_ancestors(&exe, Path::new("build/shell/ravel-shell"), 6) {
            return Ok(found);
        }
    }

    if let Ok(cwd) = env::current_dir() {
        if let Some(found) = find_in_ancestors(&cwd, Path::new("build/shell/ravel-shell"), 5) {
            return Ok(found);
        }
    }

    if let Some(path_var) = env::var_os("PATH") {
        for dir in env::split_paths(&path_var) {
            let candidate = dir.join("ravel-shell");
            if is_executable_file(&candidate) {
                return Ok(candidate);
            }
        }
    }

    Err(EngineError::ShellNotFound(
        "set RAVEL_SHELL_BIN or build shell/ (cmake -S shell -B build/shell -G Ninja && cmake --build build/shell)".to_owned(),
    ))
}

fn find_in_ancestors(start: &Path, relative: &Path, max_depth: usize) -> Option<PathBuf> {
    let mut current = if start.is_dir() {
        Some(start)
    } else {
        start.parent()
    };

    for _ in 0..max_depth {
        let dir = current?;
        let candidate = dir.join(relative);
        if is_executable_file(&candidate) {
            return Some(candidate);
        }
        current = dir.parent();
    }
    None
}

fn is_executable_file(path: &Path) -> bool {
    use std::os::unix::fs::PermissionsExt;
    match std::fs::metadata(path) {
        Ok(meta) => meta.is_file() && (meta.permissions().mode() & 0o111 != 0),
        Err(_) => false,
    }
}

fn read_bounded_stream<R: Read>(stream: Option<R>, limit: usize) -> Vec<u8> {
    let Some(reader) = stream else {
        return Vec::new();
    };
    let mut buf = Vec::new();
    let _ = reader.take(limit as u64).read_to_end(&mut buf);
    buf
}

fn parse_json_from_stdout(stdout: &str) -> Option<serde_json::Value> {
    let trimmed = stdout.trim();
    if trimmed.is_empty() {
        return None;
    }
    if let Ok(val) = serde_json::from_str::<serde_json::Value>(trimmed) {
        if val.is_object() {
            return Some(val);
        }
    }
    for line in trimmed.lines().rev() {
        let candidate = line.trim();
        if candidate.starts_with('{') && candidate.ends_with('}') {
            if let Ok(val) = serde_json::from_str::<serde_json::Value>(candidate) {
                if val.is_object() {
                    return Some(val);
                }
            }
        }
    }
    None
}

struct ChildGroupGuard {
    child: Option<Child>,
    pgid: libc::pid_t,
    registry: Arc<ActiveProcessGroups>,
}

impl Drop for ChildGroupGuard {
    fn drop(&mut self) {
        if let Some(ref mut child) = self.child {
            self.registry
                .terminate_child_and_unregister(child, self.pgid);
        }
    }
}

fn terminate_process_group(child: &mut Child, pgid: libc::pid_t) {
    if matches!(child.try_wait(), Ok(Some(_))) {
        return;
    }

    if pgid > 0 {
        // Ask the process group to exit gracefully so Ladybird's ProcessManager
        // can terminate and reap its own WebContent/RequestServer/Compositor helpers.
        // SAFETY: sending SIGTERM to our isolated child process group `pgid`.
        unsafe {
            libc::kill(-pgid, libc::SIGTERM);
        }
    }

    let grace_deadline = Instant::now() + Duration::from_millis(500);
    while Instant::now() < grace_deadline {
        if matches!(child.try_wait(), Ok(Some(_))) {
            return;
        }
        thread::sleep(Duration::from_millis(20));
    }

    if pgid > 0 {
        // SAFETY: force-kill any stubborn process left in our isolated child process group.
        unsafe {
            libc::kill(-pgid, libc::SIGKILL);
        }
    }
    let _ = child.kill();
    let _ = child.wait();
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_json_even_with_leading_diagnostic_lines() {
        let noisy = "some driver warning\n{\"ok\":true,\"url\":\"about:blank\",\"title\":\"\",\"markdown\":\"\"}\n";
        let val = parse_json_from_stdout(noisy).expect("should find trailing JSON");
        assert_eq!(val["ok"], true);
    }

    #[test]
    fn egress_env_points_every_proxy_variable_at_the_filter_and_strips_no_proxy() {
        let mut cmd = Command::new("true");
        cmd.env("NO_PROXY", "localhost,127.0.0.1")
            .env("no_proxy", "*");
        apply_egress_env(&mut cmd, "http://127.0.0.1:4242");
        let envs: Vec<(String, Option<String>)> = cmd
            .get_envs()
            .map(|(k, v)| {
                (
                    k.to_string_lossy().into_owned(),
                    v.map(|v| v.to_string_lossy().into_owned()),
                )
            })
            .collect();
        for name in [
            "http_proxy",
            "https_proxy",
            "HTTP_PROXY",
            "HTTPS_PROXY",
            "all_proxy",
            "ALL_PROXY",
        ] {
            assert!(
                envs.contains(&(name.to_owned(), Some("http://127.0.0.1:4242".to_owned()))),
                "{name} missing: {envs:?}"
            );
        }
        for name in ["NO_PROXY", "no_proxy"] {
            assert!(
                envs.contains(&(name.to_owned(), None)),
                "{name} not removed: {envs:?}"
            );
        }
    }

    fn find_bash() -> Option<PathBuf> {
        env::var_os("PATH").and_then(|paths| {
            env::split_paths(&paths)
                .map(|dir| dir.join("bash"))
                .find(|p| is_executable_file(p))
        })
    }

    fn fake_shell(dir: &Path, body: &str) -> Option<PathBuf> {
        use std::os::unix::fs::PermissionsExt;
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
        assert!(fields["hp"].starts_with("http://127.0.0.1:"), "{fields:?}");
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
        let dir = tempfile::tempdir().expect("tempdir");
        let Some(shell) = fake_shell(
            dir.path(),
            r#"port="${http_proxy##*:}"
exec 3<>"/dev/tcp/127.0.0.1/$port"
printf 'GET http://127.0.0.1:9/ HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n' >&3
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
        let dir = tempfile::tempdir().expect("tempdir");
        let Some(shell) = fake_shell(
            dir.path(),
            r#"port="${http_proxy##*:}"
for target in 'CONNECT 192.168.1.1:443' 'GET http://127.0.0.1:11434/api/tags'; do
  exec 3<>"/dev/tcp/127.0.0.1/$port"
  printf '%s HTTP/1.1\r\nHost: x\r\n\r\n' "$target" >&3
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
}
