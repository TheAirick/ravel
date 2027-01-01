//! RAV-49: network egress filter for headless engine runs.
//!
//! Every headless `ravel-shell` run (anonymous reads, checks, snapshots and Space public-web
//! reads) gets its own short-lived filtering HTTP proxy bound to `127.0.0.1:0`. The pinned
//! Ladybird reads `http_proxy` / `https_proxy` from the environment
//! (`HTTP::ProxyConfiguration::from_environment`) and hands it to RequestServer, which then
//! routes every top-level load, redirect hop (curl never follows redirects itself),
//! subresource, `fetch`/XHR and WebSocket (`CURLOPT_PROXY`) through it, never resolves
//! proxied hostnames locally, and starts the WebRTC helper with `--disable-network`.
//!
//! For each request the proxy:
//! 1. applies the same host rules as [`ravel_ipc::check_public_web_url`],
//! 2. resolves the host exactly once,
//! 3. refuses (`403`) when ANY answer is loopback, private, link-local, CGNAT, multicast,
//!    unspecified or otherwise reserved (IPv4 and IPv6, incl. mapped, NAT64, 6to4, Teredo),
//! 4. connects only to the address it just checked, so DNS rebinding cannot swap in a
//!    private address between the check and the connection.
//!
//! If the proxy cannot start, the engine run is refused (fail closed).

use std::collections::HashMap;
use std::io::{self, Read, Write};
use std::net::{IpAddr, Ipv4Addr, Shutdown, SocketAddr, TcpListener, TcpStream};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, RwLock};
use std::thread::{self, JoinHandle};
use std::time::Duration;

use ravel_ipc::{check_public_web_url, is_public_ip, system_resolve, PublicWebError};

/// Resolves a hostname to addresses (the system resolver in production, a stub in tests).
pub type Resolver = Arc<dyn Fn(&str, u16) -> io::Result<Vec<IpAddr>> + Send + Sync>;

const MAX_HEAD_BYTES: usize = 64 * 1024;
const MAX_CONCURRENT_CONNECTIONS: usize = 128;
const HEAD_TOTAL_DEADLINE: Duration = Duration::from_secs(15);
const CONNECT_TIMEOUT: Duration = Duration::from_secs(10);

/// Debug-build-only escape hatch for end-to-end tests that serve pages from a local
/// listener: `RAVEL_EGRESS_TEST_ALLOW=127.0.0.1:PORT[,...]` lets those exact socket
/// addresses through. Release builds (every packaged binary) ignore it entirely.
pub const TEST_ALLOW_ENV: &str = "RAVEL_EGRESS_TEST_ALLOW";

fn debug_test_allow_list() -> Vec<SocketAddr> {
    #[cfg(debug_assertions)]
    {
        if let Ok(raw) = std::env::var(TEST_ALLOW_ENV) {
            return raw
                .split(',')
                .filter_map(|part| part.trim().parse::<SocketAddr>().ok())
                .collect();
        }
    }
    Vec::new()
}

/// Debug-build-only helper checking whether `host:port` is explicitly listed in
/// `RAVEL_EGRESS_TEST_ALLOW`. Always returns `false` in release builds.
#[must_use]
pub(crate) fn debug_test_allows_authority(host: &str, port: u16) -> bool {
    #[cfg(debug_assertions)]
    {
        if let Ok(ip) = host
            .trim_start_matches('[')
            .trim_end_matches(']')
            .parse::<IpAddr>()
        {
            return debug_test_allow_list().contains(&SocketAddr::new(ip, port));
        }
    }
    #[cfg(not(debug_assertions))]
    let _ = (host, port);
    false
}

/// What the proxy lets through.
#[derive(Clone)]
pub struct EgressPolicy {
    resolver: Resolver,
    interactive_host: Option<String>,
    /// Exact socket addresses treated as public (tests only; empty in release builds).
    test_allow: Vec<SocketAddr>,
}

impl std::fmt::Debug for EgressPolicy {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("EgressPolicy")
            .field("test_allow", &self.test_allow)
            .finish_non_exhaustive()
    }
}

impl Default for EgressPolicy {
    fn default() -> Self {
        Self::public_only()
    }
}

impl EgressPolicy {
    /// Production policy: system resolver, public addresses only.
    #[must_use]
    pub fn public_only() -> Self {
        Self {
            resolver: Arc::new(system_resolve),
            test_allow: debug_test_allow_list(),
            interactive_host: None,
        }
    }

    /// Public-only policy with an injected resolver (tests: rebinding stubs).
    #[must_use]
    pub fn with_resolver(resolver: Resolver) -> Self {
        Self {
            resolver,
            test_allow: Vec::new(),
            interactive_host: None,
        }
    }

    /// Isolated public hydration may contact only its approved HTTPS site.
    pub(crate) fn interactive(host: String) -> Self {
        Self {
            interactive_host: Some(host),
            ..Self::with_resolver(Arc::new(system_resolve))
        }
    }

    /// Test hook: also treat these exact socket addresses as public.
    #[cfg(test)]
    #[must_use]
    pub fn allowing_for_tests(mut self, addrs: &[SocketAddr]) -> Self {
        self.test_allow.extend_from_slice(addrs);
        self
    }

    fn test_allows(&self, addr: SocketAddr) -> bool {
        self.test_allow.contains(&addr)
    }

    /// Checks a target and returns the exact addresses the proxy may connect to.
    ///
    /// `host` may be a bracketed IPv6 literal; it is checked with the public-web URL rules,
    /// resolved ONCE, and refused if any answer is not public.
    pub fn vet(&self, host: &str, port: u16) -> Result<Vec<SocketAddr>, PublicWebError> {
        if port == 0 {
            return Err(PublicWebError::InvalidUrl(
                "port 0 is not allowed".to_owned(),
            ));
        }
        // Test hook first: an exact allowed loopback listener (never in release builds).
        if let Ok(ip) = host
            .trim_start_matches('[')
            .trim_end_matches(']')
            .parse::<IpAddr>()
        {
            let sa = SocketAddr::new(ip, port);
            if self.test_allows(sa) {
                return Ok(vec![sa]);
            }
        }
        let target = check_public_web_url(&format!("http://{host}:{port}/"))?;
        let addrs: Vec<IpAddr> = if let Ok(v4) = target.host.parse::<Ipv4Addr>() {
            vec![IpAddr::V4(v4)]
        } else {
            (self.resolver)(&target.host, port).map_err(|err| {
                PublicWebError::Unresolvable(format!("could not resolve '{}': {err}", target.host))
            })?
        };
        if addrs.is_empty() {
            return Err(PublicWebError::Unresolvable(format!(
                "could not resolve '{}'",
                target.host
            )));
        }
        let mut vetted = Vec::with_capacity(addrs.len());
        for ip in addrs {
            let sa = SocketAddr::new(ip, port);
            if !is_public_ip(ip) && !self.test_allows(sa) {
                return Err(PublicWebError::NotPublic(format!(
                    "'{}' resolves to {ip}, a local, private or reserved address; public web access only reaches public sites",
                    target.host
                )));
            }
            vetted.push(sa);
        }
        Ok(vetted)
    }

