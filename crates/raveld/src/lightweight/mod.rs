//! Public document engine. The broker keeps the private destinations.
mod worker;
pub use worker::run_worker;
mod extract;
mod helper;
mod snapshots;
use crate::egress::EgressPolicy;
use crate::engine::{EngineBridge, ShellEngineBridge};
pub use helper::parser_child;
use ravel_ipc::config::AgentMode;
use ravel_ipc::{
    check_public_web_url,
    lightweight::{Page, Refusal},
};
use reqwest::{header, Client, Response};
use serde::{Deserialize, Serialize};
pub use snapshots::{Binding, Receipt, Snapshots};
use std::sync::Arc;
use std::{collections::HashSet, time::Duration};
use tokio::sync::watch;
use url::Url;

type Result<T> = std::result::Result<T, Refusal>;
const WIRE: usize = 4 << 20;
const DECODED: usize = 12 << 20;
const USER_AGENT: &str = concat!(
    "Ravel/",
    env!("CARGO_PKG_VERSION"),
    " (+https://ravelbrowser.com)"
);
const DENY: Refusal = Refusal::Denied;
const UNAVAILABLE: Refusal = Refusal::LightweightUnavailable;

#[derive(Serialize, Deserialize)]
struct Document {
    page: Page,
    targets: Vec<String>,
}

#[cfg(debug_assertions)]
fn debug_test_allows_url(url: &Url) -> bool {
    url.scheme() == "http"
        && url.username().is_empty()
        && url.password().is_none()
        && url
            .host_str()
            .zip(url.port_or_known_default())
            .is_some_and(|(host, port)| crate::egress::debug_test_allows_authority(host, port))
}

#[cfg(not(debug_assertions))]
fn debug_test_allows_url(_url: &Url) -> bool {
    false
}

fn checked(base: &Url, raw: &str) -> Result<Url> {
    checked_inner(base, raw, None)
}

fn checked_inner(base: &Url, raw: &str, test_port: Option<u16>) -> Result<Url> {
    if raw.len() > 8192
        || raw.contains('\\')
        || raw.chars().any(|c| c.is_whitespace() || c.is_control())
        || raw
            .trim_start_matches('/')
            .split(['/', '?', '#'])
            .next()
            .is_some_and(|s| s.contains('@'))
        || raw.split_once("://").is_some_and(|(_, rest)| {
            rest.split(['/', '?', '#'])
                .next()
                .is_some_and(|s| s.contains('@'))
        })
    {
        return Err(DENY);
    }
    let url = base.join(raw).map_err(|_| DENY)?;
    if url.as_str().len() > 8192 || url.port() == Some(0) {
        return Err(DENY);
    }
    if debug_test_allows_url(&url) {
        return Ok(url);
    }
    if url.scheme() != "https" {
        return Err(DENY);
    }
    let allowed_test_port = cfg!(test)
        && test_port.is_some()
        && url.port() == test_port
        && url.host_str() == Some("fixture.example.com");
    if !allowed_test_port && url.port().is_some_and(|port| port != 443) {
        return Err(DENY);
    }
    check_public_web_url(url.as_str()).map_err(|_| DENY)?;
    Ok(url)
}

/// Called for the initial request, each redirect, each listed link and
/// immediately before caching/delivery. A missing blocker must return false.
pub struct Read<'a> {
    pub binding: Binding,
    pub url: &'a str,
    pub authenticated: bool,
    pub permits: &'a (dyn Fn(&Url) -> bool + Sync),
    pub cancelled: watch::Receiver<bool>,
}

pub struct Engine {
    policy: EgressPolicy,
    roots: Vec<reqwest::Certificate>,
    #[cfg(test)]
    plaintext_fixture: bool,
    #[cfg(test)]
    test_port: Option<u16>,
}

