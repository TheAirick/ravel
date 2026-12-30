//! Public-web guard for the per-Space `web = "public"` automation setting (RAV-49).
//!
//! A Space with `web = "public"` lets agents open and read **public** `http(s)` sites
//! in a fresh, logged-out, throwaway browser profile. Anything that could reach the
//! user's own machine or local network is refused: `localhost`, loopback, private,
//! link-local, CGNAT, multicast and reserved IP ranges, single-label intranet names,
//! local-only suffixes (`.local`, `.internal`, `.lan`, ...), non-`http(s)` schemes
//! (`file:`, `ravel:`, `data:`, ...) and URLs with userinfo.
//!
//! The same host check runs on the first URL and on every redirect hop
//! (`ravel-shell --headless-read --public-web` mirrors it in C++), and hostnames are
//! resolved first so a public name that points at a private address is refused too.

use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, ToSocketAddrs};

/// Reason a URL was refused by the public-web guard.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PublicWebError {
    /// Malformed URL, or a scheme other than `http` / `https`.
    InvalidUrl(String),
    /// Host is local / private / reserved (by name, IP literal, or DNS answer).
    NotPublic(String),
    /// Hostname could not be resolved.
    Unresolvable(String),
}

impl PublicWebError {
    /// Stable machine-readable reason for agent-facing JSON.
    #[must_use]
    pub const fn reason(&self) -> &'static str {
        match self {
            Self::InvalidUrl(_) => "invalid_url",
            Self::NotPublic(_) => "not_public",
            Self::Unresolvable(_) => "dns_failed",
        }
    }

    /// Human-readable message.
    #[must_use]
    pub fn message(&self) -> &str {
        match self {
            Self::InvalidUrl(m) | Self::NotPublic(m) | Self::Unresolvable(m) => m,
        }
    }
}

impl std::fmt::Display for PublicWebError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.message())
    }
}

/// A URL that passed the syntactic public-web check.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PublicWebTarget {
    /// The trimmed URL as given.
    pub url: String,
    /// Lowercase host (no trailing dot). For IPv4 literals this is the dotted-quad form.
    pub host: String,
    /// Explicit port, or 443 / 80 from the scheme.
    pub port: u16,
}

/// Host suffixes that only make sense on a private network.
const LOCAL_ONLY_SUFFIXES: &[&str] = &[
    "localhost",
    "local",
    "localdomain",
    "internal",
    "intranet",
    "lan",
    "home",
    "home.arpa",
    "corp",
    "private",
    "test",
    "invalid",
    "onion",
    "arpa",
];