    /// Full URL check for a read that is about to start (same rules as the proxy).
    pub fn vet_url(&self, url: &str) -> Result<(), PublicWebError> {
        let (host, port) = authority_of(url).ok_or_else(|| {
            PublicWebError::InvalidUrl(
                "public web access only opens http:// and https:// URLs (file:, ravel: and other schemes are blocked)"
                    .to_owned(),
            )
        })?;
        // Syntactic checks on the full URL (userinfo, schemes, ...) unless a test hook allows it.
        let allowed_by_test = host
            .trim_start_matches('[')
            .trim_end_matches(']')
            .parse::<IpAddr>()
            .is_ok_and(|ip| self.test_allows(SocketAddr::new(ip, port)));
        if !allowed_by_test {
            check_public_web_url(url)?;
        }
        self.vet(&host, port).map(|_| ())
    }
}

/// One request the proxy refused.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BlockedEgress {
    /// Lowercase host as requested (brackets stripped for IPv6).
    pub host: String,
    pub port: u16,
    /// `not_public`, `invalid_url` or `dns_failed`.
    pub reason: &'static str,
    pub message: String,
}

impl BlockedEgress {
    /// `host:port`, with IPv6 hosts bracketed (`[::1]:80`).
    #[must_use]
    pub fn target(&self) -> String {
        if self.host.contains(':') {
            format!("[{}]:{}", self.host, self.port)
        } else {
            format!("{}:{}", self.host, self.port)
        }
    }
}

/// At most this many distinct refused targets are kept per run (a hostile page can fire
/// thousands of requests); every refusal is still counted.
pub const MAX_RECORDED_BLOCKS: usize = 50;
/// The most recent distinct refusals are also kept here, outside the cap, so a page that
/// floods the filter and then sends its top-level navigation somewhere private is still
/// reported as blocked.
pub const MAX_RECENT_BLOCKS: usize = 16;
/// At most this many targets are named in the stderr summary line.
pub const MAX_LOGGED_BLOCKS: usize = 10;
const MAX_LOGGED_HOST_LEN: usize = 253;

/// What a proxy saw during one engine run.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct EgressReport {
    /// Distinct refused targets (host, port, reason), first refusal first, capped at
    /// [`MAX_RECORDED_BLOCKS`]. The page's first request is always among them.
    pub blocked: Vec<BlockedEgress>,
    /// The last [`MAX_RECENT_BLOCKS`] distinct refusals, newest last, kept even past the cap.
    pub recent: Vec<BlockedEgress>,
    /// Every refusal, including repeats and those past the cap.
    pub refused_total: u32,
    /// Refusals by policy (not counting DNS failures).
    pub policy_refused_total: u32,
    pub allowed: u32,
}

/// Lowercase, brackets stripped, control and non-ASCII characters replaced, length capped,
/// so a raw request-line host can never put control characters into logs.
fn sanitize_logged_host(host: &str) -> String {
    host.trim_start_matches('[')
        .trim_end_matches(']')
        .chars()
        .take(MAX_LOGGED_HOST_LEN)
        .map(|c| {
            if c.is_ascii_graphic() {
                c.to_ascii_lowercase()
            } else {
                '?'
            }
        })
        .collect()
}

impl EgressReport {
    /// Counts one refusal and remembers its target if it is new and there is room.
    pub fn record_refusal(&mut self, host: &str, port: u16, reason: &'static str, message: &str) {
        self.refused_total = self.refused_total.saturating_add(1);
        if reason != "dns_failed" {
            self.policy_refused_total = self.policy_refused_total.saturating_add(1);
        }
        let entry = BlockedEgress {
            host: sanitize_logged_host(host),
            port,
            reason,
            message: message.to_owned(),
        };
        let same = |b: &BlockedEgress| {
            b.port == entry.port && b.reason == entry.reason && b.host == entry.host
        };
        if let Some(pos) = self.recent.iter().position(same) {
            self.recent.remove(pos);
        } else if self.recent.len() >= MAX_RECENT_BLOCKS {
            self.recent.remove(0);
        }
        self.recent.push(entry.clone());
        if self.blocked.len() < MAX_RECORDED_BLOCKS && !self.blocked.iter().any(same) {
            self.blocked.push(entry);
        }
    }

    /// One bounded stderr line naming up to [`MAX_LOGGED_BLOCKS`] targets, or `None` when
    /// nothing was refused.
    #[must_use]
    pub fn refusal_summary(&self) -> Option<String> {
        if self.refused_total == 0 {
            return None;
        }
        let mut list: Vec<String> = self
            .blocked
            .iter()
            .take(MAX_LOGGED_BLOCKS)
            .map(|b| format!("{} ({})", b.target(), b.reason))
            .collect();
        let unnamed = self.blocked.len().saturating_sub(MAX_LOGGED_BLOCKS);
        if self.blocked.len() >= MAX_RECORDED_BLOCKS {
            list.push(format!("and at least {unnamed} other target(s)"));
        } else if unnamed > 0 {
            list.push(format!("and {unnamed} other target(s)"));
        }
        Some(format!(
            "ravel: network filter refused {} request(s) from the headless engine: {}",
            self.refused_total,
            list.join(", ")
        ))
    }

    /// The policy refusal (not a mere DNS failure) that matches `url`'s host and port, if any.
    #[must_use]
    pub fn blocked_for_url(&self, url: &str) -> Option<&BlockedEgress> {
        let (host, port) = authority_of(url)?;
        let host = host
            .trim_start_matches('[')
            .trim_end_matches(']')
            .to_ascii_lowercase();
        self.blocked
            .iter()
            .chain(self.recent.iter().rev())
            .find(|b| b.reason != "dns_failed" && b.port == port && b.host == host)
    }