impl Engine {
    pub fn new() -> Result<Self> {
        // A direct checked socket cannot honor an intermediary's restrictions.
        if [
            "http_proxy",
            "https_proxy",
            "all_proxy",
            "HTTP_PROXY",
            "HTTPS_PROXY",
            "ALL_PROXY",
        ]
        .iter()
        .any(|key| std::env::var_os(key).is_some_and(|v| !v.is_empty()))
        {
            return Err(UNAVAILABLE);
        }
        let path = std::env::var_os("SSL_CERT_FILE")
            .unwrap_or_else(|| "/etc/ssl/certs/ca-certificates.crt".into());
        let roots = match std::fs::read(path)
            .ok()
            .and_then(|pem| reqwest::Certificate::from_pem_bundle(&pem).ok())
        {
            Some(bundle) if !bundle.is_empty() => bundle,
            _ => {
                #[cfg(debug_assertions)]
                {
                    if std::env::var_os(crate::egress::TEST_ALLOW_ENV)
                        .is_some_and(|v| !v.is_empty())
                    {
                        Vec::new()
                    } else {
                        return Err(UNAVAILABLE);
                    }
                }
                #[cfg(not(debug_assertions))]
                {
                    return Err(UNAVAILABLE);
                }
            }
        };
        Ok(Self {
            policy: EgressPolicy::public_only(),
            roots,
            #[cfg(test)]
            plaintext_fixture: false,
            #[cfg(test)]
            test_port: None,
        })
    }

    fn checked_url(&self, base: &Url, raw: &str) -> Result<Url> {
        #[cfg(test)]
        {
            checked_inner(base, raw, self.test_port)
        }
        #[cfg(not(test))]
        {
            checked(base, raw)
        }
    }

    pub async fn read(&self, read: Read<'_>, snapshots: &mut Snapshots) -> Result<Receipt> {
        self.read_mode(read, snapshots, false).await
    }

    /// One hydration attempt, in a fresh isolated process. It has no path
    /// to the user's browser session or to a persistent interactive tab.
    pub async fn smart(&self, read: Read<'_>, snapshots: &mut Snapshots) -> Result<Receipt> {
        self.read_mode(read, snapshots, true).await
    }

    async fn read_mode(
        &self,
        read: Read<'_>,
        snapshots: &mut Snapshots,
        smart: bool,
    ) -> Result<Receipt> {
        let binding = read.binding.clone();
        let (url, doc) = self
            .document(
                read,
                if smart {
                    AgentMode::Smart
                } else {
                    AgentMode::Lightweight
                },
                &|| true,
            )
            .await?;
        snapshots.insert(binding, url, doc)
    }