/// Syntactic public-web check (no DNS). Accepts only `http://` / `https://` URLs whose
/// host is a public-looking DNS name or a public IPv4 literal.
pub fn check_public_web_url(raw: &str) -> Result<PublicWebTarget, PublicWebError> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err(PublicWebError::InvalidUrl(
            "URL must not be empty".to_owned(),
        ));
    }
    if trimmed.bytes().any(|b| b < 0x20 || b == 0x7f) || trimmed.chars().any(char::is_whitespace) {
        return Err(PublicWebError::InvalidUrl(
            "URL must not contain control characters or whitespace".to_owned(),
        ));
    }
    if trimmed.contains('\\') {
        return Err(PublicWebError::InvalidUrl(
            "URL must not contain backslashes".to_owned(),
        ));
    }
    let lower = trimmed.to_ascii_lowercase();
    let (default_port, scheme_len) = if lower.starts_with("https://") {
        (443u16, 8)
    } else if lower.starts_with("http://") {
        (80u16, 7)
    } else {
        return Err(PublicWebError::InvalidUrl(
            "public web access only opens http:// and https:// URLs (file:, ravel: and other schemes are blocked)"
                .to_owned(),
        ));
    };
    let rest = &trimmed[scheme_len..];
    let authority = rest.split(['/', '?', '#']).next().unwrap_or("");
    if authority.is_empty() {
        return Err(PublicWebError::InvalidUrl(
            "URL is missing a host".to_owned(),
        ));
    }
    if authority.contains('@') {
        return Err(PublicWebError::InvalidUrl(
            "URL must not contain a username or password".to_owned(),
        ));
    }
    if authority.starts_with('[') {
        return Err(PublicWebError::NotPublic(
            "IPv6 address literals are not allowed for public web access; use a hostname"
                .to_owned(),
        ));
    }
    let (host_raw, port) = match authority.split_once(':') {
        Some((h, p)) => {
            if p.is_empty() || p.len() > 5 || !p.bytes().all(|b| b.is_ascii_digit()) {
                return Err(PublicWebError::InvalidUrl(
                    crate::protocol::IMPOSSIBLE_PORT.to_owned(),
                ));
            }
            let port: u32 = p.parse().map_err(|_| {
                PublicWebError::InvalidUrl(crate::protocol::IMPOSSIBLE_PORT.to_owned())
            })?;
            if port == 0 || port > u32::from(u16::MAX) {
                return Err(PublicWebError::InvalidUrl(
                    crate::protocol::IMPOSSIBLE_PORT.to_owned(),
                ));
            }
            (h, port as u16)
        }
        None => (authority, default_port),
    };
    let mut host = host_raw.to_ascii_lowercase();
    while host.ends_with('.') {
        host.pop();
    }
    if host.is_empty()
        || host.starts_with('.')
        || host.contains("..")
        || !host
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'.')
    {
        return Err(PublicWebError::InvalidUrl(
            "URL has an invalid host (use plain ASCII / punycode hostnames)".to_owned(),
        ));
    }

    // WHATWG URL parsing (which Ladybird follows) treats a host whose last label is
    // numeric as IPv4 — including forms like `2130706433`, `0x7f.1` or `0177.0.0.1`.
    if host_ends_in_number(&host) {
        let Some(addr) = parse_whatwg_ipv4(&host) else {
            return Err(PublicWebError::InvalidUrl(format!(
                "URL host '{host}' is not a valid IPv4 address"
            )));
        };
        if !is_public_ipv4(addr) {
            return Err(PublicWebError::NotPublic(format!(
                "'{addr}' is a local, private or reserved address; public web access only reaches public sites"
            )));
        }
        return Ok(PublicWebTarget {
            url: trimmed.to_owned(),
            host: addr.to_string(),
            port,
        });
    }

    if !host.contains('.') {
        return Err(PublicWebError::NotPublic(format!(
            "'{host}' is a single-label (local network) name; public web access only reaches public sites"
        )));
    }
    for suffix in LOCAL_ONLY_SUFFIXES {
        if host == *suffix
            || (host.len() > suffix.len()
                && host.ends_with(suffix)
                && host.as_bytes()[host.len() - suffix.len() - 1] == b'.')
        {
            return Err(PublicWebError::NotPublic(format!(
                "'{host}' is a local-only name (.{suffix}); public web access only reaches public sites"
            )));
        }
    }
    for label in host.split('.') {
        if label.is_empty() || label.len() > 63 || label.starts_with('-') || label.ends_with('-') {
            return Err(PublicWebError::InvalidUrl(format!(
                "URL host '{host}' has an invalid label"
            )));
        }
    }

    Ok(PublicWebTarget {
        url: trimmed.to_owned(),
        host,
        port,
    })
}

/// Full public-web check: [`check_public_web_url`] plus a DNS lookup that refuses
/// hostnames resolving to any non-public address.
pub fn resolve_public_web_url(raw: &str) -> Result<PublicWebTarget, PublicWebError> {
    resolve_public_web_url_with(raw, system_resolve)
}

/// The system resolver (`getaddrinfo`) as used by [`resolve_public_web_url`].
pub fn system_resolve(host: &str, port: u16) -> std::io::Result<Vec<IpAddr>> {
    Ok((host, port).to_socket_addrs()?.map(|sa| sa.ip()).collect())
}

/// [`resolve_public_web_url`] with an injectable resolver (tests use a stub).
pub fn resolve_public_web_url_with<R>(
    raw: &str,
    resolver: R,
) -> Result<PublicWebTarget, PublicWebError>
where
    R: FnOnce(&str, u16) -> std::io::Result<Vec<IpAddr>>,
{
    let target = check_public_web_url(raw)?;
    if target.host.parse::<Ipv4Addr>().is_ok() {
        return Ok(target);
    }
    let addrs = resolver(target.host.as_str(), target.port).map_err(|err| {
        PublicWebError::Unresolvable(format!("could not resolve '{}': {err}", target.host))
    })?;
    check_resolved_addresses(&target.host, &addrs)?;
    Ok(target)
}

/// Refuses a resolved host unless it has at least one address and EVERY address is public.
pub fn check_resolved_addresses(host: &str, addrs: &[IpAddr]) -> Result<(), PublicWebError> {
    if addrs.is_empty() {
        return Err(PublicWebError::Unresolvable(format!(
            "could not resolve '{host}'"
        )));
    }
    if let Some(bad) = addrs.iter().find(|ip| !is_public_ip(**ip)) {
        return Err(PublicWebError::NotPublic(format!(
            "'{host}' resolves to {bad}, a local, private or reserved address; public web access only reaches public sites"
        )));
    }
    Ok(())
}