    /// Number of requests refused by policy (not counting DNS failures).
    #[must_use]
    pub fn policy_blocked_count(&self) -> u32 {
        self.policy_refused_total
    }
}

/// Lenient `(host, port)` extraction for http(s)/ws(s) URLs; `None` for anything else.
#[must_use]
pub fn authority_of(url: &str) -> Option<(String, u16)> {
    let trimmed = url.trim();
    let (scheme, rest) = trimmed.split_once("://")?;
    let default_port = match scheme.to_ascii_lowercase().as_str() {
        "http" | "ws" => 80,
        "https" | "wss" => 443,
        _ => return None,
    };
    let authority_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    let authority = authority.rsplit_once('@').map_or(authority, |(_, h)| h);
    split_host_port(authority, default_port)
}

/// Splits `host[:port]` / `[v6][:port]`.
fn split_host_port(authority: &str, default_port: u16) -> Option<(String, u16)> {
    if authority.is_empty() {
        return None;
    }
    if let Some(stripped) = authority.strip_prefix('[') {
        let (v6, after) = stripped.split_once(']')?;
        let port = match after.strip_prefix(':') {
            Some(p) => p.parse().ok()?,
            None if after.is_empty() => default_port,
            None => return None,
        };
        return Some((format!("[{}]", v6.to_ascii_lowercase()), port));
    }
    match authority.rsplit_once(':') {
        Some((h, p)) if !h.contains(':') => Some((h.to_ascii_lowercase(), p.parse().ok()?)),
        Some(_) => None,
        None => Some((authority.to_ascii_lowercase(), default_port)),
    }
}

struct Shared {
    credentials: String,
    authorization: String,
    report: Mutex<EgressReport>,
    conns: Mutex<HashMap<u64, TcpStream>>,
    connecting: RwLock<()>,
    next_id: AtomicU64,
    active: AtomicUsize,
    shutdown: AtomicBool,
}

// Remove the shutdown handle on every exit, including a failed thread spawn.
struct TrackedStream {
    shared: Arc<Shared>,
    id: u64,
}

impl Drop for TrackedStream {
    fn drop(&mut self) {
        self.shared
            .conns
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .remove(&self.id);
    }
}

impl Shared {
    fn record_block(&self, host: &str, port: u16, err: &PublicWebError) {
        let mut report = self
            .report
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if !self.shutdown.load(Ordering::SeqCst) {
            report.record_refusal(host, port, err.reason(), err.message());
        }
    }

    fn record_allowed(&self) {
        let mut report = self
            .report
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if !self.shutdown.load(Ordering::SeqCst) {
            report.allowed = report.allowed.saturating_add(1);
        }
    }

    fn track(self: &Arc<Self>, stream: &TcpStream) -> Option<TrackedStream> {
        let mut conns = self
            .conns
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        // Check under the drain lock so a late registration cannot escape shutdown.
        if self.shutdown.load(Ordering::SeqCst) {
            let _ = stream.shutdown(Shutdown::Both);
            return None;
        }
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        conns.insert(id, stream.try_clone().ok()?);
        Some(TrackedStream {
            shared: Arc::clone(self),
            id,
        })
    }
}

/// A running egress filter. Stops (and cuts every open connection) on [`EgressProxy::stop`] or drop.
pub struct EgressProxy {
    addr: SocketAddr,
    shared: Arc<Shared>,
    accept_thread: Option<JoinHandle<()>>,
}

impl std::fmt::Debug for EgressProxy {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("EgressProxy")
            .field("addr", &self.addr)
            .finish_non_exhaustive()
    }
}

impl EgressProxy {
    /// Binds `127.0.0.1:0` and starts filtering with `policy`.
    pub fn start(policy: EgressPolicy) -> io::Result<Self> {
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
        let addr = listener.local_addr()?;
        use base64::Engine;
        let mut nonce = [0u8; 16];
        getrandom::fill(&mut nonce)
            .map_err(|_| io::Error::other("proxy randomness unavailable"))?;
        let credentials = format!("ravel:{:032x}", u128::from_le_bytes(nonce));
        let authorization = format!(
            "Basic {}",
            base64::engine::general_purpose::STANDARD.encode(&credentials)
        );
        let shared = Arc::new(Shared {
            credentials,
            authorization,
            report: Mutex::new(EgressReport::default()),
            conns: Mutex::new(HashMap::new()),
            connecting: RwLock::new(()),
            next_id: AtomicU64::new(1),
            active: AtomicUsize::new(0),
            shutdown: AtomicBool::new(false),
        });
        let accept_shared = Arc::clone(&shared);
        let policy = Arc::new(policy);
        let accept_thread = thread::Builder::new()
            .name("ravel-egress-accept".to_owned())
            .spawn(move || accept_loop(&listener, &policy, &accept_shared))?;
        Ok(Self {
            addr,
            shared,
            accept_thread: Some(accept_thread),
        })
    }

    /// `http://127.0.0.1:<port>` for `http_proxy` / `https_proxy`.
    #[must_use]
    pub fn proxy_url(&self) -> String {
        format!("http://{}@{}", self.shared.credentials, self.addr)
    }

    #[must_use]
    pub fn local_addr(&self) -> SocketAddr {
        self.addr
    }

    /// A snapshot of what has been refused and allowed so far.
    #[must_use]
    pub fn report(&self) -> EgressReport {
        self.shared
            .report
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .clone()
    }

    /// Stops accepting, cuts every open tunnel and returns the final report.
    pub fn stop(mut self) -> EgressReport {
        self.shutdown_now();
        self.report()
    }

    fn shutdown_now(&mut self) {
        if self.shared.shutdown.swap(true, Ordering::SeqCst) {
            return;
        }
        // Wake the blocking accept().
        let _ = TcpStream::connect_timeout(&self.addr, Duration::from_millis(200));
        if let Some(handle) = self.accept_thread.take() {
            let _ = handle.join();
        }
        let conns = std::mem::take(
            &mut *self
                .shared
                .conns
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner),
        );
        for s in conns.into_values() {
            let _ = s.shutdown(Shutdown::Both);
        }
        // Wait only for connect attempts already in flight, never DNS or client input.
        // Each attempt registers its socket or closes it before releasing its read lock.
        drop(
            self.shared
                .connecting
                .write()
                .unwrap_or_else(std::sync::PoisonError::into_inner),
        );
    }
}

impl Drop for EgressProxy {
    fn drop(&mut self) {
        self.shutdown_now();
    }
}