    async fn document(
        &self,
        mut read: Read<'_>,
        mode: AgentMode,
        escalate: &(dyn Fn() -> bool + Sync),
    ) -> Result<(Url, Document)> {
        if read.authenticated {
            return Err(UNAVAILABLE);
        }
        let limit = read.binding.limit;
        if !(1..=64_000).contains(&limit) {
            return Err(DENY);
        }
        if *read.cancelled.borrow() {
            return Err(Refusal::Cancelled);
        }
        let deadline = tokio::time::Instant::now() + Duration::from_secs(15);
        if mode == AgentMode::Interactive {
            let url = Url::parse(read.url).map_err(|_| DENY)?;
            let url = self.checked_url(&url, read.url)?;
            if !(read.permits)(&url) {
                return Err(DENY);
            }
            let text = hydrate(&url, deadline, &mut read.cancelled).await?;
            let mut doc = helper::parse(
                &url,
                false,
                false,
                limit,
                text.as_bytes(),
                &mut read.cancelled,
                deadline,
            )
            .await?;
            if !(read.permits)(&url) {
                return Err(DENY);
            }
            doc.page.mode = AgentMode::Interactive;
            return Ok((url, doc));
        }
        let operation = async {
            let url = Url::parse(read.url).map_err(|_| DENY)?;
            let url = self.checked_url(&url, read.url)?;
            if !debug_test_allows_url(&url) {
                let initial = check_public_web_url(read.url).map_err(|_| DENY)?;
                if url.host_str() != Some(initial.host.as_str())
                    || url.port_or_known_default() != Some(initial.port)
                {
                    return Err(DENY);
                }
            }
            let mut seen = HashSet::new();
            let mut current = url;
            for hop in 0..=5 {
                let mut key = current.clone();
                key.set_fragment(None);
                if !seen.insert(key) || !(read.permits)(&current) {
                    return Err(DENY);
                }
                let path = current.path().to_ascii_lowercase();
                if path
                    .split('/')
                    .any(|s| matches!(s, "login" | "signin" | "sign-in" | "sso"))
                {
                    return Err(Refusal::LoginRequired);
                }
                if path.contains("captcha") || path.contains("challenge-platform") {
                    return Err(Refusal::Captcha);
                }
                let mut response = self.get(&current, read.permits).await?;
                if !(read.permits)(&current) {
                    return Err(DENY);
                }
                if response.headers().contains_key(header::CONTENT_DISPOSITION) {
                    return Err(DENY);
                }
                match response.status().as_u16() {
                    301 | 302 | 303 | 307 | 308 if hop < 5 => {
                        let location = single(&response, header::LOCATION)?.ok_or(DENY)?;
                        current = self.checked_url(&current, location)?;
                        continue;
                    }
                    401 => return Err(Refusal::LoginRequired),
                    403 if response.headers().contains_key(header::WWW_AUTHENTICATE) => {
                        return Err(Refusal::LoginRequired)
                    }
                    429 => return Err(Refusal::RateLimited),
                    204 => return Err(Refusal::PageEmpty),
                    200 => (),
                    _ => return Err(DENY),
                }
                let mime = single(&response, header::CONTENT_TYPE)?
                    .ok_or(DENY)?
                    .to_ascii_lowercase();
                let mut parts = mime.split(';').map(str::trim);
                let html = match parts.next() {
                    Some("text/html") => true,
                    Some("text/plain") => false,
                    _ => return Err(DENY),
                };
                if parts.any(|p| {
                    !matches!(
                        p,
                        "" | "charset=utf-8" | "charset=\"utf-8\"" | "charset=us-ascii"
                    )
                }) {
                    return Err(DENY);
                }
                let gzip = match single(&response, header::CONTENT_ENCODING)?
                    .map(|v| v.trim().to_ascii_lowercase())
                    .as_deref()
                {
                    Some("gzip") => true,
                    None | Some("identity") => false,
                    _ => return Err(DENY),
                };
                let mut bytes = Vec::new();
                while let Some(chunk) = response.chunk().await.map_err(|_| Refusal::NetworkError)? {
                    if bytes.len() + chunk.len() > WIRE {
                        return Err(Refusal::BudgetExceeded);
                    }
                    bytes.extend_from_slice(&chunk);
                }
                return Ok((current, html, gzip, bytes));
            }
            Err(DENY)
        };
        let (url, html, gzip, bytes) = tokio::select! {
            biased;
            _ = read.cancelled.changed() => return Err(Refusal::Cancelled),
            result = tokio::time::timeout_at(deadline,operation) => result.map_err(|_| Refusal::BudgetExceeded)??,
        };
        if !(read.permits)(&url) {
            return Err(DENY);
        }
        let result = helper::parse(
            &url,
            html,
            gzip,
            limit,
            &bytes,
            &mut read.cancelled,
            deadline,
        )
        .await;
        if *read.cancelled.borrow()
            || read.cancelled.has_changed().is_err()
            || !(read.permits)(&url)
        {
            return Err(Refusal::Cancelled);
        }
        let doc = match result {
            Err(
                Refusal::InteractiveRequired | Refusal::VisibilityUnknown | Refusal::BudgetExceeded,
            ) if mode == AgentMode::Smart => {
                if !escalate() {
                    return Err(Refusal::RateLimited);
                }
                let text = hydrate(&url, deadline, &mut read.cancelled).await?;
                if !(read.permits)(&url) {
                    return Err(Refusal::Cancelled);
                }
                let mut live = helper::parse(
                    &url,
                    false,
                    false,
                    limit,
                    text.as_bytes(),
                    &mut read.cancelled,
                    deadline,
                )
                .await?;
                live.page.mode = AgentMode::Interactive;
                live
            }
            result => result?,
        };
        for target in &doc.targets {
            if !(read.permits)(&self.checked_url(&url, target)?) {
                return Err(DENY);
            }
        }
        if *read.cancelled.borrow() || !(read.permits)(&url) {
            return Err(Refusal::Cancelled);
        }
        Ok((url, doc))
    }