/// True if a WHATWG host string would be parsed as IPv4 (last label is a number).
fn host_ends_in_number(host: &str) -> bool {
    let last = host.rsplit('.').next().unwrap_or("");
    if last.is_empty() {
        return false;
    }
    if last.bytes().all(|b| b.is_ascii_digit()) {
        return true;
    }
    if let Some(hex) = last.strip_prefix("0x") {
        return hex.bytes().all(|b| b.is_ascii_hexdigit());
    }
    false
}

fn parse_whatwg_ipv4_number(part: &str) -> Option<u64> {
    if part.is_empty() {
        return None;
    }
    let (digits, radix) = if let Some(hex) = part.strip_prefix("0x") {
        (hex, 16)
    } else if part.len() > 1 && part.starts_with('0') {
        (&part[1..], 8)
    } else {
        (part, 10)
    };
    if digits.is_empty() {
        return Some(0);
    }
    if digits.len() > 32 {
        return None;
    }
    u64::from_str_radix(digits, radix).ok()
}

/// WHATWG "IPv4 parser" (decimal, octal and hex parts; 1-4 parts).
fn parse_whatwg_ipv4(host: &str) -> Option<Ipv4Addr> {
    let parts: Vec<&str> = host.split('.').collect();
    if parts.is_empty() || parts.len() > 4 {
        return None;
    }
    let mut numbers = Vec::with_capacity(parts.len());
    for part in &parts {
        numbers.push(parse_whatwg_ipv4_number(part)?);
    }
    let (last, init) = numbers.split_last()?;
    if init.iter().any(|n| *n > 255) {
        return None;
    }
    let limit = 256u64.pow(5 - u32::try_from(numbers.len()).ok()?);
    if *last >= limit {
        return None;
    }
    let mut value = *last;
    for (i, n) in init.iter().enumerate() {
        value += n * 256u64.pow(3 - u32::try_from(i).ok()?);
    }
    Some(Ipv4Addr::from(u32::try_from(value).ok()?))
}

/// True only for globally routable unicast IPv4 addresses.
#[must_use]
pub fn is_public_ipv4(ip: Ipv4Addr) -> bool {
    let o = ip.octets();
    !(o[0] == 0                                     // 0.0.0.0/8 "this network"
        || o[0] == 10                               // 10/8 private
        || (o[0] == 100 && (o[1] & 0xc0) == 64)     // 100.64/10 CGNAT
        || o[0] == 127                              // loopback
        || (o[0] == 169 && o[1] == 254)             // link-local
        || (o[0] == 172 && (o[1] & 0xf0) == 16)     // 172.16/12 private
        || (o[0] == 192 && o[1] == 0 && o[2] == 0)  // 192.0.0/24 IETF
        || (o[0] == 192 && o[1] == 0 && o[2] == 2)  // TEST-NET-1
        || (o[0] == 192 && o[1] == 88 && o[2] == 99) // 6to4 relay anycast
        || (o[0] == 192 && o[1] == 168)             // 192.168/16 private
        || (o[0] == 198 && (o[1] & 0xfe) == 18)     // 198.18/15 benchmarking
        || (o[0] == 198 && o[1] == 51 && o[2] == 100) // TEST-NET-2
        || (o[0] == 203 && o[1] == 0 && o[2] == 113) // TEST-NET-3
        || o[0] >= 224) // multicast, reserved, broadcast
}