fn accept_loop(listener: &TcpListener, policy: &Arc<EgressPolicy>, shared: &Arc<Shared>) {
    for incoming in listener.incoming() {
        if shared.shutdown.load(Ordering::SeqCst) {
            break;
        }
        let Ok(stream) = incoming else {
            continue;
        };
        if shared.active.fetch_add(1, Ordering::SeqCst) >= MAX_CONCURRENT_CONNECTIONS {
            shared.active.fetch_sub(1, Ordering::SeqCst);
            let mut s = stream;
            let _ = s.write_all(
                b"HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
            );
            continue;
        }
        let Some(client_guard) = shared.track(&stream) else {
            shared.active.fetch_sub(1, Ordering::SeqCst);
            continue;
        };
        let policy = Arc::clone(policy);
        let spawned = thread::Builder::new()
            .name("ravel-egress-conn".to_owned())
            .spawn(move || {
                handle_client(stream, &policy, &client_guard.shared);
                client_guard.shared.active.fetch_sub(1, Ordering::SeqCst);
            });
        if spawned.is_err() {
            shared.active.fetch_sub(1, Ordering::SeqCst);
        }
    }
}

/// Reads the request head (up to and including the blank line). Returns `(head, leftover)`.
fn read_head(stream: &mut TcpStream) -> io::Result<(Vec<u8>, Vec<u8>)> {
    read_head_until(stream, std::time::Instant::now() + HEAD_TOTAL_DEADLINE)
}

fn read_head_until(
    stream: &mut TcpStream,
    deadline: std::time::Instant,
) -> io::Result<(Vec<u8>, Vec<u8>)> {
    let mut buf = Vec::with_capacity(4096);
    let mut chunk = [0u8; 4096];
    loop {
        let remaining = deadline
            .checked_duration_since(std::time::Instant::now())
            .ok_or(io::ErrorKind::TimedOut)?;
        stream.set_read_timeout(Some(remaining))?;
        let n = stream.read(&mut chunk)?;
        if n == 0 {
            return Err(io::Error::new(
                io::ErrorKind::UnexpectedEof,
                "client closed before sending a request",
            ));
        }
        buf.extend_from_slice(&chunk[..n]);
        if let Some(pos) = find_subslice(&buf, b"\r\n\r\n") {
            if pos + 4 > MAX_HEAD_BYTES {
                return Err(io::ErrorKind::InvalidData.into());
            }
            let leftover = buf.split_off(pos + 4);
            return Ok((buf, leftover));
        }
        if buf.len() > MAX_HEAD_BYTES {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "request head too large",
            ));
        }
    }
}

fn find_subslice(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack.windows(needle.len()).position(|w| w == needle)
}

fn respond(stream: &mut TcpStream, status: &str, body: &str, blocked_reason: Option<&str>) {
    let mut head = format!(
        "HTTP/1.1 {status}\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\nCache-Control: no-store\r\n",
        body.len()
    );
    if let Some(reason) = blocked_reason {
        head.push_str(&format!("X-Ravel-Blocked: {reason}\r\n"));
    }
    head.push_str("\r\n");
    let _ = stream.write_all(head.as_bytes());
    let _ = stream.write_all(body.as_bytes());
    let _ = stream.flush();
}

enum Target {
    Connect {
        host: String,
        port: u16,
    },
    Forward {
        host: String,
        port: u16,
        method: String,
        path: String,
        version: String,
    },
}

fn parse_target(request_line: &str) -> Option<Target> {
    let mut parts = request_line.split(' ');
    let method = parts.next()?;
    let target = parts.next()?;
    let version = parts.next()?;
    if parts.next().is_some() || !version.starts_with("HTTP/1.") || method.is_empty() {
        return None;
    }
    if method.eq_ignore_ascii_case("CONNECT") {
        let (host, port) = split_host_port(target, 0)?;
        if port == 0 {
            return None;
        }
        return Some(Target::Connect { host, port });
    }
    let (scheme, rest) = target.split_once("://")?;
    let default_port = match scheme.to_ascii_lowercase().as_str() {
        "http" | "ws" => 80,
        _ => return None,
    };
    let authority_end = rest.find(['/', '?']).unwrap_or(rest.len());
    let authority = &rest[..authority_end];
    if authority.contains('@') {
        return None;
    }
    let (host, port) = split_host_port(authority, default_port)?;
    let path = &rest[authority_end..];
    let path = if path.is_empty() {
        "/".to_owned()
    } else if path.starts_with('?') {
        format!("/{path}")
    } else {
        path.to_owned()
    };
    Some(Target::Forward {
        host,
        port,
        method: method.to_owned(),
        path,
        version: version.to_owned(),
    })
}

fn forward_host_header(host: &str, port: u16) -> String {
    if port == 80 {
        format!("Host: {host}")
    } else {
        format!("Host: {host}:{port}")
    }
}