    async fn get(&self, url: &Url, permits: &(dyn Fn(&Url) -> bool + Sync)) -> Result<Response> {
        let host = url.host_str().ok_or(DENY)?.to_owned();
        let port = url.port_or_known_default().ok_or(DENY)?;
        let policy = self.policy.clone();
        let lookup = host.clone();
        let addresses = tokio::task::spawn_blocking(move || policy.vet(&lookup, port))
            .await
            .map_err(|_| UNAVAILABLE)?
            .map_err(|_| Refusal::DnsFailed)?;
        let mut builder = Client::builder()
            .no_proxy()
            .http1_only()
            .user_agent(USER_AGENT)
            .redirect(reqwest::redirect::Policy::none())
            .retry(reqwest::retry::never())
            .referer(false)
            .resolve_to_addrs(&host, &addresses);
        for root in &self.roots {
            builder = builder.add_root_certificate(root.clone());
        }
        let request = url.clone();
        #[cfg(test)]
        let request = if self.plaintext_fixture {
            let mut local = request;
            local.set_scheme("http").map_err(|_| DENY)?;
            local
        } else {
            request
        };
        #[cfg(all(not(test), not(debug_assertions)))]
        let builder = builder.https_only(true);
        #[cfg(all(debug_assertions, not(test)))]
        let builder = if debug_test_allows_url(&request) {
            builder
        } else {
            builder.https_only(true)
        };
        let client = builder.build().map_err(|_| UNAVAILABLE)?;
        if !permits(url) {
            return Err(DENY);
        }
        let response = client
            .get(request)
            .header(header::ACCEPT_ENCODING, "gzip")
            .send()
            .await
            .map_err(|_| Refusal::NetworkError)?;
        if !response
            .remote_addr()
            .is_some_and(|peer| addresses.contains(&peer))
        {
            return Err(DENY);
        }
        Ok(response)
    }
}

async fn hydrate(
    url: &Url,
    deadline: tokio::time::Instant,
    cancelled: &mut watch::Receiver<bool>,
) -> Result<String> {
    if url.port().is_some() {
        return Err(UNAVAILABLE);
    }
    let host = url.host_str().ok_or(DENY)?.to_owned();
    let engine = Arc::new(ShellEngineBridge::interactive(
        host,
        deadline.saturating_duration_since(tokio::time::Instant::now()),
    ));
    struct Stop(Arc<ShellEngineBridge>);
    impl Drop for Stop {
        fn drop(&mut self) {
            self.0.shutdown_in_flight();
        }
    }
    let _guard = Stop(engine.clone());
    let address = url.to_string();
    tokio::select! {
        biased;
        _ = cancelled.changed() => Err(Refusal::Cancelled),
        _ = tokio::time::sleep_until(deadline) => Err(Refusal::BudgetExceeded),
        result = tokio::task::spawn_blocking(move || engine.hydrate(&address)) =>
            result.map_err(|_| UNAVAILABLE)?.filter(|s| !s.is_empty() && s.len() <= WIRE).ok_or(Refusal::CaptchaCheckFailed),
    }
}

fn single(response: &Response, key: header::HeaderName) -> Result<Option<&str>> {
    let mut all = response.headers().get_all(key).iter();
    let value = all
        .next()
        .map(|v| v.to_str().map_err(|_| DENY))
        .transpose()?;
    if all.next().is_some() {
        return Err(DENY);
    }
    Ok(value)
}

#[cfg(test)]
mod tests;