/// True only for globally routable unicast IPv6 addresses (embedded IPv4 is checked too).
#[must_use]
pub fn is_public_ipv6(ip: Ipv6Addr) -> bool {
    if let Some(v4) = ip.to_ipv4_mapped() {
        return is_public_ipv4(v4);
    }
    let s = ip.segments();
    // ::/96 (unspecified, loopback, deprecated IPv4-compatible)
    if s[..6].iter().all(|x| *x == 0) {
        return false;
    }
    // 64:ff9b::/96 NAT64 -> check the embedded IPv4 address.
    if s[0] == 0x64 && s[1] == 0xff9b && s[2..6].iter().all(|x| *x == 0) {
        let v4 = Ipv4Addr::new(
            (s[6] >> 8) as u8,
            (s[6] & 0xff) as u8,
            (s[7] >> 8) as u8,
            (s[7] & 0xff) as u8,
        );
        return is_public_ipv4(v4);
    }
    !((s[0] & 0xfe00) == 0xfc00          // fc00::/7 unique local
        || (s[0] & 0xffc0) == 0xfe80     // fe80::/10 link-local
        || (s[0] & 0xffc0) == 0xfec0     // fec0::/10 site-local (deprecated)
        || (s[0] & 0xff00) == 0xff00     // ff00::/8 multicast
        || (s[0] == 0x0064 && s[1] == 0xff9b && s[2] == 1)
        || (s[0] == 0x3fff && s[1] & 0xf000 == 0)
        || s[0] == 0x5f00
        || (s[0] == 0x2001 && s[1] == 0x0db8) // documentation
        || (s[0] == 0x2001 && s[1] < 0x0200) // 2001::/23 IETF special-purpose, incl. Teredo 2001::/32
        || (s[0] == 0x0100 && s[1..4].iter().all(|x| *x == 0)) // 100::/64 discard
        || s[0] == 0x2002) // 6to4 (embeds arbitrary IPv4)
}