fn handle_client(mut client: TcpStream, policy: &EgressPolicy, shared: &Arc<Shared>) {
    if shared.shutdown.load(Ordering::SeqCst) {
        return;
    }

    let Ok((head, leftover)) = read_head(&mut client) else {
        return;
    };
    if shared.shutdown.load(Ordering::SeqCst) {
        return;
    }
    let Ok(head_text) = std::str::from_utf8(&head) else {
        return;
    };
    if head_text
        .split("\r\n")
        .any(|l| l.contains(['\r', '\n', '\0']))
    {
        respond(&mut client, "400 Bad Request", "Invalid line ending", None);
        return;
    }
    let mut lines = head_text.split("\r\n");
    let request_line = lines.next().unwrap_or_default().to_owned();
    let Some(target) = parse_target(&request_line) else {
        respond(
            &mut client,
            "400 Bad Request",
            "Ravel egress filter: unsupported proxy request\n",
            None,
        );
        return;
    };
    let (host, port) = match &target {
        Target::Connect { host, port } | Target::Forward { host, port, .. } => {
            (host.clone(), *port)
        }
    };

    let mut authenticated = false;
    let mut content_length = None;
    let mut headers = Vec::new();
    let mut ws_key = false;
    let mut ws_upgrade = false;
    let mut ws_connection = false;
    for line in lines.filter(|s| !s.is_empty()) {
        let Some((name, value)) = line.split_once(':') else {
            return;
        };
        if name.is_empty()
            || !name
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
        {
            return;
        }
        let value = value.trim();
        match name.to_ascii_lowercase().as_str() {
            "proxy-authorization" => {
                if authenticated {
                    return;
                }
                authenticated = value == shared.authorization;
            }
            "proxy-connection" | "keep-alive" | "host" => (),
            "connection" => {
                ws_connection = value
                    .split(',')
                    .any(|v| v.trim().eq_ignore_ascii_case("upgrade"))
            }
            "upgrade" if value.eq_ignore_ascii_case("websocket") && !ws_upgrade => {
                ws_upgrade = true
            }
            "upgrade" => {
                respond(&mut client, "400 Bad Request", "Unsupported upgrade", None);
                return;
            }
            "transfer-encoding" => {
                respond(&mut client, "400 Bad Request", "Unsupported framing", None);
                return;
            }
            "content-length" => {
                if content_length.is_some() || !value.bytes().all(|b| b.is_ascii_digit()) {
                    return;
                }
                let Ok(n) = value.parse::<u64>() else { return };
                content_length = Some(n);
                headers.push(format!("Content-Length: {n}"));
            }
            _ => {
                if name.eq_ignore_ascii_case("sec-websocket-key") {
                    use base64::Engine;
                    ws_key = base64::engine::general_purpose::STANDARD
                        .decode(value)
                        .is_ok_and(|k| k.len() == 16);
                }
                headers.push(line.to_owned());
            }
        }
    }
    if !authenticated {
        let _ = client.write_all(b"HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"Ravel\"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    if (ws_upgrade || ws_connection)
        && !(ws_upgrade
            && ws_connection
            && ws_key
            && content_length.is_none()
            && matches!(&target, Target::Forward { method, .. } if method == "GET"))
    {
        respond(
            &mut client,
            "400 Bad Request",
            "Invalid WebSocket upgrade",
            None,
        );
        return;
    }
    if let Some(site) = &policy.interactive_host {
        if !matches!(target, Target::Connect { .. })
            || port != 443
            || !host.eq_ignore_ascii_case(site)
        {
            respond(&mut client, "403 Forbidden", "Request refused", None);
            return;
        }
    }
    // Resolve ONCE and keep the vetted addresses: we only ever connect to these.
    let vetted = match policy.vet(&host, port) {
        Ok(v) => v,
        Err(err) => {
            shared.record_block(&host, port, &err);
            respond(
                &mut client,
                "403 Forbidden",
                &format!("Ravel blocked this request: {}\n", err.message()),
                Some(err.reason()),
            );
            return;
        }
    };

    if matches!(target, Target::Connect { .. })
        && port != 443
        && !(cfg!(test) && vetted.iter().all(|a| policy.test_allows(*a)))
    {
        respond(
            &mut client,
            "403 Forbidden",
            "Only HTTPS tunnels are allowed",
            None,
        );
        return;
    }
    let mut upstream = None;
    for addr in &vetted {
        let _connecting = shared
            .connecting
            .read()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if shared.shutdown.load(Ordering::SeqCst) {
            return;
        }
        if let Ok(s) = TcpStream::connect_timeout(addr, CONNECT_TIMEOUT) {
            let Some(guard) = shared.track(&s) else {
                return;
            };
            upstream = Some((s, guard));
            break;
        }
    }
    let Some((mut upstream, _upstream_guard)) = upstream else {
        respond(
            &mut client,
            "502 Bad Gateway",
            "Ravel egress filter: could not connect\n",
            None,
        );
        return;
    };
    shared.record_allowed();
    let _ = client.set_read_timeout(None);

    match target {
        Target::Connect { .. } => {
            if client
                .write_all(b"HTTP/1.1 200 Connection Established\r\n\r\n")
                .is_err()
            {
                return;
            }
            if !leftover.is_empty() && upstream.write_all(&leftover).is_err() {
                return;
            }
        }
        Target::Forward {
            method,
            path,
            version,
            ..
        } => {
            let upgrade = method == "GET"
                && ws_upgrade
                && ws_connection
                && ws_key
                && content_length.is_none();
            headers.push(forward_host_header(&host, port));
            if upgrade {
                headers.push("Connection: Upgrade".into());
                headers.push("Upgrade: websocket".into());
            } else {
                headers.push("Connection: close".into());
            }
            let mut out = format!("{method} {path} {version}\r\n");
            for h in headers {
                out.push_str(&h);
                out.push_str("\r\n");
            }
            out.push_str("\r\n");
            if !upgrade {
                // Limit the body to this request, even if the client pipelines more bytes.
                let _ = client.set_read_timeout(Some(HEAD_TOTAL_DEADLINE));
                if upstream.write_all(out.as_bytes()).is_ok()
                    && io::copy(
                        &mut leftover
                            .as_slice()
                            .chain(&mut client)
                            .take(content_length.unwrap_or(0)),
                        &mut upstream,
                    )
                    .is_ok()
                {
                    let _ = io::copy(&mut upstream, &mut client);
                }
                return;
            }
            // No tunnelling until the vetted upstream has agreed to switch protocols.
            if !leftover.is_empty() || upstream.write_all(out.as_bytes()).is_err() {
                return;
            }
            let Ok((reply, data)) = read_head(&mut upstream) else {
                return;
            };
            if !(reply.starts_with(b"HTTP/1.1 101 ")
                && client.write_all(&reply).is_ok()
                && client.write_all(&data).is_ok())
            {
                return;
            }
        }
    }

    splice(client, upstream);
}

fn splice(client: TcpStream, upstream: TcpStream) {
    let (Ok(client_r), Ok(upstream_w)) = (client.try_clone(), upstream.try_clone()) else {
        return;
    };
    let up = thread::Builder::new()
        .name("ravel-egress-up".to_owned())
        .spawn(move || {
            let mut r = client_r;
            let mut w = upstream_w;
            let _ = io::copy(&mut r, &mut w);
            let _ = w.shutdown(Shutdown::Write);
        });
    let mut r = upstream;
    let mut w = client;
    let _ = io::copy(&mut r, &mut w);
    let _ = w.shutdown(Shutdown::Write);
    if let Ok(handle) = up {
        let _ = handle.join();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::BufRead;
    use std::sync::atomic::AtomicU32;

    fn stub(addrs: &'static [&'static str]) -> Resolver {
        Arc::new(move |_: &str, _: u16| Ok(addrs.iter().map(|a| a.parse().expect("ip")).collect()))
    }

    #[test]
    fn partial_headers_cannot_extend_the_total_deadline() {
        assert_eq!(HEAD_TOTAL_DEADLINE, Duration::from_secs(15));
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let mut sender = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        let (mut reader, _) = listener.accept().unwrap();
        sender.write_all(b"GET / HTTP/1.1\r\n").unwrap();
        let start = std::time::Instant::now();
        let deadline = start + Duration::from_millis(100);
        let err = read_head_until(&mut reader, deadline).unwrap_err();
        assert!(matches!(
            err.kind(),
            io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
        ));
        assert!(start.elapsed() < Duration::from_secs(2));
    }

    #[test]
    fn stop_closes_pending_client_and_prevents_connect_after_dns() {
        use std::sync::mpsc::{channel, RecvTimeoutError};

        let upstream = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let addr = upstream.local_addr().unwrap();
        let (resolving, started) = channel();
        let (release, resume) = channel();
        let resume = Mutex::new(resume);
        let timeout = Duration::from_secs(5);
        let resolver: Resolver = Arc::new(move |_, _| {
            resolving.send(()).unwrap();
            resume.lock().unwrap().recv_timeout(timeout).unwrap();
            Ok(vec![addr.ip()])
        });
        let policy = EgressPolicy::with_resolver(resolver).allowing_for_tests(&[addr]);
        let proxy = EgressProxy::start(policy).unwrap();
        let mut client = TcpStream::connect(proxy.local_addr()).unwrap();
        client.set_read_timeout(Some(timeout)).unwrap();
        write!(
            client,
            "CONNECT example.com:{} HTTP/1.1\r\nProxy-Authorization: {auth}\r\n\r\n",
            addr.port(),
            auth = proxy.shared.authorization
        )
        .unwrap();
        started.recv_timeout(timeout).expect("resolver started");

        let shared = Arc::clone(&proxy.shared);
        assert_eq!(proxy.stop().allowed, 0);
        assert_eq!(client.read(&mut [0]).expect("client closed during DNS"), 0);
        release.send(()).unwrap();
        // The last reference to the resolver drops when the handler exits.
        assert_eq!(
            started.recv_timeout(timeout),
            Err(RecvTimeoutError::Disconnected)
        );
        upstream.set_nonblocking(true).unwrap();
        assert_eq!(
            upstream.accept().unwrap_err().kind(),
            io::ErrorKind::WouldBlock
        );
        assert_eq!(shared.report.lock().unwrap().allowed, 0);
        assert!(shared.conns.lock().unwrap().is_empty());
    }

    #[test]
    fn tracking_after_stop_closes_the_socket_and_refuses_registration() {
        let proxy = EgressProxy::start(EgressPolicy::with_resolver(stub(&[]))).unwrap();
        let shared = Arc::clone(&proxy.shared);
        proxy.stop();
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let stream = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        let (mut peer, _) = listener.accept().unwrap();
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        assert!(shared.track(&stream).is_none());
        assert!(shared.conns.lock().unwrap().is_empty());
        assert_eq!(peer.read(&mut [0]).expect("closed"), 0);
    }

    /// A local "upstream" that counts connections and answers every request with `body`.
    fn listener(body: &'static str) -> (SocketAddr, Arc<AtomicU32>) {
        listener_at("127.0.0.1:0".parse().expect("addr"), body)
    }

    fn listener_at(bind: SocketAddr, body: &'static str) -> (SocketAddr, Arc<AtomicU32>) {
        let l = TcpListener::bind(bind).expect("bind");
        let addr = l.local_addr().expect("addr");
        let hits = Arc::new(AtomicU32::new(0));
        let h = Arc::clone(&hits);
        thread::spawn(move || {
            for s in l.incoming() {
                let Ok(mut s) = s else { continue };
                h.fetch_add(1, Ordering::SeqCst);
                thread::spawn(move || {
                    let mut reader = io::BufReader::new(s.try_clone().expect("clone"));
                    let mut line = String::new();
                    let mut first = String::new();
                    loop {
                        line.clear();
                        if reader.read_line(&mut line).unwrap_or(0) == 0 || line == "\r\n" {
                            break;
                        }
                        if first.is_empty() {
                            first = line.clone();
                        }
                    }
                    let reply = format!("{body} {}", first.trim());
                    let _ = write!(
                        s,
                        "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{reply}",
                        reply.len()
                    );
                });
            }
        });
        (addr, hits)
    }

    fn send(proxy: &EgressProxy, raw: &str) -> String {
        let mut s = TcpStream::connect(proxy.local_addr()).expect("connect proxy");
        s.set_read_timeout(Some(Duration::from_secs(10)))
            .expect("timeout");
        let raw = raw.replacen(
            "\r\n",
            &format!(
                "\r\nProxy-Authorization: {}\r\n",
                proxy.shared.authorization
            ),
            1,
        );
        s.write_all(raw.as_bytes()).expect("write");
        let mut out = String::new();
        let _ = s.read_to_string(&mut out);
        out
    }

    /// Every loopback/private target, given as a literal, by name, or via DNS, is refused
    /// with 403 and the upstream listener never sees a connection.
    #[test]
    fn refuses_private_targets_without_connecting() {
        let (upstream, hits) = listener("SECRET");
        let port = upstream.port();
        let resolver = stub(&["127.0.0.1"]);
        let proxy = EgressProxy::start(EgressPolicy::with_resolver(resolver)).expect("start");
        for req in [
            format!("CONNECT 127.0.0.1:{port} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n\r\n"),
            "CONNECT localhost:443 HTTP/1.1\r\nHost: localhost:443\r\n\r\n".to_owned(),
            format!("CONNECT loopback.example.com:{port} HTTP/1.1\r\n\r\n"),
            format!("CONNECT [::1]:{port} HTTP/1.1\r\n\r\n"),
            "GET http://10.0.0.1/ HTTP/1.1\r\nHost: 10.0.0.1\r\n\r\n".to_owned(),
            format!("GET http://127.0.0.1:{port}/ HTTP/1.1\r\nHost: x\r\n\r\n"),
            format!("GET http://2130706433:{port}/ HTTP/1.1\r\nHost: x\r\n\r\n"),
            "GET http://192.168.1.1/admin HTTP/1.1\r\nHost: 192.168.1.1\r\n\r\n".to_owned(),
            "GET http://169.254.169.254/latest/meta-data/ HTTP/1.1\r\n\r\n".to_owned(),
            "GET ws://10.0.0.2/socket HTTP/1.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\n\r\n"
                .to_owned(),
            "CONNECT [::ffff:127.0.0.1]:443 HTTP/1.1\r\n\r\n".to_owned(),
            "CONNECT 100.64.0.1:443 HTTP/1.1\r\n\r\n".to_owned(),
            "CONNECT 224.0.0.1:443 HTTP/1.1\r\n\r\n".to_owned(),
            "CONNECT 0.0.0.0:443 HTTP/1.1\r\n\r\n".to_owned(),
            "CONNECT printer.local:631 HTTP/1.1\r\n\r\n".to_owned(),
        ] {
            let resp = send(&proxy, &req);
            assert!(
                resp.starts_with("HTTP/1.1 403") || resp.starts_with("HTTP/1.1 400"),
                "{req:?} -> {resp:?}"
            );
        }
        let report = proxy.stop();
        assert!(report.refused_total >= 14, "{report:?}");
        assert!(
            report.blocked.len() >= 13,
            "distinct targets kept: {report:?}"
        );
        assert_eq!(report.allowed, 0);
        assert_eq!(
            hits.load(Ordering::SeqCst),
            0,
            "no socket may reach the private upstream"
        );
    }

    #[test]
    fn forward_host_omits_only_the_default_port() {
        assert_eq!(forward_host_header("example.com", 80), "Host: example.com");
        assert_eq!(
            forward_host_header("example.com", 8080),
            "Host: example.com:8080"
        );
    }

    /// A public target (test hook: the local listener stands in for a public address)
    /// goes through, both as CONNECT and as absolute-form GET.
    #[test]
    fn allows_public_targets_and_connects_only_to_the_vetted_address() {
        let (upstream, hits) = listener("PUBLIC");
        let resolver = stub(&["127.0.0.1"]);
        let policy = EgressPolicy::with_resolver(resolver).allowing_for_tests(&[upstream]);
        let proxy = EgressProxy::start(policy).expect("start");

        let resp = send(
            &proxy,
            &format!(
                "GET http://example.com:{}/page?q=1 HTTP/1.1\r\nHost: example.com\r\nProxy-Connection: keep-alive\r\n\r\n",
                upstream.port()
            ),
        );
        assert!(resp.contains("PUBLIC GET /page?q=1 HTTP/1.1"), "{resp}");

        let mut s = TcpStream::connect(proxy.local_addr()).expect("connect");
        s.set_read_timeout(Some(Duration::from_secs(10)))
            .expect("timeout");
        write!(
            s,
            "CONNECT example.com:{} HTTP/1.1\r\nProxy-Authorization: {auth}\r\n\r\n",
            upstream.port(),
            auth = proxy.shared.authorization
        )
        .expect("write");
        let mut buf = [0u8; 64];
        let n = s.read(&mut buf).expect("read");
        assert!(String::from_utf8_lossy(&buf[..n]).starts_with("HTTP/1.1 200"));
        s.write_all(b"GET /tunnel HTTP/1.1\r\nHost: example.com\r\n\r\n")
            .expect("write");
        let mut out = String::new();
        let _ = s.read_to_string(&mut out);
        assert!(out.contains("PUBLIC GET /tunnel"), "{out}");

        let report = proxy.stop();
        assert_eq!(report.allowed, 2);
        assert!(report.blocked.is_empty());
        assert_eq!(hits.load(Ordering::SeqCst), 2);
    }

    /// DNS rebinding: the same name and port first answers with a "public" address and then
    /// with a private one (127.0.0.2). The proxy resolves once per request and connects to
    /// exactly the address it checked, so the rebound request is refused and the private
    /// listener never sees a connection.
    #[test]
    fn dns_rebinding_cannot_swap_in_a_private_address() {
        let (public_upstream, public_hits) = listener("PUBLIC");
        let port = public_upstream.port();
        let private_bind: SocketAddr = format!("127.0.0.2:{port}").parse().expect("addr");
        let (private_upstream, private_hits) = listener_at(private_bind, "PRIVATE");
        let calls = Arc::new(AtomicU32::new(0));
        let c = Arc::clone(&calls);
        let resolver: Resolver = Arc::new(move |_: &str, _: u16| {
            let n = c.fetch_add(1, Ordering::SeqCst);
            Ok(vec![if n == 0 {
                public_upstream.ip()
            } else {
                private_upstream.ip()
            }])
        });
        // Only the "public" listener's exact socket address counts as public.
        let policy = EgressPolicy::with_resolver(resolver).allowing_for_tests(&[public_upstream]);
        let proxy = EgressProxy::start(policy).expect("start");
        let req = format!(
            "GET http://rebind.example.com:{port}/ HTTP/1.1\r\nHost: rebind.example.com\r\n\r\n"
        );

        let first = send(&proxy, &req);
        assert!(first.contains("PUBLIC"), "{first}");
        assert_eq!(
            calls.load(Ordering::SeqCst),
            1,
            "exactly one lookup per request"
        );

        let second = send(&proxy, &req);
        assert!(second.starts_with("HTTP/1.1 403"), "{second}");
        assert_eq!(calls.load(Ordering::SeqCst), 2);
        let report = proxy.stop();
        assert_eq!(report.allowed, 1);
        assert_eq!(report.blocked.len(), 1);
        assert_eq!(public_hits.load(Ordering::SeqCst), 1);
        assert_eq!(
            private_hits.load(Ordering::SeqCst),
            0,
            "the rebound address is never contacted"
        );
    }

    /// A rebinding stub that turns private between "check" and "connect" can't win either:
    /// the proxy never resolves twice for one request.
    #[test]
    fn one_lookup_per_request_even_for_connect() {
        let (upstream, _hits) = listener("PUBLIC");
        let calls = Arc::new(AtomicU32::new(0));
        let c = Arc::clone(&calls);
        let resolver: Resolver = Arc::new(move |_: &str, _: u16| {
            c.fetch_add(1, Ordering::SeqCst);
            Ok(vec![upstream.ip()])
        });
        let proxy = EgressProxy::start(
            EgressPolicy::with_resolver(resolver).allowing_for_tests(&[upstream]),
        )
        .expect("start");
        let mut s = TcpStream::connect(proxy.local_addr()).expect("connect");
        write!(
            s,
            "CONNECT example.com:{} HTTP/1.1\r\nProxy-Authorization: {auth}\r\n\r\n",
            upstream.port(),
            auth = proxy.shared.authorization
        )
        .expect("write");
        let mut buf = [0u8; 64];
        let _ = s.read(&mut buf).expect("read");
        drop(s);
        let _ = proxy.stop();
        assert_eq!(calls.load(Ordering::SeqCst), 1);
    }

    #[test]
    fn proxy_credentials_and_connect_ports_are_enforced() {
        let proxy =
            EgressProxy::start(EgressPolicy::with_resolver(stub(&["93.184.216.34"]))).unwrap();
        let mut client = TcpStream::connect(proxy.local_addr()).unwrap();
        client
            .write_all(b"CONNECT example.test:443 HTTP/1.1\r\n\r\n")
            .unwrap();
        let mut reply = String::new();
        client.read_to_string(&mut reply).unwrap();
        assert!(reply.starts_with("HTTP/1.1 407"));
        for port in [22, 25] {
            assert!(send(
                &proxy,
                &format!("CONNECT example.test:{port} HTTP/1.1\r\n\r\n")
            )
            .starts_with("HTTP/1.1 403"));
        }
    }

    #[test]
    fn malformed_and_non_http_requests_are_rejected() {
        let proxy = EgressProxy::start(EgressPolicy::with_resolver(stub(&["93.184.216.34"])))
            .expect("start");
        for req in [
            "GET http://example.com/ HTTP/1.1\r\nUpgrade: tcp\r\n\r\n",
            "GET http://example.com/ HTTP/1.1\r\nUpgrade: websocket\r\n\r\n",
            "GET http://example.com/ HTTP/1.1\r\nHost: x\nBad: y\r\n\r\n",
            "GET http://example.com/ HTTP/1.1\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n",
            "GET /relative HTTP/1.1\r\n\r\n",
            "GET ftp://example.com/ HTTP/1.1\r\n\r\n",
            "GET http://user@example.com/ HTTP/1.1\r\n\r\n",
            "CONNECT example.com HTTP/1.1\r\n\r\n",
            "CONNECT example.com:0 HTTP/1.1\r\n\r\n",
            "GET http://example.com/ HTTP/2\r\n\r\n",
        ] {
            let resp = send(&proxy, req);
            assert!(resp.starts_with("HTTP/1.1 400"), "{req:?} -> {resp:?}");
        }
    }

    #[test]
    fn refusal_log_is_bounded_deduplicated_and_sanitized() {
        let mut report = EgressReport::default();
        assert_eq!(report.refusal_summary(), None);
        // The top-level page is refused first, then a hostile page floods the filter.
        report.record_refusal("127.0.0.1", 80, "not_public", "page");
        for i in 0..5000u32 {
            report.record_refusal("127.0.0.1", 11434, "not_public", "repeat");
            report.record_refusal(
                &format!("10.0.{}.{}", i / 256, i % 256),
                80,
                "not_public",
                "m",
            );
        }
        report.record_refusal("[::1]", 631, "not_public", "v6");
        report.record_refusal("evil\x1b[31m\nhost", 80, "invalid_url", "ctl");
        assert_eq!(report.refused_total, 10_003);
        assert_eq!(report.policy_blocked_count(), 10_003);
        assert_eq!(report.blocked.len(), MAX_RECORDED_BLOCKS);
        assert!(
            report.blocked_for_url("http://127.0.0.1/").is_some(),
            "the first (top-level) refusal is always kept"
        );
        // ...and so is a refusal that arrives after the cap: a page that floods the filter and
        // then navigates its top level to a private address is still reported as blocked.
        assert!(report.blocked_for_url("http://10.99.0.1/").is_none());
        report.record_refusal("10.99.0.1", 80, "not_public", "late top-level");
        assert_eq!(report.blocked.len(), MAX_RECORDED_BLOCKS);
        assert!(
            report.blocked_for_url("http://10.99.0.1/").is_some(),
            "a refusal past the cap is still found"
        );
        assert!(report.recent.len() <= MAX_RECENT_BLOCKS);
        let line = report.refusal_summary().expect("summary");
        assert!(line.contains("refused 10004 request(s)"), "{line}");
        assert!(
            line.contains("127.0.0.1:80 (not_public), 127.0.0.1:11434 (not_public)"),
            "{line}"
        );
        assert!(line.contains("and at least 40 other target(s)"), "{line}");
        assert!(line.len() < 1024, "bounded line: {} bytes", line.len());

        let mut small = EgressReport::default();
        small.record_refusal("[::1]", 631, "not_public", "v6");
        small.record_refusal("evil\x1b[31m\nhost", 80, "invalid_url", "ctl");
        let line = small.refusal_summary().expect("summary");
        assert!(
            line.contains("[::1]:631 (not_public)"),
            "IPv6 bracketed: {line}"
        );
        assert!(
            line.contains("evil?[31m?host:80"),
            "control chars replaced: {line}"
        );
        assert!(!line.chars().any(|c| c.is_control()), "{line:?}");
    }

    #[test]
    fn report_matches_blocked_top_level_url() {
        let mut report = EgressReport::default();
        report.record_refusal("127.0.0.1", 80, "not_public", "x");
        report.record_refusal("unknown.example", 443, "dns_failed", "y");
        assert!(report.blocked_for_url("http://127.0.0.1/").is_some());
        assert!(report.blocked_for_url("https://unknown.example/").is_none());
        assert!(report.blocked_for_url("http://127.0.0.1:8080/").is_none());
        assert!(report.blocked_for_url("https://example.com/").is_none());
        assert_eq!(report.policy_blocked_count(), 1);
        assert_eq!(
            authority_of("https://[::1]:8443/x"),
            Some(("[::1]".to_owned(), 8443))
        );
        assert_eq!(authority_of("file:///etc/passwd"), None);
        assert_eq!(
            authority_of("http://user@Example.COM/"),
            Some(("example.com".to_owned(), 80))
        );
    }

    #[test]
    fn vet_url_applies_public_web_rules() {
        let policy = EgressPolicy::with_resolver(stub(&["127.0.0.1"]));
        assert!(policy.vet_url("file:///etc/passwd").is_err());
        assert!(policy.vet_url("data:text/html,hi").is_err());
        assert!(policy.vet_url("http://127.0.0.1/").is_err());
        assert!(policy.vet_url("https://127.0.0.1.nip.io/").is_err());
        let public = EgressPolicy::with_resolver(stub(&["93.184.216.34"]));
        assert!(public.vet_url("https://example.com/").is_ok());
        assert!(public.vet_url("https://user:pw@example.com/").is_err());
    }
}