/// True only for globally routable unicast addresses.
#[must_use]
pub fn is_public_ip(ip: IpAddr) -> bool {
    match ip {
        IpAddr::V4(v4) => is_public_ipv4(v4),
        IpAddr::V6(v6) => is_public_ipv6(v6),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn not_public(url: &str) {
        match check_public_web_url(url) {
            Err(PublicWebError::NotPublic(_) | PublicWebError::InvalidUrl(_)) => {}
            other => panic!("expected {url} to be refused, got {other:?}"),
        }
    }

    #[test]
    fn public_hosts_are_allowed() {
        for url in [
            "https://en.wikipedia.org/wiki/Ladybird_(web_browser)",
            "http://example.com/",
            "https://news.ycombinator.com",
            "https://WWW.Example.COM./path?q=1#frag",
            "https://example.com:8443/x",
            "http://93.184.215.14/",
            "https://xn--bcher-kva.example/",
        ] {
            let t = check_public_web_url(url).unwrap_or_else(|e| panic!("{url}: {e}"));
            assert!(!t.host.is_empty());
        }
        let t = check_public_web_url("https://WWW.Example.COM./p").expect("ok");
        assert_eq!(t.host, "www.example.com");
        assert_eq!(t.port, 443);
        assert_eq!(
            check_public_web_url("http://example.com:8080")
                .expect("ok")
                .port,
            8080
        );
    }

    #[test]
    fn localhost_and_local_names_are_refused() {
        for url in [
            "http://localhost/",
            "http://LOCALHOST:8080/",
            "http://localhost./",
            "http://api.localhost/",
            "http://router/",
            "http://printer.local/",
            "http://nas.lan/",
            "http://db.internal/",
            "http://box.home.arpa/",
            "http://x.onion/",
            "http://1.0.0.127.in-addr.arpa/",
        ] {
            not_public(url);
        }
    }

    #[test]
    fn loopback_private_and_link_local_ips_are_refused() {
        for url in [
            "http://127.0.0.1",
            "http://127.0.0.1:8080/admin",
            "https://127.1.2.3/",
            "http://0.0.0.0/",
            "http://10.0.0.1/",
            "http://172.16.5.4/",
            "http://172.31.255.255/",
            "http://192.168.1.1/",
            "http://169.254.169.254/latest/meta-data/",
            "http://100.64.0.1/",
            "http://224.0.0.1/",
            "http://255.255.255.255/",
            "http://[::1]/",
            "http://[fe80::1]/",
            "http://[fc00::1]/",
            "http://[::ffff:127.0.0.1]/",
        ] {
            not_public(url);
        }
    }

    #[test]
    fn whatwg_ipv4_shorthands_are_refused() {
        for url in [
            "http://2130706433/",
            "http://0x7f000001/",
            "http://0x7f.1/",
            "http://127.1/",
            "http://0177.0.0.1/",
            "http://10.1/",
            "http://192.168.257/",
            "http://0/",
        ] {
            not_public(url);
        }
        // Malformed numeric hosts are refused as invalid.
        assert!(matches!(
            check_public_web_url("http://1.2.3.4.5/"),
            Err(PublicWebError::InvalidUrl(_))
        ));
        assert!(matches!(
            check_public_web_url("http://256.1.1.1/"),
            Err(PublicWebError::InvalidUrl(_))
        ));
        // A public IPv4 written in shorthand is normalized and allowed.
        assert_eq!(
            check_public_web_url("http://1.1/").expect("public").host,
            "1.0.0.1"
        );
    }

    #[test]
    fn non_http_schemes_and_tricks_are_refused() {
        for url in [
            "file:///etc/passwd",
            "ravel://settings",
            "about:config",
            "data:text/html,hi",
            "javascript:alert(1)",
            "ftp://example.com/",
            "chrome://settings",
            "https://user:pw@example.com/",
            "https://example.com@127.0.0.1/",
            "http://example.com\\@127.0.0.1/",
            "http://%31%32%37.0.0.1/",
            "http://ｌｏｃａｌｈｏｓｔ/",
            "https:///nohost",
            "https://exa mple.com/",
            "",
        ] {
            assert!(
                check_public_web_url(url).is_err(),
                "{url} should be refused"
            );
        }
    }

    #[test]
    fn ipv6_classification() {
        for addr in [
            "64:ff9b:1::1",
            "64:ff9b:1::127.0.0.1",
            "3fff::1",
            "3fff:fff::1",
            "5f00::1",
        ] {
            assert!(!is_public_ipv6(addr.parse().unwrap()), "{addr}");
        }
        assert!(is_public_ipv6("3fff:1000::1".parse().unwrap()));
        assert!(!is_public_ipv6("::1".parse().expect("v6")));
        assert!(!is_public_ipv6("::".parse().expect("v6")));
        assert!(!is_public_ipv6("fd12:3456::1".parse().expect("v6")));
        assert!(!is_public_ipv6("fe80::abcd".parse().expect("v6")));
        assert!(!is_public_ipv6("ff02::1".parse().expect("v6")));
        assert!(!is_public_ipv6("::ffff:192.168.0.1".parse().expect("v6")));
        assert!(!is_public_ipv6("64:ff9b::7f00:1".parse().expect("v6")));
        assert!(!is_public_ipv6("2001:db8::1".parse().expect("v6")));
        // Teredo (2001::/32) embeds an IPv4 address; the whole 2001::/23 block is special-purpose.
        assert!(!is_public_ipv6(
            "2001:0:4136:e378:8000:63bf:3fff:fdd2".parse().expect("v6")
        ));
        assert!(!is_public_ipv6("2001:1ff::1".parse().expect("v6")));
        assert!(is_public_ipv6("2001:4860:4860::8888".parse().expect("v6")));
        assert!(!is_public_ipv6("2002:7f00:1::1".parse().expect("v6")));
        assert!(is_public_ipv6("2606:4700:4700::1111".parse().expect("v6")));
        assert!(is_public_ipv6("::ffff:1.1.1.1".parse().expect("v6")));
    }

    #[test]
    fn resolve_refuses_names_that_point_at_loopback() {
        // `localhost` is caught by name before DNS; a literal loopback is caught before DNS too.
        assert!(matches!(
            resolve_public_web_url("http://localhost/"),
            Err(PublicWebError::NotPublic(_))
        ));
        assert!(matches!(
            resolve_public_web_url("http://127.0.0.1/"),
            Err(PublicWebError::NotPublic(_))
        ));
        // Public IPv4 literals need no DNS.
        assert!(resolve_public_web_url("http://1.1.1.1/").is_ok());
    }

    #[test]
    fn resolver_stub_refuses_any_private_answer() {
        let public = |_: &str, _: u16| Ok(vec!["93.184.216.34".parse::<IpAddr>().expect("ip")]);
        assert!(resolve_public_web_url_with("https://example.com/", public).is_ok());
        // 127.0.0.1.nip.io style: a public-looking name whose answer is loopback.
        let loopback = |_: &str, _: u16| Ok(vec!["127.0.0.1".parse::<IpAddr>().expect("ip")]);
        assert!(matches!(
            resolve_public_web_url_with("https://127.0.0.1.nip.io/", loopback),
            Err(PublicWebError::NotPublic(_))
        ));
        // One bad address among good ones is enough to refuse.
        let mixed = |_: &str, _: u16| {
            Ok(vec![
                "93.184.216.34".parse::<IpAddr>().expect("ip"),
                "::1".parse::<IpAddr>().expect("ip"),
            ])
        };
        assert!(matches!(
            resolve_public_web_url_with("https://example.com/", mixed),
            Err(PublicWebError::NotPublic(_))
        ));
        let empty = |_: &str, _: u16| Ok(Vec::new());
        assert!(matches!(
            resolve_public_web_url_with("https://example.com/", empty),
            Err(PublicWebError::Unresolvable(_))
        ));
    }
}
