use crate::terminal::sanitize_terminal_single_line;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use thiserror::Error;

/// Top-level Ravel user configuration (`~/.config/ravel/config.toml`).
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct RavelConfig {
    pub chrome: ChromeConfig,
    pub zero_chrome: ZeroChromeConfig,
    pub sidebar: SidebarConfig,
    pub window: WindowConfig,
    pub theme: ThemeConfig,
    pub appearance: AppearanceConfig,
    pub search: SearchConfig,
    pub tabs: TabsConfig,
    pub lifecycle: LifecycleConfig,
    pub palette: PaletteConfig,
    pub actions: ActionsConfig,
    pub credentials: CredentialsConfig,
    pub motion: MotionConfig,
    pub scrolling: ScrollingConfig,
    pub media: MediaConfig,
    pub peek: PeekConfig,
    pub fallback: FallbackConfig,
    pub keys: KeysConfig,
    pub boosts: BoostsConfig,
    pub vim: VimConfig,
    pub reader: ReaderConfig,
    pub workspaces: WorkspacesConfig,
    pub privacy: PrivacyConfig,
    pub automation: AutomationConfig,
    pub rules: RulesConfig,
}

fn is_valid_hex_rgb(value: &str) -> bool {
    let bytes = value.as_bytes();
    bytes.len() == 7 && bytes[0] == b'#' && bytes[1..].iter().all(u8::is_ascii_hexdigit)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum HttpUrlKind {
    Search,
    NewTab,
    SignedIn,
}

fn parse_http_url(raw: &str, kind: HttpUrlKind) -> Result<(String, String), String> {
    use HttpUrlKind::*;
    let field = match kind {
        Search => "search.custom_url",
        NewTab => "tabs.new_tab_url",
        SignedIn => "URL",
    };
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return if kind == SignedIn {
            Err("URL must not be empty".to_owned())
        } else {
            Ok((String::new(), String::new()))
        };
    }
    if trimmed
        .chars()
        .any(|c| c.is_ascii_control() || c.is_whitespace())
    {
        return Err(format!(
            "{field} must not contain control characters or whitespace"
        ));
    }
    if kind == Search {
        if trimmed.chars().count() > 1024 {
            return Err("search.custom_url must be at most 1024 characters".to_owned());
        }
        let placeholders = trimmed.matches("%s").count();
        if placeholders == 0 {
            return Err("search.custom_url must contain '%s' placeholder".to_owned());
        }
        if placeholders > 1 {
            return Err("search.custom_url must contain '%s' placeholder only once".to_owned());
        }
    }

    let scheme_error = match kind {
        Search => {
            "search.custom_url must start with https:// (or http://localhost / http://127.0.0.1)"
        }
        NewTab => "tabs.new_tab_url must use https:// or http://",
        SignedIn => "signed-in reads require an https:// URL (or http:// for localhost/127.0.0.1)",
    };
    let (scheme, rest) = match trimmed.split_once("://") {
        Some((scheme, rest))
            if scheme.eq_ignore_ascii_case("https") || scheme.eq_ignore_ascii_case("http") =>
        {
            (Some(scheme), rest)
        }
        None if kind == NewTab => (None, trimmed),
        _ => return Err(scheme_error.to_owned()),
    };
    let authority = rest.split(['/', '?', '#']).next().unwrap_or_default();
    let (host, port) = match authority.split_once(':') {
        Some((host, port)) => (host, Some(port)),
        None => (authority, None),
    };
    if scheme.is_none() {
        let valid_host = host.contains('.') || host.eq_ignore_ascii_case("localhost");
        if let Some(port) = port {
            if !valid_host || port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
                return Err(scheme_error.to_owned());
            }
        } else if !valid_host {
            return Err("tabs.new_tab_url must have a valid hostname".to_owned());
        }
    }
    if authority.is_empty() || authority.contains('@') {
        return Err(match kind {
            SignedIn if authority.is_empty() => "URL is missing a host".to_owned(),
            SignedIn => "URL must not contain userinfo".to_owned(),
            _ => format!("{field} must have a valid host without userinfo"),
        });
    }
    if authority.starts_with('[') {
        return Err(match kind {
            SignedIn => "IPv6 bracket hosts are not supported in allowlist matching".to_owned(),
            _ => format!("{field} must use a hostname or IPv4 address"),
        });
    }
    if let Some(port) = port {
        // Explicit settings URLs accept a leading '+' like the shell. Signed-in
        // reads and bare new-tab addresses require digits only.
        let digits = if kind == SignedIn {
            port
        } else {
            port.strip_prefix('+').unwrap_or(port)
        };
        if !crate::protocol::is_possible_port(digits) {
            return Err(match kind {
                SignedIn => crate::protocol::IMPOSSIBLE_PORT.to_owned(),
                _ => format!("{field} contains an invalid port"),
            });
        }
    }
    let host = if kind == SignedIn {
        host.trim_end_matches('.')
    } else {
        host
    };
    if host.is_empty()
        || host.starts_with('.')
        || host.ends_with('.')
        || host.contains("..")
        || !host
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'.')
    {
        return Err(format!("{field} contains an invalid host"));
    }
    let host = host.to_ascii_lowercase();
    if kind != NewTab
        && scheme.is_some_and(|s| s.eq_ignore_ascii_case("http"))
        && host != "localhost"
        && host != "127.0.0.1"
    {
        return Err(if kind == SignedIn {
            "signed-in reads require https:// for remote hosts"
        } else {
            "search.custom_url requires https:// for non-local hosts"
        }
        .to_owned());
    }
    let url = if scheme.is_none() {
        format!("https://{trimmed}")
    } else {
        trimmed.to_owned()
    };
    Ok((url, host))
}

/// Validates a `[search] custom_url` template (`https://...%s...`, or `http://localhost...%s...`
/// / `http://127.0.0.1...%s...` for local self-hosted search engines like SearXNG).
/// Empty string is permitted (clearing custom URL).
pub fn validate_search_custom_url(raw: &str) -> Result<String, ConfigError> {
    parse_http_url(raw, HttpUrlKind::Search)
        .map(|(url, _)| url)
        .map_err(ConfigError::Validation)
}

/// Validates and normalizes `[tabs] new_tab_url` (`https://...` or `http://...`; bare domains
/// like `"kagi.com"` default to `"https://kagi.com"`). Empty string is permitted.
pub fn validate_new_tab_url(raw: &str) -> Result<String, ConfigError> {
    parse_http_url(raw, HttpUrlKind::NewTab)
        .map(|(url, _)| url)
        .map_err(ConfigError::Validation)
}

/// Validates and lowercases a `[fallback] domains` pattern (`"netflix.com"` or `"*.spotify.com"`).
pub fn normalize_fallback_domain_pattern(raw: &str) -> Result<String, ConfigError> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err(ConfigError::Validation(
            "fallback.domains entries must not be empty".to_owned(),
        ));
    }
    let lowered = trimmed.to_ascii_lowercase();
    let host = lowered.strip_prefix("*.").unwrap_or(&lowered);
    if host.is_empty()
        || host.starts_with('.')
        || host.ends_with('.')
        || host.contains("..")
        || host.contains('*')
        || !host
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'.')
    {
        return Err(ConfigError::Validation(format!(
            "invalid fallback.domains pattern '{raw}' (expected domain like 'netflix.com' or '*.spotify.com')"
        )));
    }
    Ok(lowered)
}

/// Validates and normalizes a per-Space automation table key (`[automation.spaces.<key>]`).
///
/// Accepts lowercase ASCII `[a-z0-9_-]` (1..=64 characters), rejecting empty strings,
/// whitespace, dots, quotes, slashes, and control characters.
pub fn normalize_space_automation_key(raw: &str) -> Result<String, ConfigError> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed.len() > 64 {
        return Err(ConfigError::Validation(format!(
            "invalid automation space key '{raw}' (expected 1..=64 ASCII [a-z0-9_-] characters)"
        )));
    }
    let lowered = trimmed.to_ascii_lowercase();
    if !lowered
        .bytes()
        .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'_')
    {
        return Err(ConfigError::Validation(format!(
            "invalid automation space key '{raw}' (expected ASCII [a-z0-9_-])"
        )));
    }
    Ok(lowered)
}

/// Normalizes a Space display name (such as `"My Work"`) into a `[a-z0-9_-]` lookup slug.
#[must_use]
pub fn slugify_space_name(raw: &str) -> String {
    let mut out = String::new();
    let mut prev_dash = false;
    for ch in raw.trim().chars() {
        let lower = ch.to_ascii_lowercase();
        if lower.is_ascii_lowercase() || lower.is_ascii_digit() || lower == '_' {
            out.push(lower);
            prev_dash = false;
        } else if (lower == '-' || lower.is_ascii_whitespace()) && !out.is_empty() && !prev_dash {
            out.push('-');
            prev_dash = true;
        }
        if out.len() >= 64 {
            break;
        }
    }
    while out.ends_with('-') {
        out.pop();
    }
    out
}

fn is_bare_common_public_suffix(host: &str) -> bool {
    matches!(
        host,
        // Common multi-label ccTLD public suffixes
        "co.uk"
            | "org.uk"
            | "gov.uk"
            | "ac.uk"
            | "me.uk"
            | "net.uk"
            | "com.au"
            | "net.au"
            | "org.au"
            | "gov.au"
            | "edu.au"
            | "co.nz"
            | "org.nz"
            | "net.nz"
            | "govt.nz"
            | "ac.nz"
            | "co.jp"
            | "ne.jp"
            | "or.jp"
            | "go.jp"
            | "ac.jp"
            | "com.br"
            | "org.br"
            | "gov.br"
            | "net.br"
            | "co.in"
            | "org.in"
            | "gov.in"
            | "com.cn"
            | "org.cn"
            | "gov.cn"
            | "net.cn"
            | "edu.cn"
            | "com.mx"
            | "com.sg"
            | "com.hk"
            | "com.tw"
            | "co.kr"
            | "co.za"
            | "com.tr"
            | "com.ar"
            | "com.pl"
            | "com.ua"
            | "org.ua"
            | "net.ua"
            | "gov.ua"
            | "co.at"
            | "or.at"
            | "com.es"
            | "org.es"
            | "nom.es"
            | "co.ke"
            | "or.ke"
            | "com.pk"
            | "org.pk"
            | "net.pk"
            | "com.co"
            | "com.pe"
            | "com.ve"
            | "com.eg"
            | "com.ng"
            | "com.my"
            | "com.ph"
            | "com.vn"
            | "co.id"
            | "co.th"
            | "co.il"
            | "com.ru"
            | "org.ru"
            | "com.pt"
            | "com.gr"
            | "com.sa"
            | "com.ae"
            // Major multi-tenant hosting / PaaS private public suffixes
            | "github.io"
            | "gitlab.io"
            | "herokuapp.com"
            | "blogspot.com"
            | "ngrok.io"
            | "ngrok-free.app"
            | "azurestaticapps.net"
            | "azurewebsites.net"
            | "pages.dev"
            | "workers.dev"
            | "vercel.app"
            | "netlify.app"
            | "appspot.com"
            | "amazonaws.com"
            | "s3.amazonaws.com"
            | "cloudfront.net"
            | "firebaseapp.com"
            | "web.app"
            | "fly.dev"
            | "onrender.com"
            | "railway.app"
            | "replit.dev"
            | "surge.sh"
    )
}

/// Validates and lowercases an automation `allowed_domains` entry (`"netflix.com"`, `"youtube.com"`,
/// `"localhost"`, or `"127.0.0.1"`).
///
/// Strictly rejects wildcards (`*`), schemes, userinfo (`@`), ports (`:`), paths/queries,
/// bare TLDs, and malformed labels.
fn is_valid_ipv4(lowered: &str) -> bool {
    let mut parts = lowered.split('.');
    let mut count = 0usize;
    for part in &mut parts {
        count += 1;
        if count > 4 || part.is_empty() || part.len() > 3 {
            return false;
        }
        if part.len() > 1 && part.starts_with('0') {
            return false;
        }
        if !part.bytes().all(|b| b.is_ascii_digit()) {
            return false;
        }
        if part.parse::<u16>().ok().is_none_or(|octet| octet > 255) {
            return false;
        }
    }
    count == 4
}

fn normalize_host_domain_entry(
    raw: &str,
    field_label: &str,
    allow_any_ipv4: bool,
) -> Result<String, ConfigError> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed.len() > 253 {
        return Err(ConfigError::Validation(format!(
            "{field_label} entries must be non-empty valid domains"
        )));
    }
    let lowered = trimmed.to_ascii_lowercase();
    if lowered == "localhost"
        || lowered == "127.0.0.1"
        || (allow_any_ipv4 && is_valid_ipv4(&lowered))
    {
        return Ok(lowered);
    }
    if lowered.contains('*')
        || lowered.contains(':')
        || lowered.contains('/')
        || lowered.contains('@')
        || lowered.contains('?')
        || lowered.contains('#')
        || lowered.starts_with('.')
        || lowered.ends_with('.')
        || lowered.contains("..")
        || !lowered
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'.')
    {
        let examples = if allow_any_ipv4 {
            "'example.com', 'localhost', or '127.0.0.1'"
        } else {
            "'netflix.com', 'localhost', or '127.0.0.1'"
        };
        return Err(ConfigError::Validation(format!(
            "invalid {field_label} entry '{raw}' (expected domain like {examples})"
        )));
    }
    let labels: Vec<&str> = lowered.split('.').collect();
    if labels.len() < 2 {
        return Err(ConfigError::Validation(format!(
            "invalid {field_label} entry '{raw}' (bare TLD or single-label host is not allowed)"
        )));
    }
    for label in &labels {
        if label.is_empty() || label.len() > 63 || label.starts_with('-') || label.ends_with('-') {
            return Err(ConfigError::Validation(format!(
                "invalid {field_label} entry '{raw}'"
            )));
        }
    }
    let tld = labels[labels.len() - 1];
    if tld.len() < 2 || !tld.bytes().all(|b| b.is_ascii_lowercase()) {
        return Err(ConfigError::Validation(format!(
            "invalid {field_label} entry '{raw}' (invalid top-level domain)"
        )));
    }
    if is_bare_common_public_suffix(&lowered) {
        return Err(ConfigError::Validation(format!(
            "invalid {field_label} entry '{raw}' (bare public suffix is not allowed)"
        )));
    }
    Ok(lowered)
}

pub fn normalize_automation_domain(raw: &str) -> Result<String, ConfigError> {
    normalize_host_domain_entry(raw, "automation allowed_domains", false)
}

/// Default folders agents are allowed to upload files from (`[automation] upload_folders`).
pub const DEFAULT_AUTOMATION_UPLOAD_FOLDERS: &[&str] = &["~/Pictures"];

const SYSTEM_UPLOAD_ROOTS: &[&str] = &[
    "etc", "proc", "sys", "dev", "boot", "root", "usr", "bin", "sbin", "lib", "lib64", "var",
    "run", "snap", "nix",
];

/// Validates and normalizes an `[automation] upload_folders` entry (`"~/Pictures"`,
/// `"~/Downloads"`, or an absolute folder path like `"/home/you/uploads"`).
///
/// Rejects empty strings, relative paths, bare `"~"` or `"/"`, control characters, backslashes,
/// `"."`/`".."` hops, hidden folder segments (starting with `.`), and system roots.
pub fn normalize_automation_upload_folder(raw: &str) -> Result<String, ConfigError> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed.len() > 1024 {
        return Err(ConfigError::Validation(format!(
            "invalid automation.upload_folders entry '{raw}' (expected a folder path like '~/Pictures')"
        )));
    }
    if trimmed.bytes().any(|b| b < 0x20 || b == 0x7f || b == b'\\') {
        return Err(ConfigError::Validation(format!(
            "invalid automation.upload_folders entry '{raw}' (must not contain control characters or backslashes)"
        )));
    }
    let (home_prefix, rest) = if let Some(after) = trimmed.strip_prefix("~/") {
        (true, after)
    } else if let Some(after) = trimmed.strip_prefix('/') {
        (false, after)
    } else {
        return Err(ConfigError::Validation(format!(
            "invalid automation.upload_folders entry '{raw}' (must start with '~/' or '/')"
        )));
    };

    let mut segments: Vec<&str> = Vec::new();
    for seg in rest.split('/') {
        if seg.is_empty() {
            continue;
        }
        if seg == "." || seg == ".." || seg.starts_with('.') {
            return Err(ConfigError::Validation(format!(
                "invalid automation.upload_folders entry '{raw}' (hidden folders and relative hops are not allowed)"
            )));
        }
        segments.push(seg);
    }
    if segments.is_empty() {
        return Err(ConfigError::Validation(format!(
            "invalid automation.upload_folders entry '{raw}' (choose a specific subfolder, not '/' or '~')"
        )));
    }
    if !home_prefix && SYSTEM_UPLOAD_ROOTS.contains(&segments[0]) {
        return Err(ConfigError::Validation(format!(
            "invalid automation.upload_folders entry '{raw}' (system folders are not allowed)"
        )));
    }
    let joined = segments.join("/");
    if home_prefix {
        Ok(format!("~/{joined}"))
    } else {
        Ok(format!("/{joined}"))
    }
}

fn default_automation_upload_folders() -> Vec<String> {
    DEFAULT_AUTOMATION_UPLOAD_FOLDERS
        .iter()
        .map(|s| (*s).to_owned())
        .collect()
}

/// Validates and lowercases a `[boosts]` domain (`"example.com"`, `"sub.example.com"`,
/// `"localhost"`, or `"127.0.0.1"`).
///
/// Strictly rejects wildcards (`*`), schemes, userinfo (`@`), ports (`:`), paths/queries,
/// bare TLDs, bare public suffixes, and malformed labels.
pub fn normalize_boost_domain(raw: &str) -> Result<String, ConfigError> {
    normalize_host_domain_entry(raw, "boosts", false)
}

/// Validates and lowercases a `[privacy] allowed_sites` hostname (`"example.com"`,
/// `"www.example.com"`, `"localhost"`, or dotted-quad IPv4 such as `"127.0.0.1"` /
/// `"192.168.1.10"`). Preserves subdomains including `www.` to match per-host blocking.
pub fn normalize_privacy_site(raw: &str) -> Result<String, ConfigError> {
    normalize_host_domain_entry(raw, "privacy.allowed_sites", true)
}

/// Validates and lowercases a `[peek.sites]` hostname (`"example.com"`, `"sub.example.com"`,
/// `"localhost"`, or dotted-quad IPv4 such as `"127.0.0.1"`).
pub fn normalize_peek_site(raw: &str) -> Result<String, ConfigError> {
    normalize_host_domain_entry(raw, "peek.sites", true)
}

/// Default Vim link hint alphabet (`[vim] hint_chars`).
pub const DEFAULT_VIM_HINT_CHARS: &str = "asdfghjkl";

/// Validates and lowercases `[vim] hint_chars`.
///
/// Requires 4..=26 unique ASCII lowercase letters (`a..=z`).
pub fn normalize_vim_hint_chars(raw: &str) -> Result<String, ConfigError> {
    let trimmed = raw.trim();
    if trimmed.len() < 4 || trimmed.len() > 26 {
        return Err(ConfigError::Validation(format!(
            "invalid vim.hint_chars '{raw}' (expected 4..=26 unique ASCII letters)"
        )));
    }
    let lowered = trimmed.to_ascii_lowercase();
    let mut seen = [false; 26];
    for b in lowered.bytes() {
        if !b.is_ascii_lowercase() {
            return Err(ConfigError::Validation(format!(
                "invalid vim.hint_chars '{raw}' (expected ASCII letters a-z only)"
            )));
        }
        let idx = usize::from(b - b'a');
        if seen[idx] {
            return Err(ConfigError::Validation(format!(
                "invalid vim.hint_chars '{raw}' (duplicate letters are not allowed)"
            )));
        }
        seen[idx] = true;
    }
    Ok(lowered)
}

/// Validates that `raw` is a strict `https://` URL (or `http://` ONLY for loopback
/// `localhost` / `127.0.0.1`) without userinfo or control chars.
/// Returns `(normalized_url, lowercase_host)`.
pub fn validate_auth_http_url(raw: &str) -> Result<(String, String), String> {
    parse_http_url(raw, HttpUrlKind::SignedIn)
}

/// Fail-closed host check against a Space's normalized `allowed_domains` list.
///
/// Empty allowlist ALWAYS returns `false`. `localhost` and `127.0.0.1` require exact match;
/// all other domains match the exact host or a strict `.domain` label-boundary subdomain.
#[must_use]
pub fn host_matches_automation_allowlist(host: &str, allowed_domains: &[String]) -> bool {
    if allowed_domains.is_empty() {
        return false;
    }
    let mut clean_host = host.trim().to_ascii_lowercase();
    while clean_host.ends_with('.') {
        clean_host.pop();
    }
    if clean_host.is_empty() {
        return false;
    }
    for pattern in allowed_domains {
        let Ok(clean_pattern) = normalize_automation_domain(pattern) else {
            continue;
        };
        if clean_pattern == "localhost" || clean_pattern == "127.0.0.1" {
            if clean_host == clean_pattern {
                return true;
            }
            continue;
        }
        if clean_host == clean_pattern
            || (clean_host.len() > clean_pattern.len()
                && clean_host.ends_with(&clean_pattern)
                && clean_host.as_bytes()[clean_host.len() - clean_pattern.len() - 1] == b'.')
        {
            return true;
        }
    }
    false
}

/// Known top-level configuration sections and their recognized field names.
///
/// Used by forward-compatible runtime loading (`from_toml_str_compat` / `load_from_path_compat`)
/// to strip and warn on unknown future sections/fields while keeping strict deserialization
/// (`from_toml_str` / `load_from_path`, used by `raveld --check-config`) fail-closed.
const KNOWN_SECTION_FIELDS: &[(&str, &[&str])] = &[
    ("chrome", &["mode", "sidebar_position", "allow_custom_qml"]),
    ("zero_chrome", &["command_bar"]),
    (
        "sidebar",
        &[
            "side",
            "width",
            "collapsed",
            "density",
            "new_tab_position",
            "stack_popover_trigger",
        ],
    ),
    ("window", &["controls", "glass", "inset", "radius"]),
    (
        "theme",
        &[
            "mode",
            "accent",
            "glass_opacity",
            "glass_tint",
            "font_family",
            "include",
        ],
    ),
    ("appearance", &["app_icon", "app_icon_desktop"]),
    ("search", &["engine", "custom_url"]),
    (
        "tabs",
        &[
            "collapsed_group_shows",
            "archive_after",
            "middle_click",
            "close_button_behavior",
            "show_close_on_active",
            "essential_glow",
            "link_open_position",
            "switch_on_middle_click",
            "inherit_folder",
            "hover_cards",
            "new_tab_page",
            "new_tab_url",
            "start_page_layout",
            "start_page_shortcut_labels",
            "start_page_shortcuts",
        ],
    ),
    (
        "lifecycle",
        &[
            "enabled",
            "freeze_after",
            "discard_after",
            "psi_discard",
            "psi_level",
            "psi_stall_ms",
            "exempt_pinned",
            "exempt_audio",
            "notifications_doze",
            "memory_budget",
            "essentials",
            "pinned",
            "today",
        ],
    ),
    (
        "palette",
        &[
            "enabled",
            "provider",
            "disable_builtin_when_external",
            "shortcut",
        ],
    ),
    ("actions", &["enabled", "disabled"]),
    (
        "credentials",
        &["enabled", "provider", "inline_popup", "fill_totp"],
    ),
    ("motion", &["mode", "bounce"]),
    ("scrolling", &["smooth"]),
    (
        "media",
        &[
            "auto_pip",
            "mini_player",
            "mpris",
            "hide_when_watching",
            "playing_elsewhere",
            "paused_elsewhere",
            "left_paused",
            "keep_paused",
        ],
    ),
    (
        "peek",
        &[
            "enabled",
            "open_external_links_in_peek",
            "new_tab_links",
            "pinned_links",
            "tab_links",
            "sites",
        ],
    ),
    ("fallback", &["browser", "domains", "auto_redirect"]),
    (
        "keys",
        &[
            "toggle_sidebar",
            "workspace_prev",
            "workspace_next",
            "workspace_n",
        ],
    ),
    ("boosts", &["enabled", "allow_js", "disabled_domains"]),
    ("vim", &["enabled", "hint_chars"]),
    (
        "reader",
        &["theme", "font", "font_size", "max_width", "line_height"],
    ),
    ("workspaces", &["default_workspace"]),
    ("rules", &["enabled", "allow_run", "editor"]),
    (
        "privacy",
        &[
            "block_ads_and_trackers",
            "hide_cookie_popups",
            "update_lists_daily",
            "allowed_sites",
        ],
    ),
    (
        "automation",
        &[
            "enabled",
            "automation_space_enabled",
            "default_trust",
            "allow_agent_auth",
            "upload_folders",
            "spaces",
        ],
    ),
];

const KNOWN_SPACE_AUTOMATION_FIELDS: &[&str] = &[
    "agent_mode",
    "trust",
    "allow_agent_auth",
    "allow_silent_upload",
    "shared_only",
    "allowed_domains",
    "logins",
    "web",
];

/// Tab-kind sleep tables under `[lifecycle]` (RAV-48) and their known fields and levels.
const LIFECYCLE_KIND_TABLES: &[&str] = &["essentials", "pinned", "today"];
const KNOWN_LIFECYCLE_KIND_FIELDS: &[&str] = &["sleep", "unload_after"];
const KNOWN_SLEEP_LEVELS: &[&str] = &["always-awake", "doze", "freeze", "unload"];

/// Known `[motion]` values (RAV-53). Unknown future values are dropped (with a warning) by
/// forward-compatible loading, which falls back to the defaults (`system`, `subtle`).
const KNOWN_MOTION_MODES: &[&str] = &["system", "full", "reduced", "off"];
const KNOWN_MOTION_BOUNCES: &[&str] = &["none", "subtle", "playful"];

/// Known `[media]` string values (RAV-62). Unknown future values are dropped (with a warning) by
/// forward-compatible loading, which falls back to the defaults (`follow`, `stay`, `show`, `dismissed`).
const KNOWN_MEDIA_PLAYING_ELSEWHERE: &[&str] = &["follow", "stay", "pause"];
const KNOWN_MEDIA_PAUSED_ELSEWHERE: &[&str] = &["stay", "follow"];
const KNOWN_MEDIA_LEFT_PAUSED: &[&str] = &["show", "hide"];
const KNOWN_MEDIA_KEEP_PAUSED: &[&str] = &["dismissed", "1h", "1d", "off"];

/// Known string values for `[automation.spaces.<id>] web`. Unknown future values are
/// dropped (with a warning) by forward-compatible loading, which falls back to the
/// fail-closed default (`allowed-only`).
const KNOWN_SPACE_WEB_VALUES: &[&str] = &["allowed-only", "public"];

/// The top-level `config.toml` sections Ravel knows, in file order. The shell keeps its own list
/// (`RavelConfig::knownConfigSections()`); the config parity test checks that the two match
/// (`tests/fixtures/config-parity/known-sections.json`), so a new section can't be read by one
/// side and skipped as unknown by the other.
#[must_use]
pub fn known_config_sections() -> Vec<&'static str> {
    KNOWN_SECTION_FIELDS
        .iter()
        .map(|(section, _)| *section)
        .collect()
}

fn strip_unknown_config_keys(table: &mut toml::Table) -> Vec<String> {
    let mut warnings = Vec::new();

    let unknown_top_keys: Vec<String> = table
        .keys()
        .filter(|k| {
            !KNOWN_SECTION_FIELDS
                .iter()
                .any(|(sec, _)| *sec == k.as_str())
        })
        .cloned()
        .collect();

    for key in unknown_top_keys {
        if let Some(val) = table.remove(&key) {
            let safe_key = sanitize_terminal_single_line(&key);
            let is_section = matches!(val, toml::Value::Table(_))
                || matches!(val, toml::Value::Array(ref arr) if arr.iter().any(toml::Value::is_table));
            if is_section {
                warnings.push(format!("[{safe_key}]"));
            } else {
                warnings.push(safe_key);
            }
        }
    }

    for &(section, known_fields) in KNOWN_SECTION_FIELDS {
        let Some(toml::Value::Table(sub)) = table.get_mut(section) else {
            continue;
        };

        let unknown_fields: Vec<String> = sub
            .keys()
            .filter(|k| !known_fields.contains(&k.as_str()))
            .cloned()
            .collect();
        for field in unknown_fields {
            sub.remove(&field);
            let safe_field = sanitize_terminal_single_line(&field);
            warnings.push(format!("{section}.{safe_field}"));
        }

        if section == "motion" {
            // RAV-53: a newer motion mode or bounce level keeps the default instead of failing
            // the whole file, so an older `ravel`/`raveld` still loads a newer shell's config.
            for (field, known) in [
                ("mode", KNOWN_MOTION_MODES),
                ("bounce", KNOWN_MOTION_BOUNCES),
            ] {
                let unknown_value = matches!(
                    sub.get(field),
                    Some(toml::Value::String(v)) if !known.contains(&v.as_str())
                );
                if unknown_value {
                    sub.remove(field);
                    warnings.push(format!("motion.{field}"));
                }
            }
        }

        if section == "media" {
            // RAV-62: same rule as [motion]: a newer value keeps the default instead of failing.
            for (field, known) in [
                ("playing_elsewhere", KNOWN_MEDIA_PLAYING_ELSEWHERE),
                ("paused_elsewhere", KNOWN_MEDIA_PAUSED_ELSEWHERE),
                ("left_paused", KNOWN_MEDIA_LEFT_PAUSED),
                ("keep_paused", KNOWN_MEDIA_KEEP_PAUSED),
            ] {
                let unknown_value = matches!(
                    sub.get(field),
                    Some(toml::Value::String(v)) if !known.contains(&v.as_str())
                );
                if unknown_value {
                    sub.remove(field);
                    warnings.push(format!("media.{field}"));
                }
            }
        }

        if section == "lifecycle" {
            // RAV-48: `[lifecycle.essentials|pinned|today]`. A newer field, or a newer sleep level,
            // is dropped with a warning so the kind keeps its default.
            for &kind in LIFECYCLE_KIND_TABLES {
                let Some(toml::Value::Table(kind_table)) = sub.get_mut(kind) else {
                    continue;
                };
                let unknown_kind_fields: Vec<String> = kind_table
                    .keys()
                    .filter(|k| !KNOWN_LIFECYCLE_KIND_FIELDS.contains(&k.as_str()))
                    .cloned()
                    .collect();
                for field in unknown_kind_fields {
                    kind_table.remove(&field);
                    let safe_field = sanitize_terminal_single_line(&field);
                    warnings.push(format!("lifecycle.{kind}.{safe_field}"));
                }
                let unknown_level = matches!(
                    kind_table.get("sleep"),
                    Some(toml::Value::String(v)) if !KNOWN_SLEEP_LEVELS.contains(&v.as_str())
                );
                if unknown_level {
                    kind_table.remove("sleep");
                    warnings.push(format!("lifecycle.{kind}.sleep"));
                }
                // A newer duration form (say "never" or "30s") keeps the kind's default too.
                let unknown_duration = matches!(
                    kind_table.get("unload_after"),
                    Some(toml::Value::String(v)) if parse_sleep_duration_minutes(v).is_none()
                );
                if unknown_duration {
                    kind_table.remove("unload_after");
                    warnings.push(format!("lifecycle.{kind}.unload_after"));
                }
            }
        }

        if section == "automation" {
            if let Some(toml::Value::Table(spaces_table)) = sub.get_mut("spaces") {
                for (space_key, space_val) in spaces_table.iter_mut() {
                    let toml::Value::Table(space_table) = space_val else {
                        continue;
                    };
                    let safe_space = sanitize_terminal_single_line(space_key);
                    let unknown_space_fields: Vec<String> = space_table
                        .keys()
                        .filter(|k| !KNOWN_SPACE_AUTOMATION_FIELDS.contains(&k.as_str()))
                        .cloned()
                        .collect();
                    for field in unknown_space_fields {
                        space_table.remove(&field);
                        let safe_field = sanitize_terminal_single_line(&field);
                        warnings.push(format!("automation.spaces.{safe_space}.{safe_field}"));
                    }
                    let unknown_web_value = matches!(
                        space_table.get("web"),
                        Some(toml::Value::String(v)) if !KNOWN_SPACE_WEB_VALUES.contains(&v.as_str())
                    );
                    if unknown_web_value {
                        space_table.remove("web");
                        warnings.push(format!("automation.spaces.{safe_space}.web"));
                    }
                }
            }
        }
    }

    warnings.sort();
    warnings
}

/// Formats a single concise stderr warning naming ignored unknown config sections/fields.
///
/// Sanitizes all unknown keys and the config path against terminal control/escape sequences.
/// Returns `None` when `warnings` is empty.
#[must_use]
pub fn format_config_warnings(path: &Path, warnings: &[String]) -> Option<String> {
    if warnings.is_empty() {
        return None;
    }
    let safe_path = sanitize_terminal_single_line(&path.display().to_string());
    let safe_entries: Vec<String> = warnings
        .iter()
        .map(|w| sanitize_terminal_single_line(w))
        .collect();
    Some(format!(
        "warning: ignoring unknown config entries in {safe_path}: {} (run `raveld --check-config` for strict validation)",
        safe_entries.join(", ")
    ))
}

/// Largest `config.toml` Ravel reads. The shell refuses bigger files too (RAV-57 M2: both sides
/// must agree on which files count, or they disagree on `automation.enabled`).
pub const MAX_CONFIG_FILE_BYTES: usize = 1024 * 1024;

fn read_config_file(path: &Path) -> Result<Option<String>, ConfigError> {
    use std::io::Read;
    use std::os::unix::fs::OpenOptionsExt;
    let bytes = match fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK)
        .open(path)
        .and_then(|f| {
            if !f.metadata()?.is_file() {
                return Err(io::Error::other("configuration must be a regular file"));
            }
            let mut bytes = Vec::new();
            f.take(MAX_CONFIG_FILE_BYTES as u64 + 1)
                .read_to_end(&mut bytes)?;
            Ok(bytes)
        }) {
        Ok(bytes) => bytes,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(source) => {
            return Err(ConfigError::Io {
                path: path.to_path_buf(),
                source,
            })
        }
    };
    config_text_from_bytes(&bytes).map(Some)
}

fn config_text_from_bytes(bytes: &[u8]) -> Result<String, ConfigError> {
    if bytes.len() > MAX_CONFIG_FILE_BYTES {
        return Err(ConfigError::Validation(format!(
            "config.toml is larger than {MAX_CONFIG_FILE_BYTES} bytes"
        )));
    }
    String::from_utf8(bytes.to_vec())
        .map_err(|_| ConfigError::Validation("config.toml is not valid UTF-8".to_owned()))
}

fn normalize_unique(
    values: &mut Vec<String>,
    normalize: impl Fn(&str) -> Result<String, ConfigError>,
) -> Result<(), ConfigError> {
    let mut unique = Vec::with_capacity(values.len());
    for value in values.iter() {
        let clean = normalize(value)?;
        if !unique.contains(&clean) {
            unique.push(clean);
        }
    }
    *values = unique;
    Ok(())
}

impl RavelConfig {
    /// Parses a `config.toml` file's bytes forward-compatibly, exactly as
    /// [`RavelConfig::load_from_path_compat`] does once the file is read (size cap, UTF-8, TOML,
    /// validation). The shell/CLI parity fixtures (`tests/fixtures/config-parity`) go through this.
    pub fn from_toml_bytes_compat(bytes: &[u8]) -> Result<(Self, Vec<String>), ConfigError> {
        Self::from_toml_str_compat(&config_text_from_bytes(bytes)?)
    }

    /// Parses and validates a [`RavelConfig`] strictly from a TOML string.
    ///
    /// Rejects unknown top-level sections, unknown fields, invalid TOML syntax,
    /// wrong value types, and out-of-range values. Used by `raveld --check-config`.
    pub fn from_toml_str(input: &str) -> Result<Self, ConfigError> {
        let mut config: Self = toml::from_str(input)?;
        config.normalize_in_place()?;
        Ok(config)
    }

    /// Parses and validates a [`RavelConfig`] forward-compatibly from a TOML string.
    ///
    /// Unknown top-level sections and unknown fields inside known sections are ignored
    /// and returned in the warning list so runtime binaries (`ravel`, `ravel mcp`, `raveld`)
    /// remain compatible with newer `config.toml` files. Truly invalid TOML syntax, wrong
    /// value types for known fields, and out-of-range values still fail cleanly.
    pub fn from_toml_str_compat(input: &str) -> Result<(Self, Vec<String>), ConfigError> {
        let mut table: toml::Table = toml::from_str(input)?;
        let warnings = strip_unknown_config_keys(&mut table);
        let mut config: Self = toml::Value::Table(table).try_into()?;
        config.normalize_in_place()?;
        Ok((config, warnings))
    }

    /// Loads a [`RavelConfig`] strictly from `path`.
    ///
    /// If the file does not exist, safe defaults are returned (`automation.enabled = false`).
    pub fn load_from_path(path: &Path) -> Result<LoadedConfig, ConfigError> {
        match read_config_file(path)? {
            Some(raw) => {
                let config = Self::from_toml_str(&raw)?;
                Ok(LoadedConfig {
                    config,
                    path: path.to_path_buf(),
                    source: ConfigSource::File,
                    warnings: Vec::new(),
                })
            }
            None => Ok(LoadedConfig {
                config: Self::default(),
                path: path.to_path_buf(),
                source: ConfigSource::Defaults,
                warnings: Vec::new(),
            }),
        }
    }

    /// Loads a [`RavelConfig`] forward-compatibly from `path` for runtime use (`ravel`, `ravel mcp`, `raveld`).
    ///
    /// Unknown sections and fields are ignored and recorded in [`LoadedConfig::warnings`];
    /// callers should log [`LoadedConfig::warning_message`] to `stderr` (never `stdout`).
    /// If the file does not exist, safe defaults are returned (`automation.enabled = false`).
    pub fn load_from_path_compat(path: &Path) -> Result<LoadedConfig, ConfigError> {
        match read_config_file(path)? {
            Some(raw) => {
                let (config, warnings) = Self::from_toml_str_compat(&raw)?;
                Ok(LoadedConfig {
                    config,
                    path: path.to_path_buf(),
                    source: ConfigSource::File,
                    warnings,
                })
            }
            None => Ok(LoadedConfig {
                config: Self::default(),
                path: path.to_path_buf(),
                source: ConfigSource::Defaults,
                warnings: Vec::new(),
            }),
        }
    }

    /// Validates invariants across configuration fields.
    pub fn validate(&self) -> Result<(), ConfigError> {
        self.clone().validate_and_normalize()
    }

    // Keep validation order stable and retain the normalized values on load.
    fn validate_and_normalize(&mut self) -> Result<(), ConfigError> {
        for shortcut in [
            &self.keys.toggle_sidebar,
            &self.keys.workspace_prev,
            &self.keys.workspace_next,
            &self.keys.workspace_n,
        ] {
            if shortcut.bytes().any(|b| b.is_ascii_control())
                || matches!(
                    shortcut.trim().to_ascii_lowercase().as_str(),
                    "esc" | "escape" | "return" | "enter" | "space" | "tab" | "f11"
                )
            {
                return Err(ConfigError::Validation(
                    "invalid keyboard shortcut".to_owned(),
                ));
            }
        }
        if self
            .rules
            .editor
            .first()
            .is_some_and(|program| program.trim().is_empty())
            || self
                .rules
                .editor
                .iter()
                .any(|arg| arg.chars().any(|c| (c as u32) < 0x20 || c as u32 == 0x7f))
        {
            return Err(ConfigError::Validation(
                "rules.editor must be a list of words like [\"code\", \"--goto\", \"{file}:{line}\"]"
                    .to_owned(),
            ));
        }
        if self.workspaces.default_workspace.trim().is_empty() {
            return Err(ConfigError::Validation(
                "workspaces.default_workspace must not be empty".to_owned(),
            ));
        }
        if !(220..=420).contains(&self.sidebar.width) {
            return Err(ConfigError::Validation(
                "sidebar.width must be between 220 and 420".to_owned(),
            ));
        }
        if self.window.inset > 32 {
            return Err(ConfigError::Validation(
                "window.inset must be <= 32".to_owned(),
            ));
        }
        if self.window.radius > 32 {
            return Err(ConfigError::Validation(
                "window.radius must be <= 32".to_owned(),
            ));
        }
        if !matches!(
            self.tabs.archive_after.as_str(),
            "12h" | "24h" | "7d" | "30d" | "never"
        ) {
            return Err(ConfigError::Validation(format!(
                "invalid tabs.archive_after '{}' (expected 12h, 24h, 7d, 30d, or never)",
                self.tabs.archive_after
            )));
        }
        self.tabs.new_tab_url = validate_new_tab_url(&self.tabs.new_tab_url)?;
        if !matches!(
            self.lifecycle.freeze_after.as_str(),
            "30s" | "1m" | "2m" | "5m" | "10m" | "30m" | "never"
        ) {
            return Err(ConfigError::Validation(format!(
                "invalid lifecycle.freeze_after '{}' (expected 30s, 1m, 2m, 5m, 10m, 30m, or never)",
                self.lifecycle.freeze_after
            )));
        }
        if !matches!(
            self.lifecycle.discard_after.as_str(),
            "5m" | "15m" | "30m" | "1h" | "2h" | "never"
        ) {
            return Err(ConfigError::Validation(format!(
                "invalid lifecycle.discard_after '{}' (expected 5m, 15m, 30m, 1h, 2h, or never)",
                self.lifecycle.discard_after
            )));
        }
        for (kind, table) in [
            ("essentials", &self.lifecycle.essentials),
            ("pinned", &self.lifecycle.pinned),
            ("today", &self.lifecycle.today),
        ] {
            if let Some(unload_after) = table.as_ref().and_then(|t| t.unload_after.as_deref()) {
                if parse_sleep_duration_minutes(unload_after).is_none() {
                    return Err(ConfigError::Validation(format!(
                        "invalid lifecycle.{kind}.unload_after '{unload_after}' (expected <n>m, <n>h or <n>d, from 1 minute to 7 days)"
                    )));
                }
            }
        }
        if !(20..=500).contains(&self.lifecycle.psi_stall_ms) {
            return Err(ConfigError::Validation(
                "lifecycle.psi_stall_ms must be between 20 and 500".to_owned(),
            ));
        }
        if !is_valid_memory_budget(&self.lifecycle.memory_budget) {
            return Err(ConfigError::Validation(format!(
                "invalid lifecycle.memory_budget '{}' (expected \"auto\", \"off\", or a size like \"2gb\" or \"1536mb\" between 512mb and 128gb)",
                self.lifecycle.memory_budget
            )));
        }
        if self.palette.shortcut.trim().is_empty()
            || self.palette.shortcut.bytes().any(|b| b < 0x20 || b == 0x7f)
        {
            return Err(ConfigError::Validation(
                "palette.shortcut must be non-empty and contain no control characters".to_owned(),
            ));
        }
        self.palette.shortcut = self.palette.shortcut.trim().to_owned();
        normalize_unique(&mut self.actions.disabled, |action_id| {
            if action_id.trim().is_empty() || action_id.bytes().any(|b| b < 0x20 || b == 0x7f) {
                return Err(ConfigError::Validation(format!(
                    "actions.disabled entry '{action_id}' must be non-empty and contain no control characters"
                )));
            }
            Ok(action_id.trim().to_owned())
        })?;
        if self.theme.accent != "system" && !is_valid_hex_rgb(&self.theme.accent) {
            return Err(ConfigError::Validation(format!(
                "invalid theme.accent '{}' (expected \"system\" or \"#rrggbb\")",
                self.theme.accent
            )));
        }
        if let Some(opacity) = self.theme.glass_opacity {
            if !opacity.is_finite() || !(0.0..=1.0).contains(&opacity) {
                return Err(ConfigError::Validation(
                    "theme.glass_opacity must be between 0.0 and 1.0".to_owned(),
                ));
            }
        }
        if !self.theme.glass_tint.is_empty() && !is_valid_hex_rgb(&self.theme.glass_tint) {
            return Err(ConfigError::Validation(format!(
                "invalid theme.glass_tint '{}' (expected \"\" or \"#rrggbb\")",
                self.theme.glass_tint
            )));
        }
        self.search.custom_url = validate_search_custom_url(&self.search.custom_url)?;
        if self.fallback.browser.trim().is_empty()
            || self.fallback.browser.bytes().any(|b| b < 0x20 || b == 0x7f)
        {
            return Err(ConfigError::Validation(
                "fallback.browser must be non-empty and contain no control characters".to_owned(),
            ));
        }
        self.fallback.browser = self.fallback.browser.trim().to_owned();
        normalize_unique(
            &mut self.fallback.domains,
            normalize_fallback_domain_pattern,
        )?;
        normalize_unique(&mut self.boosts.disabled_domains, normalize_boost_domain)?;
        self.vim.hint_chars = normalize_vim_hint_chars(&self.vim.hint_chars)?;
        if !(14..=26).contains(&self.reader.font_size) {
            return Err(ConfigError::Validation(
                "reader.font_size must be between 14 and 26".to_owned(),
            ));
        }
        if !(560..=840).contains(&self.reader.max_width) {
            return Err(ConfigError::Validation(
                "reader.max_width must be between 560 and 840".to_owned(),
            ));
        }
        if !self.reader.line_height.is_finite() || !(1.4..=2.0).contains(&self.reader.line_height) {
            return Err(ConfigError::Validation(
                "reader.line_height must be between 1.4 and 2.0".to_owned(),
            ));
        }
        normalize_unique(&mut self.privacy.allowed_sites, normalize_privacy_site)?;
        for site in self.peek.sites.keys() {
            let normalized = normalize_peek_site(site)?;
            if normalized != *site {
                return Err(ConfigError::Validation(format!(
                    "peek.sites key '{site}' must be lowercase without surrounding whitespace"
                )));
            }
        }
        normalize_unique(
            &mut self.automation.upload_folders,
            normalize_automation_upload_folder,
        )?;
        for (space_key, policy) in &mut self.automation.spaces {
            let normalized_key = normalize_space_automation_key(space_key)?;
            if normalized_key != *space_key {
                return Err(ConfigError::Validation(format!(
                    "automation space key '{space_key}' must be lowercase ASCII [a-z0-9_-]"
                )));
            }
            normalize_unique(&mut policy.allowed_domains, normalize_automation_domain)?;
        }
        Ok(())
    }

    fn normalize_in_place(&mut self) -> Result<(), ConfigError> {
        self.validate_and_normalize()?;
        for (key, policy) in &self.automation.spaces {
            if policy.logins == Some(AutomationLogins::Own) && key != AUTOMATION_SPACE_KEY {
                return Err(ConfigError::Validation(format!(
                    "automation.spaces.{key}.logins 'own' only works for the Automation Space for now"
                )));
            }
        }
        Ok(())
    }

    /// Resolves the effective automation policy for a Space ID.
    #[must_use]
    pub fn effective_space_automation(&self, space_id: &str) -> EffectiveSpaceAutomation {
        let exact_key = normalize_space_automation_key(space_id).ok();
        let is_automation_space = exact_key.as_deref() == Some(AUTOMATION_SPACE_KEY);
        let policy = exact_key
            .as_deref()
            .and_then(|k| self.automation.spaces.get(k));

        match policy {
            Some(space_cfg) => {
                let configured_logins = space_cfg.logins.unwrap_or_default();
                let trust = space_cfg.trust.unwrap_or(
                    if !is_automation_space && configured_logins == AutomationLogins::Sandboxed {
                        AutomationTrust::Off
                    } else {
                        self.automation.default_trust
                    },
                );
                // RAV-130: the Automation Space has logins of its own unless the person shares theirs.
                let logins = if is_automation_space
                    && configured_logins == AutomationLogins::Shared
                    && !space_cfg.allow_agent_auth
                {
                    AutomationLogins::Own
                } else {
                    configured_logins
                };
                EffectiveSpaceAutomation {
                    trust,
                    allow_agent_auth: self.automation.enabled
                        && trust != AutomationTrust::Off
                        && if logins.is_separate() {
                            is_automation_space
                        } else {
                            space_cfg.allow_agent_auth
                        },
                    shared_only: space_cfg.shared_only,
                    configured_allow_agent_auth: space_cfg.allow_agent_auth,
                    allowed_domains: space_cfg.allowed_domains.clone(),
                    logins,
                    public_web: !space_cfg.shared_only
                        && self.automation.enabled
                        && trust != AutomationTrust::Off
                        && space_cfg.web == Some(AutomationWeb::Public),
                    has_explicit_policy: true,
                }
            }
            None => EffectiveSpaceAutomation {
                trust: self.automation.default_trust,
                allow_agent_auth: is_automation_space
                    && self.automation.enabled
                    && self.automation.default_trust != AutomationTrust::Off,
                shared_only: false,
                configured_allow_agent_auth: false,
                allowed_domains: Vec::new(),
                logins: if is_automation_space {
                    AutomationLogins::Own
                } else {
                    AutomationLogins::Shared
                },
                public_web: false,
                has_explicit_policy: false,
            },
        }
    }
}

/// Browser chrome layout configuration.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ChromeConfig {
    /// Allow locally reviewed QML overrides for browser controls.
    pub allow_custom_qml: bool,
    pub mode: ChromeMode,
    pub sidebar_position: SidebarPosition,
}

/// Tier-3 Zero-Chrome (`[chrome] mode = "none"`) behavior (`[zero_chrome]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ZeroChromeConfig {
    pub command_bar: bool,
}

impl Default for ZeroChromeConfig {
    fn default() -> Self {
        Self { command_bar: true }
    }
}

/// Supported chrome presentation modes.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum ChromeMode {
    #[default]
    Sidebar,
    Compact,
    TopBar,
    None,
}

/// Side of the window where the collapsible sidebar docks.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SidebarPosition {
    #[default]
    Left,
    Right,
}

/// Sidebar layout and interaction configuration (`[sidebar]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct SidebarConfig {
    pub side: SidebarPosition,
    pub width: u16,
    pub collapsed: bool,
    pub density: SidebarDensity,
    pub new_tab_position: NewTabPosition,
    pub stack_popover_trigger: StackPopoverTrigger,
}

impl Default for SidebarConfig {
    fn default() -> Self {
        Self {
            side: SidebarPosition::Left,
            width: 308,
            collapsed: false,
            density: SidebarDensity::Default,
            new_tab_position: NewTabPosition::Bottom,
            stack_popover_trigger: StackPopoverTrigger::Click,
        }
    }
}

/// Sidebar visual density preset.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum SidebarDensity {
    Compact,
    #[default]
    Default,
    Comfortable,
}

/// Placement of the `+ New Tab` row inside the sidebar.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum NewTabPosition {
    #[default]
    Bottom,
    Top,
}

/// Interaction trigger for opening a stacked tab picker popover.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum StackPopoverTrigger {
    #[default]
    Click,
    Hover,
}

/// Frameless window surface, glass, and controls configuration (`[window]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct WindowConfig {
    pub controls: WindowControlsMode,
    pub glass: GlassMode,
    pub inset: u16,
    pub radius: u16,
}

impl Default for WindowConfig {
    fn default() -> Self {
        Self {
            controls: WindowControlsMode::Auto,
            glass: GlassMode::Auto,
            inset: 6,
            radius: 10,
        }
    }
}

/// Window control placement policy.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum WindowControlsMode {
    #[default]
    Auto,
    None,
    Left,
    Right,
}

/// Wayland translucent glass mode.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum GlassMode {
    #[default]
    Auto,
    On,
    Off,
}

/// Appearance, OS theme sync, glass overrides, and external `theme.toml` include (`[theme]`).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ThemeConfig {
    pub mode: ThemeMode,
    pub accent: String,
    pub glass_opacity: Option<f64>,
    pub glass_tint: String,
    pub font_family: String,
    pub include: String,
}

impl Default for ThemeConfig {
    fn default() -> Self {
        Self {
            mode: ThemeMode::System,
            accent: "system".to_owned(),
            glass_opacity: None,
            glass_tint: String::new(),
            font_family: String::new(),
            include: String::new(),
        }
    }
}

/// Active color scheme policy (`[theme] mode`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum ThemeMode {
    #[default]
    System,
    Dark,
    Light,
}

/// App icon choice (`[appearance]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct AppearanceConfig {
    pub app_icon: AppIconVariant,
    pub app_icon_desktop: bool,
}

impl Default for AppearanceConfig {
    fn default() -> Self {
        Self {
            app_icon: AppIconVariant::Carbon,
            app_icon_desktop: true,
        }
    }
}

/// Official Ravel app icon variants (`[appearance] app_icon`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum AppIconVariant {
    #[default]
    Carbon,
    Vapor,
    Slate,
    Indigo,
}

impl AppIconVariant {
    pub const ALL: [Self; 4] = [Self::Carbon, Self::Vapor, Self::Slate, Self::Indigo];

    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Carbon => "carbon",
            Self::Vapor => "vapor",
            Self::Slate => "slate",
            Self::Indigo => "indigo",
        }
    }
}

/// Tab lifecycle and group behavior (`[tabs]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct TabsConfig {
    pub collapsed_group_shows: CollapsedGroupShows,
    pub archive_after: String,
    pub middle_click: String,
    pub close_button_behavior: CloseButtonBehavior,
    pub show_close_on_active: bool,
    pub essential_glow: EssentialGlowMode,
    pub link_open_position: LinkOpenPosition,
    pub switch_on_middle_click: bool,
    pub inherit_folder: bool,
    pub hover_cards: bool,
    pub new_tab_page: NewTabPage,
    pub new_tab_url: String,
    pub start_page_layout: StartPageLayout,
    pub start_page_shortcut_labels: bool,
    pub start_page_shortcuts: StartPageShortcuts,
}

impl Default for TabsConfig {
    fn default() -> Self {
        Self {
            collapsed_group_shows: CollapsedGroupShows::Active,
            archive_after: "12h".to_owned(),
            middle_click: "below-source".to_owned(),
            close_button_behavior: CloseButtonBehavior::UnloadThenClose,
            show_close_on_active: false,
            essential_glow: EssentialGlowMode::Favicon,
            link_open_position: LinkOpenPosition::BelowActive,
            switch_on_middle_click: false,
            inherit_folder: true,
            hover_cards: true,
            new_tab_page: NewTabPage::StartPage,
            new_tab_url: String::new(),
            start_page_layout: StartPageLayout::Full,
            start_page_shortcut_labels: false,
            start_page_shortcuts: StartPageShortcuts::Essentials,
        }
    }
}

/// What New Tab and closing the last tab open (`[tabs] new_tab_page`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum NewTabPage {
    #[default]
    StartPage,
    Website,
    SearchBox,
}

/// Layout shown on Ravel's calm Start Page (`[tabs] start_page_layout`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum StartPageLayout {
    SearchOnly,
    SearchAndShortcuts,
    #[default]
    Full,
}

/// Which shortcuts row items appear on the Start Page (`[tabs] start_page_shortcuts`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum StartPageShortcuts {
    #[default]
    Essentials,
    Custom,
    Both,
}

/// Visual ring glow style for active Essential tiles (`[tabs] essential_glow`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum EssentialGlowMode {
    #[default]
    Favicon,
    Workspace,
    OsTheme,
    None,
}

/// Where middle-clicked / Ctrl+clicked links open (`[tabs] link_open_position`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum LinkOpenPosition {
    #[default]
    BelowActive,
    Bottom,
    Top,
}

/// Hover action button behavior on tab rows (`[tabs] close_button_behavior`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum CloseButtonBehavior {
    #[default]
    UnloadThenClose,
    Close,
}

/// Which child tabs stay visible under a collapsed Tab Group.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum CollapsedGroupShows {
    ActiveAndLoaded,
    #[default]
    Active,
    None,
}

/// Two-stage kernel tab freezing (`cgroup.freeze`) and Linux PSI 0-RAM discard (`[lifecycle]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct LifecycleConfig {
    pub enabled: bool,
    pub freeze_after: String,
    pub discard_after: String,
    pub psi_discard: bool,
    pub psi_level: PsiLevel,
    pub psi_stall_ms: u16,
    pub exempt_pinned: bool,
    pub exempt_audio: bool,
    /// Sites allowed to show notifications doze instead of freezing (RAV-48).
    pub notifications_doze: bool,
    /// Soft memory budget for Ravel itself (`"auto"`, `"off"`, or `<n>mb`/`<n>gb`, RAV-70).
    pub memory_budget: String,
    /// `[lifecycle.essentials]`: Essentials (default: freeze, never unload).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub essentials: Option<SleepKindConfig>,
    /// `[lifecycle.pinned]`: pinned tabs and tabs in folders (default: unload after 2h).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub pinned: Option<SleepKindConfig>,
    /// `[lifecycle.today]`: other tabs (default: unload after 15m).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub today: Option<SleepKindConfig>,
}

impl Default for LifecycleConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            freeze_after: "2m".to_owned(),
            discard_after: "15m".to_owned(),
            psi_discard: true,
            psi_level: PsiLevel::Some,
            psi_stall_ms: 100,
            exempt_pinned: true,
            exempt_audio: true,
            notifications_doze: true,
            memory_budget: "auto".to_owned(),
            essentials: None,
            pinned: None,
            today: None,
        }
    }
}

/// A tab kind's sleep default (`[lifecycle.essentials|pinned|today]`, RAV-48).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct SleepKindConfig {
    /// What Ravel may do to a hidden tab of this kind.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub sleep: Option<SleepLevel>,
    /// With `sleep = "unload"`: how long hidden before unloading (`<n>m|h|d`, 1 minute to 7 days).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub unload_after: Option<String>,
}

/// Tab sleep levels (RAV-48), loosest first.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum SleepLevel {
    AlwaysAwake,
    Doze,
    Freeze,
    Unload,
}

/// Minutes in a sleep duration (`<n>m`, `<n>h` or `<n>d`, from 1 minute to 7 days).
///
/// The one grammar shared with the shell (`RavelConfig::isValidSleepDuration`,
/// `SleepPolicy::parseDuration`): 1 to 6 ASCII digits, then `m`, `h` or `d`, no spaces.
#[must_use]
pub fn parse_sleep_duration_minutes(value: &str) -> Option<u64> {
    let unit = value.chars().last()?;
    let digits = &value[..value.len() - unit.len_utf8()];
    if digits.is_empty() || digits.len() > 6 || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let n: u64 = digits.parse().ok()?;
    let minutes = match unit {
        'm' => n,
        'h' => n.checked_mul(60)?,
        'd' => n.checked_mul(24 * 60)?,
        _ => return None,
    };
    (1..=7 * 24 * 60).contains(&minutes).then_some(minutes)
}

/// Explicit memory budget in MiB (`<n>mb` or `<n>gb`, from 512 MiB to 128 GiB, RAV-70).
///
/// The one grammar shared with the shell (`RavelConfig::parseMemoryBudgetMib`):
/// 1 to 6 ASCII digits, then `mb` or `gb`, no spaces.
#[must_use]
pub fn parse_memory_budget_mib(value: &str) -> Option<u64> {
    let (digits, mult) = if let Some(d) = value.strip_suffix("mb") {
        (d, 1u64)
    } else {
        (value.strip_suffix("gb")?, 1024u64)
    };
    if digits.is_empty() || digits.len() > 6 || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let n: u64 = digits.parse().ok()?;
    let mib = n.checked_mul(mult)?;
    (512..=128 * 1024).contains(&mib).then_some(mib)
}

/// Whether a `[lifecycle] memory_budget` value is valid (`"auto"`, `"off"`, or `<n>mb`/`<n>gb`).
#[must_use]
pub fn is_valid_memory_budget(value: &str) -> bool {
    value == "auto" || value == "off" || parse_memory_budget_mib(value).is_some()
}

/// Linux PSI memory pressure threshold class (`[lifecycle] psi_level`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum PsiLevel {
    #[default]
    Some,
    Full,
}

/// Command Palette and external OS launcher provider configuration (`[palette]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct PaletteConfig {
    pub enabled: bool,
    pub provider: PaletteProviderMode,
    pub disable_builtin_when_external: bool,
    pub shortcut: String,
}

impl Default for PaletteConfig {
    fn default() -> Self {
        Self {
            enabled: false,
            provider: PaletteProviderMode::Builtin,
            disable_builtin_when_external: true,
            shortcut: "Ctrl+K".to_owned(),
        }
    }
}

/// Supported command palette / OS launcher providers (`[palette] provider`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum PaletteProviderMode {
    #[default]
    Builtin,
    Auto,
    Runic,
    Walker,
    Vicinae,
    Fuzzel,
    Rofi,
    Wofi,
    Krunner,
    Tofi,
    Anyrun,
    None,
}

impl PaletteProviderMode {
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Builtin => "builtin",
            Self::Auto => "auto",
            Self::Runic => "runic",
            Self::Walker => "walker",
            Self::Vicinae => "vicinae",
            Self::Fuzzel => "fuzzel",
            Self::Rofi => "rofi",
            Self::Wofi => "wofi",
            Self::Krunner => "krunner",
            Self::Tofi => "tofi",
            Self::Anyrun => "anyrun",
            Self::None => "none",
        }
    }
}

/// Right-click "Send To Anything" context actions configuration (`[actions]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ActionsConfig {
    pub enabled: bool,
    pub disabled: Vec<String>,
}

impl Default for ActionsConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            disabled: Vec::new(),
        }
    }
}

/// Native password & TOTP autofill configuration (`[credentials]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct CredentialsConfig {
    pub enabled: bool,
    pub provider: CredentialsProviderMode,
    pub inline_popup: bool,
    pub fill_totp: bool,
}

impl Default for CredentialsConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            provider: CredentialsProviderMode::Auto,
            inline_popup: true,
            fill_totp: true,
        }
    }
}

/// Supported native password manager providers (`[credentials] provider`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum CredentialsProviderMode {
    #[default]
    Auto,
    #[serde(rename = "1password")]
    OnePassword,
    SecretService,
    Bitwarden,
    #[serde(rename = "keepassxc")]
    KeePassXc,
    Pass,
    None,
}

impl CredentialsProviderMode {
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::OnePassword => "1password",
            Self::SecretService => "secret-service",
            Self::Bitwarden => "bitwarden",
            Self::KeePassXc => "keepassxc",
            Self::Pass => "pass",
            Self::None => "none",
        }
    }
}

/// Motion / animation scaling configuration (`[motion]`).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct MotionConfig {
    pub mode: MotionMode,
    /// How much springs overshoot as they settle (RAV-53 §4.1). Ignored while motion is reduced.
    pub bounce: MotionBounce,
}

/// Animation scaling preset.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum MotionMode {
    /// Follow the desktop's reduce-animations setting (GNOME `enable-animations`,
    /// KDE `AnimationDurationFactor`); the shell resolves it to `full` or `reduced` (RAV-53 Q1).
    #[default]
    System,
    Full,
    Reduced,
    Off,
}

/// Spring overshoot level (`motion.bounce`, RAV-53 Q4).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum MotionBounce {
    None,
    #[default]
    Subtle,
    Playful,
}

/// Scrolling behavior configuration (`[scrolling]`, RAV-85).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ScrollingConfig {
    pub smooth: bool,
}

impl Default for ScrollingConfig {
    fn default() -> Self {
        Self { smooth: true }
    }
}

/// Media playback, mini player, MPRIS D-Bus, and Auto-PiP configuration (`[media]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct MediaConfig {
    pub auto_pip: bool,
    pub mini_player: bool,
    pub mpris: bool,
    /// Tuck the sidebar player away while its tab is on screen (RAV-62).
    pub hide_when_watching: bool,
    /// What playing media does when you switch to another Space (RAV-62).
    pub playing_elsewhere: MediaPlayingElsewhere,
    /// Whether paused media from another Space shows in the player (RAV-62).
    pub paused_elsewhere: MediaPausedElsewhere,
    /// Whether a tab paused and left gets a sidebar player card (RAV-62).
    pub left_paused: MediaLeftPaused,
    /// How long paused media stays in the player (RAV-62).
    pub keep_paused: MediaKeepPaused,
}

impl Default for MediaConfig {
    fn default() -> Self {
        Self {
            auto_pip: true,
            mini_player: true,
            mpris: true,
            hide_when_watching: true,
            playing_elsewhere: MediaPlayingElsewhere::default(),
            paused_elsewhere: MediaPausedElsewhere::default(),
            left_paused: MediaLeftPaused::default(),
            keep_paused: MediaKeepPaused::default(),
        }
    }
}

/// `media.playing_elsewhere` (RAV-62).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum MediaPlayingElsewhere {
    /// Keeps playing; the player shows it in every Space.
    #[default]
    Follow,
    /// Keeps playing; the player shows it only in its own Space.
    Stay,
    /// Leaving the Space pauses it (Picture-in-Picture keeps playing).
    Pause,
}

/// `media.paused_elsewhere` (RAV-62).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum MediaPausedElsewhere {
    #[default]
    Stay,
    Follow,
}

/// `media.left_paused` (RAV-62): whether a tab you pause and switch away from gets a sidebar player card.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum MediaLeftPaused {
    #[default]
    Show,
    Hide,
}

/// `media.keep_paused` (RAV-62).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum MediaKeepPaused {
    #[default]
    #[serde(rename = "dismissed")]
    UntilDismissed,
    #[serde(rename = "1h")]
    OneHour,
    #[serde(rename = "1d")]
    OneDay,
    #[serde(rename = "off")]
    Off,
}

/// Switches for the shared rules file (`[rules]`, RAV-48 step 5). They live in `config.toml`, never
/// in `rules.toml`, so a rules file can't turn on its own powers.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct RulesConfig {
    /// `false` ignores `rules.toml` and `rules.d/` entirely (a kill switch).
    pub enabled: bool,
    /// `run` hooks (not applied yet). Also needs `[automation] enabled = true` and a one-time
    /// approval per command.
    pub allow_run: bool,
    /// Editor argv for "Open in editor", with `{file}` and `{line}`; empty = `xdg-open`.
    pub editor: Vec<String>,
}

impl Default for RulesConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            allow_run: false,
            editor: Vec::new(),
        }
    }
}

/// Where user-clicked links to another site open (`[peek]` `pinned_links`, `tab_links`, `sites`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum PeekLinkTarget {
    #[default]
    Peek,
    Normal,
}

/// Little Arc floating Wayland Peek (Mini Ravel) window configuration (`[peek]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct PeekConfig {
    pub enabled: bool,
    pub open_external_links_in_peek: bool,
    pub new_tab_links: bool,
    pub pinned_links: PeekLinkTarget,
    pub tab_links: PeekLinkTarget,
    pub sites: BTreeMap<String, PeekLinkTarget>,
}

impl Default for PeekConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            open_external_links_in_peek: true,
            new_tab_links: true,
            pinned_links: PeekLinkTarget::Peek,
            tab_links: PeekLinkTarget::Normal,
            sites: BTreeMap::new(),
        }
    }
}

/// Default search engine preset (`[search] engine`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum SearchEngine {
    #[default]
    Duckduckgo,
    Kagi,
    Google,
    Brave,
    Startpage,
    Perplexity,
    Custom,
}

/// Address bar search settings (`[search]`).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct SearchConfig {
    pub engine: SearchEngine,
    pub custom_url: String,
}

/// Per-domain and 1-click fallback browser escape hatch (`[fallback]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct FallbackConfig {
    /// Target browser launcher. Accepted forms (resolved in order by the shell):
    /// 1. `"auto"` follows the desktop's default `https`
    ///    handler when discovered and auto-eligible, else the priority list (never Ravel or Ladybird).
    /// 2. Desktop entry ID ending in `.desktop` with no `/` (e.g. `"ardia-nightly.desktop"`,
    ///    `"app.zen_browser.zen.desktop"`).
    /// 3. Absolute/relative executable path (e.g. `"/run/current-system/sw/bin/helium"`).
    /// 4. Multi-token command line (e.g. `"flatpak run org.mozilla.firefox"`), split with
    ///    argv semantics (shells rejected; `%u` substituted or URL appended).
    /// 5. Bare executable name resolved on `$PATH` (e.g. `"firefox"`).
    pub browser: String,
    pub domains: Vec<String>,
    pub auto_redirect: bool,
}

impl Default for FallbackConfig {
    fn default() -> Self {
        Self {
            browser: "auto".to_owned(),
            domains: Vec::new(),
            auto_redirect: true,
        }
    }
}

/// Keyboard shortcut overrides (`[keys]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct KeysConfig {
    pub toggle_sidebar: String,
    pub workspace_prev: String,
    pub workspace_next: String,
    pub workspace_n: String,
}

impl Default for KeysConfig {
    fn default() -> Self {
        Self {
            toggle_sidebar: "Ctrl+Shift+S".to_owned(),
            workspace_prev: "Ctrl+Alt+Left".to_owned(),
            workspace_next: "Ctrl+Alt+Right".to_owned(),
            workspace_n: "Alt+{n}".to_owned(),
        }
    }
}

/// Declarative per-site Boosts (`~/.config/ravel/boosts/`) configuration (`[boosts]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct BoostsConfig {
    pub enabled: bool,
    pub allow_js: bool,
    pub disabled_domains: Vec<String>,
}

impl Default for BoostsConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            allow_js: false,
            disabled_domains: Vec::new(),
        }
    }
}

/// Built-in Vim link hints (`f` / `F` / `Esc`) configuration (`[vim]`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct VimConfig {
    pub enabled: bool,
    pub hint_chars: String,
}

impl Default for VimConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            hint_chars: DEFAULT_VIM_HINT_CHARS.to_owned(),
        }
    }
}

/// Reader Mode appearance (`[reader]`).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ReaderConfig {
    pub theme: ReaderTheme,
    pub font: ReaderFont,
    pub font_size: u8,
    pub max_width: u16,
    pub line_height: f64,
}

impl Default for ReaderConfig {
    fn default() -> Self {
        Self {
            theme: ReaderTheme::Match,
            font: ReaderFont::Serif,
            font_size: 18,
            max_width: 680,
            line_height: 1.65,
        }
    }
}

/// Reader Mode surface color scheme (`[reader] theme`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ReaderTheme {
    #[default]
    Match,
    Light,
    Dark,
    Sepia,
}

/// Reader Mode typeface choice (`[reader] font`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ReaderFont {
    Sans,
    #[default]
    Serif,
    Mono,
}

/// Workspace defaults.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct WorkspacesConfig {
    pub default_workspace: String,
}

impl Default for WorkspacesConfig {
    fn default() -> Self {
        Self {
            default_workspace: "Default".to_owned(),
        }
    }
}

/// Offline ad, tracker, and cookie-banner blocking configuration (`[privacy]`, RAV-71).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct PrivacyConfig {
    /// Block ads and tracking scripts using bundled offline EasyList + EasyPrivacy rules.
    pub block_ads_and_trackers: bool,
    /// Hide cookie consent banners using the bundled offline EasyList Cookie list.
    pub hide_cookie_popups: bool,
    /// Opt-in daily background refresh of block lists (off by default).
    pub update_lists_daily: bool,
    /// Exact hostnames (including `localhost` and IPv4 addresses) where blocking is turned off.
    pub allowed_sites: Vec<String>,
}

impl Default for PrivacyConfig {
    fn default() -> Self {
        Self {
            block_ads_and_trackers: true,
            hide_cookie_popups: true,
            update_lists_daily: false,
            allowed_sites: Vec::new(),
        }
    }
}

/// Local Unix socket and automation kill switch configuration.
///
/// Defaults strictly to `enabled = false` (no socket, no agent access, zero AI UI).
/// `automation_space_enabled` defaults to `true` so existing enabled automation setups
/// keep their dedicated Automation Space until the user toggles it off in Settings.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct AutomationConfig {
    pub enabled: bool,
    pub automation_space_enabled: bool,
    pub default_trust: AutomationTrust,
    pub allow_agent_auth: bool,
    #[serde(default = "default_automation_upload_folders")]
    pub upload_folders: Vec<String>,
    #[serde(default)]
    pub spaces: BTreeMap<String, SpaceAutomationConfig>,
}

impl Default for AutomationConfig {
    fn default() -> Self {
        Self {
            enabled: false,
            automation_space_enabled: true,
            default_trust: AutomationTrust::Off,
            allow_agent_auth: false,
            upload_folders: default_automation_upload_folders(),
            spaces: BTreeMap::new(),
        }
    }
}

/// Per-Space automation access policy (`[automation.spaces.<space_id>]`).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct SpaceAutomationConfig {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub agent_mode: Option<AgentMode>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub trust: Option<AutomationTrust>,
    #[serde(default)]
    pub allow_agent_auth: bool,
    #[serde(default)]
    pub allow_silent_upload: bool,
    /// Restrict access to explicitly admitted live tab instances.
    pub shared_only: bool,
    #[serde(default)]
    pub allowed_domains: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub logins: Option<AutomationLogins>,
    /// Which websites agents may open in this Space (`"allowed-only"` default, or `"public"`).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub web: Option<AutomationWeb>,
}

/// Rendering preference only. Never participates in access decisions.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum AgentMode {
    Smart,
    Lightweight,
    Interactive,
    Visual,
}

/// Per-Space agent web access (`[automation.spaces.<id>] web`).
///
/// * `allowed-only` (default): agents only reach sites in `allowed_domains`.
/// * `public`: agents may also open and read any **public** `http(s)` site, logged out,
///   in a fresh throwaway profile (never the user's sessions). Local, private and
///   internal addresses stay blocked. Signed-in reads still require `allowed_domains`.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum AutomationWeb {
    #[default]
    AllowedOnly,
    Public,
}

impl AutomationWeb {
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::AllowedOnly => "allowed-only",
            Self::Public => "public",
        }
    }
}

/// Resolved effective automation policy for a Space after applying global defaults and kill switch.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EffectiveSpaceAutomation {
    pub trust: AutomationTrust,
    pub allow_agent_auth: bool,
    pub configured_allow_agent_auth: bool,
    pub shared_only: bool,
    pub allowed_domains: Vec<String>,
    pub logins: AutomationLogins,
    /// True only when `web = "public"`, the global kill switch is on, and trust is not `off`.
    pub public_web: bool,
    pub has_explicit_policy: bool,
}

impl EffectiveSpaceAutomation {
    #[must_use]
    pub const fn effective_logins_str(&self) -> &'static str {
        match self.logins {
            AutomationLogins::Own => "own",
            AutomationLogins::Sandboxed => "sandboxed",
            AutomationLogins::Shared => {
                if self.configured_allow_agent_auth {
                    "shared"
                } else {
                    "off"
                }
            }
        }
    }
}

/// Space ID of the dedicated Automation Space.
pub const AUTOMATION_SPACE_KEY: &str = "automation";

/// Per-Space login/cookie isolation mode (`[automation.spaces.<id>] logins`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum AutomationLogins {
    #[default]
    Shared,
    Sandboxed,
    /// The Space's own logins, kept between restarts (RAV-130; the Automation Space only for now).
    Own,
}

impl AutomationLogins {
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Shared => "shared",
            Self::Sandboxed => "sandboxed",
            Self::Own => "own",
        }
    }

    /// True when the Space's pages never use the person's own logins.
    #[must_use]
    pub const fn is_separate(self) -> bool {
        matches!(self, Self::Sandboxed | Self::Own)
    }
}

/// Per-workspace automation trust tier.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum AutomationTrust {
    #[default]
    Off,
    ReadOnly,
    FullControl,
}

impl AutomationTrust {
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Off => "off",
            Self::ReadOnly => "read-only",
            Self::FullControl => "full-control",
        }
    }
}

/// Indicates whether configuration came from disk or built-in defaults.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConfigSource {
    File,
    Defaults,
}

/// Result of loading configuration from a path.
#[derive(Debug, Clone, PartialEq)]
pub struct LoadedConfig {
    pub config: RavelConfig,
    pub path: PathBuf,
    pub source: ConfigSource,
    /// Unknown sections/fields ignored during forward-compatible runtime loading.
    /// Always empty for strict loading (`load_from_path`).
    pub warnings: Vec<String>,
}

impl LoadedConfig {
    /// Returns a single concise stderr warning string naming any ignored unknown config entries.
    #[must_use]
    pub fn warning_message(&self) -> Option<String> {
        format_config_warnings(&self.path, &self.warnings)
    }
}

/// Errors encountered while reading, parsing, or validating configuration.
#[derive(Debug, Error)]
pub enum ConfigError {
    #[error("failed to read config file {path}: {source}")]
    Io {
        path: PathBuf,
        #[source]
        source: io::Error,
    },
    #[error("failed to parse config TOML: {0}")]
    Parse(#[from] toml::de::Error),
    #[error("invalid configuration: {0}")]
    Validation(String),
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rendering_choice_cannot_enable_access() {
        for (value, expected) in [
            ("smart", AgentMode::Smart),
            ("lightweight", AgentMode::Lightweight),
            ("interactive", AgentMode::Interactive),
            ("visual", AgentMode::Visual),
        ] {
            let raw = format!("[automation.spaces.work]\nagent_mode = '{value}'");
            let cfg = RavelConfig::from_toml_str(&raw).unwrap();
            assert_eq!(cfg.automation.spaces["work"].agent_mode, Some(expected));
            assert!(!cfg.automation.enabled);
            assert_eq!(
                cfg.effective_space_automation("work").trust,
                AutomationTrust::Off
            );
            let roundtrip = toml::to_string(&cfg).unwrap();
            let parsed = RavelConfig::from_toml_str(&roundtrip).unwrap();
            assert_eq!(parsed.automation.spaces["work"].agent_mode, Some(expected));
        }
        // Invalid enum values and wrong types are rejected in both strict and compat loaders.
        for bad in [
            "[automation.spaces.work]\nagent_mode = 'control'",
            "[automation.spaces.work]\nagent_mode = 'Smart'",
            "[automation.spaces.work]\nagent_mode = ''",
            "[automation.spaces.work]\nagent_mode = true",
            "[automation.spaces.work]\nagent_mode = 1",
        ] {
            assert!(RavelConfig::from_toml_str(bad).is_err(), "strict: {bad}");
            assert!(
                RavelConfig::from_toml_bytes_compat(bad.as_bytes()).is_err(),
                "compat: {bad}"
            );
        }
        // Omitting agent_mode leaves Space preference unset so runtime defaults apply cleanly.
        let unset =
            RavelConfig::from_toml_str("[automation.spaces.automation]\ntrust = 'read-only'\n")
                .unwrap();
        assert_eq!(unset.automation.spaces["automation"].agent_mode, None);
    }

    #[test]
    fn selective_visibility_is_independent_of_access_level() {
        let cfg = RavelConfig::from_toml_str(
            "[automation]\nenabled = true\n[automation.spaces.work]\nshared_only = true\ntrust = 'read-only'\nweb = 'public'\n",
        )
        .unwrap();
        assert!(RavelConfig::from_toml_str("[automation.spaces.work]\nshared_only = 1").is_err());
        let eff = cfg.effective_space_automation("work");
        assert!(eff.shared_only && !eff.public_web);
        assert_eq!(eff.trust, AutomationTrust::ReadOnly);
        assert!(!cfg.effective_space_automation("elsewhere").shared_only);
    }

    #[test]
    fn defaults_disable_automation_and_agent_auth() {
        let cfg = RavelConfig::default();
        assert!(!cfg.automation.enabled);
        assert_eq!(cfg.automation.default_trust, AutomationTrust::Off);
        assert!(!cfg.automation.allow_agent_auth);
        assert_eq!(cfg.chrome.mode, ChromeMode::Sidebar);
        assert!(cfg.zero_chrome.command_bar);
        assert_eq!(cfg.sidebar.width, 308);
        assert_eq!(cfg.sidebar.density, SidebarDensity::Default);
        assert_eq!(cfg.sidebar.new_tab_position, NewTabPosition::Bottom);
        assert_eq!(
            cfg.sidebar.stack_popover_trigger,
            StackPopoverTrigger::Click
        );
        assert_eq!(cfg.tabs.collapsed_group_shows, CollapsedGroupShows::Active);
        assert_eq!(
            cfg.tabs.close_button_behavior,
            CloseButtonBehavior::UnloadThenClose
        );
        assert!(!cfg.tabs.show_close_on_active);
        assert_eq!(cfg.window.controls, WindowControlsMode::Auto);
        assert_eq!(cfg.window.glass, GlassMode::Auto);
        assert_eq!(cfg.window.inset, 6);
        assert_eq!(cfg.window.radius, 10);
        assert_eq!(cfg.motion.mode, MotionMode::System);
        assert_eq!(cfg.motion.bounce, MotionBounce::Subtle);
        assert!(cfg.media.auto_pip);
        assert!(cfg.media.mini_player);
        assert!(cfg.media.mpris);
        assert!(cfg.peek.enabled);
        assert!(cfg.peek.open_external_links_in_peek);
        assert!(cfg.peek.new_tab_links);
        assert_eq!(cfg.theme.mode, ThemeMode::System);
        assert_eq!(cfg.theme.accent, "system");
        assert!(cfg.theme.glass_opacity.is_none());
        assert!(cfg.theme.glass_tint.is_empty());
        assert!(cfg.theme.font_family.is_empty());
        assert!(cfg.theme.include.is_empty());
        assert_eq!(cfg.tabs.essential_glow, EssentialGlowMode::Favicon);
        assert_eq!(cfg.tabs.link_open_position, LinkOpenPosition::BelowActive);
        assert!(!cfg.tabs.switch_on_middle_click);
        assert!(cfg.tabs.inherit_folder);
        assert!(cfg.tabs.hover_cards);
        assert_eq!(cfg.tabs.new_tab_page, NewTabPage::StartPage);
        assert!(cfg.tabs.new_tab_url.is_empty());
        assert_eq!(cfg.tabs.start_page_layout, StartPageLayout::Full);
        assert!(!cfg.tabs.start_page_shortcut_labels);
        assert_eq!(
            cfg.tabs.start_page_shortcuts,
            StartPageShortcuts::Essentials
        );
        assert!(cfg.lifecycle.enabled);
        assert_eq!(cfg.lifecycle.freeze_after, "2m");
        assert_eq!(cfg.lifecycle.discard_after, "15m");
        assert!(cfg.lifecycle.psi_discard);
        assert_eq!(cfg.lifecycle.psi_level, PsiLevel::Some);
        assert_eq!(cfg.lifecycle.psi_stall_ms, 100);
        assert!(cfg.lifecycle.exempt_pinned);
        assert!(cfg.lifecycle.exempt_audio);
        assert_eq!(cfg.lifecycle.memory_budget, "auto");
        assert!(!cfg.chrome.allow_custom_qml);
        assert!(!cfg.palette.enabled);
        assert_eq!(cfg.palette.provider, PaletteProviderMode::Builtin);
        assert!(cfg.palette.disable_builtin_when_external);
        assert_eq!(cfg.palette.shortcut, "Ctrl+K");
        assert!(cfg.actions.enabled);
        assert!(cfg.actions.disabled.is_empty());
        assert!(cfg.credentials.enabled);
        assert_eq!(cfg.credentials.provider, CredentialsProviderMode::Auto);
        assert!(cfg.credentials.inline_popup);
        assert!(cfg.credentials.fill_totp);
        assert_eq!(cfg.fallback.browser, "auto");
        assert!(cfg.fallback.domains.is_empty());
        assert!(cfg.fallback.auto_redirect);
        assert_eq!(cfg.workspaces.default_workspace, "Default");
    }

    #[test]
    fn parses_rav4_sidebar_window_tabs_motion_sections() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [sidebar]
            side = "right"
            width = 280
            collapsed = true
            density = "compact"
            new_tab_position = "top"
            stack_popover_trigger = "hover"

            [window]
            controls = "left"
            glass = "off"
            inset = 8
            radius = 12

            [tabs]
            collapsed_group_shows = "active"
            archive_after = "24h"
            middle_click = "below-source"
            close_button_behavior = "close"
            show_close_on_active = true

            [motion]
            mode = "reduced"
            "#,
        )
        .expect("parse RAV-4 config sections");

        assert_eq!(cfg.sidebar.side, SidebarPosition::Right);
        assert_eq!(cfg.sidebar.width, 280);
        assert!(cfg.sidebar.collapsed);
        assert_eq!(cfg.sidebar.density, SidebarDensity::Compact);
        assert_eq!(cfg.sidebar.new_tab_position, NewTabPosition::Top);
        assert_eq!(
            cfg.sidebar.stack_popover_trigger,
            StackPopoverTrigger::Hover
        );
        assert_eq!(cfg.window.controls, WindowControlsMode::Left);
        assert_eq!(cfg.window.glass, GlassMode::Off);
        assert_eq!(cfg.window.inset, 8);
        assert_eq!(cfg.window.radius, 12);
        assert_eq!(cfg.tabs.collapsed_group_shows, CollapsedGroupShows::Active);
        assert_eq!(cfg.tabs.close_button_behavior, CloseButtonBehavior::Close);
        assert!(cfg.tabs.show_close_on_active);
        assert_eq!(cfg.motion.mode, MotionMode::Reduced);
    }

    #[test]
    fn only_space_ids_grant_authority() {
        let cfg = RavelConfig::from_toml_str("[automation]\nenabled=true\ndefault_trust='read-only'\n[automation.spaces.work_space]\nallow_agent_auth=true").unwrap();
        assert!(
            !cfg.effective_space_automation("Work Space")
                .allow_agent_auth
        );
        assert!(
            cfg.effective_space_automation("automation")
                .allow_agent_auth
        );
        assert!(
            cfg.effective_space_automation("work_space")
                .allow_agent_auth
        );
    }

    #[test]
    fn kill_switch_overrides_allow_agent_auth() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = false
            allow_agent_auth = true
            [automation.spaces.work]
            trust = "read-only"
            allow_agent_auth = true
            "#,
        )
        .expect("parse valid config");
        assert!(!cfg.automation.enabled);
        assert!(cfg.automation.allow_agent_auth);
        let work = cfg.effective_space_automation("work");
        assert!(work.configured_allow_agent_auth);
        assert!(!work.allow_agent_auth);
    }

    #[test]
    fn refuses_non_regular_config_without_waiting_for_a_writer() {
        use std::os::unix::ffi::OsStrExt;
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join("config.toml");
        let path = std::ffi::CString::new(file.as_os_str().as_bytes()).unwrap();
        // SAFETY: the path is NUL-terminated and lives through mkfifo.
        assert_eq!(unsafe { libc::mkfifo(path.as_ptr(), 0o600) }, 0);
        assert!(read_config_file(&file).is_err());
    }

    #[test]
    fn loads_defaults_when_file_is_missing() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing = dir.path().join("config.toml");
        let loaded = RavelConfig::load_from_path(&missing).expect("load missing config");
        assert_eq!(loaded.source, ConfigSource::Defaults);
        assert!(!loaded.config.automation.enabled);
    }

    #[test]
    fn parses_custom_config_file() {
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(
            &path,
            r#"
            [chrome]
            mode = "none"
            sidebar_position = "right"

            [workspaces]
            default_workspace = "Research"

            [automation]
            enabled = true
            default_trust = "read-only"
            allow_agent_auth = false
            "#,
        )
        .expect("write config");

        let loaded = RavelConfig::load_from_path(&path).expect("load config");
        assert_eq!(loaded.source, ConfigSource::File);
        assert_eq!(loaded.config.chrome.mode, ChromeMode::None);
        assert_eq!(
            loaded.config.chrome.sidebar_position,
            SidebarPosition::Right
        );
        assert_eq!(loaded.config.workspaces.default_workspace, "Research");
        assert!(loaded.config.automation.enabled);
        assert_eq!(
            loaded.config.automation.default_trust,
            AutomationTrust::ReadOnly
        );
    }

    #[test]
    fn rejects_empty_default_workspace() {
        let err = RavelConfig::from_toml_str(
            r#"
            [workspaces]
            default_workspace = "   "
            "#,
        )
        .expect_err("must reject blank workspace name");
        assert!(matches!(err, ConfigError::Validation(_)));
    }

    #[test]
    fn rejects_unknown_config_fields_and_typos() {
        let typo_automation = RavelConfig::from_toml_str(
            r#"
            [automation]
            enable = true
            "#,
        )
        .expect_err("must fail fast on typo 'enable' instead of 'enabled'");
        assert!(matches!(typo_automation, ConfigError::Parse(_)));
        assert!(typo_automation.to_string().contains("unknown field"));

        let unknown_section = RavelConfig::from_toml_str(
            r#"
            [automations]
            enabled = true
            "#,
        )
        .expect_err("must reject unknown top-level section");
        assert!(matches!(unknown_section, ConfigError::Parse(_)));

        let typo_chrome = RavelConfig::from_toml_str(
            r#"
            [chrome]
            sidebar = "left"
            "#,
        )
        .expect_err("must reject unknown chrome field");
        assert!(matches!(typo_chrome, ConfigError::Parse(_)));
    }

    #[test]
    fn shared_config_fixtures_match_shell_schema_and_bounds() {
        let fixtures_dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures");

        let valid = RavelConfig::load_from_path(&fixtures_dir.join("config-valid.toml"))
            .expect("shared config-valid.toml must parse cleanly");
        assert_eq!(valid.source, ConfigSource::File);
        assert_eq!(valid.config.chrome.mode, ChromeMode::Sidebar);
        assert!(!valid.config.zero_chrome.command_bar);
        assert_eq!(valid.config.sidebar.side, SidebarPosition::Right);
        assert_eq!(valid.config.sidebar.width, 290);
        assert!(valid.config.sidebar.collapsed);
        assert_eq!(valid.config.sidebar.density, SidebarDensity::Compact);
        assert_eq!(valid.config.sidebar.new_tab_position, NewTabPosition::Top);
        assert_eq!(
            valid.config.sidebar.stack_popover_trigger,
            StackPopoverTrigger::Hover
        );
        assert_eq!(valid.config.window.controls, WindowControlsMode::Left);
        assert_eq!(valid.config.window.glass, GlassMode::Off);
        assert_eq!(valid.config.window.inset, 8);
        assert_eq!(valid.config.window.radius, 12);
        assert_eq!(
            valid.config.tabs.collapsed_group_shows,
            CollapsedGroupShows::Active
        );
        assert_eq!(
            valid.config.tabs.close_button_behavior,
            CloseButtonBehavior::Close
        );
        assert!(valid.config.tabs.show_close_on_active);
        assert_eq!(valid.config.motion.mode, MotionMode::Reduced);
        assert!(!valid.config.media.auto_pip);
        assert!(valid.config.media.mini_player);
        assert!(!valid.config.media.mpris);
        assert!(valid.config.peek.enabled);
        assert!(!valid.config.peek.open_external_links_in_peek);
        assert_eq!(valid.config.theme.mode, ThemeMode::System);
        assert_eq!(valid.config.theme.accent, "#7AA2F7");
        assert_eq!(valid.config.theme.glass_opacity, Some(0.82));
        assert_eq!(valid.config.theme.glass_tint, "#181926");
        assert_eq!(valid.config.theme.font_family, "Inter");
        assert!(valid.config.theme.include.is_empty());
        assert_eq!(valid.config.appearance.app_icon, AppIconVariant::Indigo);
        assert!(!valid.config.appearance.app_icon_desktop);
        assert_eq!(valid.config.tabs.essential_glow, EssentialGlowMode::OsTheme);
        assert_eq!(
            valid.config.tabs.link_open_position,
            LinkOpenPosition::BelowActive
        );
        assert!(valid.config.tabs.inherit_folder);
        assert!(valid.config.tabs.hover_cards);
        assert_eq!(valid.config.fallback.browser, "firefox");
        assert_eq!(
            valid.config.fallback.domains,
            vec!["netflix.com".to_owned(), "*.spotify.com".to_owned()]
        );
        assert!(valid.config.fallback.auto_redirect);
        assert_eq!(valid.config.workspaces.default_workspace, "Work");
        assert!(!valid.config.privacy.block_ads_and_trackers);
        assert!(valid.config.privacy.hide_cookie_popups);
        assert!(!valid.config.privacy.update_lists_daily);
        assert_eq!(
            valid.config.privacy.allowed_sites,
            vec!["news.example.com".to_owned(), "192.168.1.20".to_owned()]
        );
        assert!(!valid.config.automation.enabled);

        let invalid_top_chrome =
            RavelConfig::load_from_path(&fixtures_dir.join("config-invalid.toml"))
                .expect_err("shared config-invalid.toml must be rejected");
        assert!(matches!(invalid_top_chrome, ConfigError::Parse(_)));

        let invalid_bounds =
            RavelConfig::load_from_path(&fixtures_dir.join("config-invalid-bounds.toml"))
                .expect_err("shared config-invalid-bounds.toml must be rejected");
        assert!(matches!(invalid_bounds, ConfigError::Validation(_)));
    }

    #[test]
    fn rejects_uppercase_sections_keys_enums_and_booleans() {
        for (label, toml_str) in [
            ("uppercase section", "[Sidebar]\nwidth = 280\n"),
            ("uppercase key", "[sidebar]\nDensity = \"compact\"\n"),
            ("uppercase enum", "[sidebar]\ndensity = \"Compact\"\n"),
            ("uppercase bool", "[sidebar]\ncollapsed = TRUE\n"),
            ("uppercase glass", "[window]\nglass = \"Off\"\n"),
            (
                "uppercase zero_chrome section",
                "[Zero_Chrome]\ncommand_bar = false\n",
            ),
            (
                "uppercase zero_chrome key",
                "[zero_chrome]\nCommand_Bar = false\n",
            ),
            (
                "uppercase zero_chrome bool",
                "[zero_chrome]\ncommand_bar = TRUE\n",
            ),
            (
                "uppercase appearance enum",
                "[appearance]\napp_icon = \"Slate\"\n",
            ),
        ] {
            let err = RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
            assert!(matches!(err, ConfigError::Parse(_)));
        }

        let bad_zero_chrome_field = RavelConfig::from_toml_str("[zero_chrome]\nunknown = true\n")
            .expect_err("must reject unknown field in [zero_chrome]");
        assert!(matches!(bad_zero_chrome_field, ConfigError::Parse(_)));

        let zero_chrome_cfg = RavelConfig::from_toml_str(
            r#"
            [chrome]
            mode = "none"

            [zero_chrome]
            command_bar = false
            "#,
        )
        .expect("parse zero-chrome config");
        assert_eq!(zero_chrome_cfg.chrome.mode, ChromeMode::None);
        assert!(!zero_chrome_cfg.zero_chrome.command_bar);
        assert!(
            !zero_chrome_cfg.automation.enabled,
            "zero-chrome mode must never implicitly enable automation"
        );

        let bad_archive = RavelConfig::from_toml_str("[tabs]\narchive_after = \"2h\"\n")
            .expect_err("must reject unsupported tabs.archive_after value");
        assert!(matches!(bad_archive, ConfigError::Validation(_)));

        let bad_close_behavior =
            RavelConfig::from_toml_str("[tabs]\nclose_button_behavior = \"unload\"\n")
                .expect_err("must reject invalid tabs.close_button_behavior");
        assert!(matches!(bad_close_behavior, ConfigError::Parse(_)));

        let upper_close_behavior =
            RavelConfig::from_toml_str("[tabs]\nclose_button_behavior = \"Close\"\n")
                .expect_err("must reject uppercase tabs.close_button_behavior");
        assert!(matches!(upper_close_behavior, ConfigError::Parse(_)));

        let upper_show_close = RavelConfig::from_toml_str("[tabs]\nshow_close_on_active = TRUE\n")
            .expect_err("must reject uppercase tabs.show_close_on_active");
        assert!(matches!(upper_show_close, ConfigError::Parse(_)));

        for (label, toml_str) in [
            ("uppercase media section", "[Media]\nauto_pip = false\n"),
            ("uppercase media key", "[media]\nAuto_Pip = false\n"),
            ("uppercase media bool", "[media]\nauto_pip = FALSE\n"),
            ("unknown media field", "[media]\npip_size = 420\n"),
        ] {
            let err = RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
            assert!(matches!(err, ConfigError::Parse(_)));
        }

        let media_cfg = RavelConfig::from_toml_str(
            r#"
            [media]
            auto_pip = false
            mini_player = false
            mpris = true
            "#,
        )
        .expect("parse [media] config");
        assert!(!media_cfg.media.auto_pip);
        assert!(!media_cfg.media.mini_player);
        assert!(media_cfg.media.mpris);
        assert!(media_cfg.media.hide_when_watching);
        assert_eq!(
            media_cfg.media.playing_elsewhere,
            MediaPlayingElsewhere::Follow
        );
        assert_eq!(media_cfg.media.paused_elsewhere, MediaPausedElsewhere::Stay);
        assert_eq!(media_cfg.media.left_paused, MediaLeftPaused::Show);
        assert_eq!(media_cfg.media.keep_paused, MediaKeepPaused::UntilDismissed);

        for (label, toml_str) in [
            ("uppercase peek section", "[Peek]\nenabled = false\n"),
            ("uppercase peek key", "[peek]\nEnabled = false\n"),
            (
                "uppercase peek external key",
                "[peek]\nOpen_External_Links_In_Peek = false\n",
            ),
            ("uppercase peek bool", "[peek]\nenabled = FALSE\n"),
            (
                "uppercase peek external bool",
                "[peek]\nopen_external_links_in_peek = TRUE\n",
            ),
            ("unknown peek field", "[peek]\nwidth = 960\n"),
        ] {
            let err = RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
            assert!(matches!(err, ConfigError::Parse(_)));
        }

        let peek_cfg = RavelConfig::from_toml_str(
            r#"
            [peek]
            enabled = false
            open_external_links_in_peek = false
            new_tab_links = false
            "#,
        )
        .expect("parse [peek] config");
        assert!(!peek_cfg.peek.enabled);
        assert!(!peek_cfg.peek.open_external_links_in_peek);
        assert!(!peek_cfg.peek.new_tab_links);
        assert_eq!(peek_cfg.peek.pinned_links, PeekLinkTarget::Peek);
        assert_eq!(peek_cfg.peek.tab_links, PeekLinkTarget::Normal);
        assert!(peek_cfg.peek.sites.is_empty());

        let peek_links_cfg = RavelConfig::from_toml_str(
            r#"
            [peek]
            pinned_links = "normal"
            tab_links = "peek"

            [peek.sites]
            "example.com" = "normal"
            "sub.example.org" = "peek"
            "localhost" = "peek"
            "127.0.0.1" = "normal"
            "#,
        )
        .expect("parse [peek] link routing config");
        assert_eq!(peek_links_cfg.peek.pinned_links, PeekLinkTarget::Normal);
        assert_eq!(peek_links_cfg.peek.tab_links, PeekLinkTarget::Peek);
        assert_eq!(
            peek_links_cfg.peek.sites.get("example.com"),
            Some(&PeekLinkTarget::Normal)
        );
        assert_eq!(
            peek_links_cfg.peek.sites.get("sub.example.org"),
            Some(&PeekLinkTarget::Peek)
        );
        assert_eq!(
            peek_links_cfg.peek.sites.get("localhost"),
            Some(&PeekLinkTarget::Peek)
        );
        assert_eq!(
            peek_links_cfg.peek.sites.get("127.0.0.1"),
            Some(&PeekLinkTarget::Normal)
        );

        for (label, bad_toml) in [
            ("invalid pinned_links", "[peek]\npinned_links = \"bogus\"\n"),
            ("invalid tab_links type", "[peek]\ntab_links = 123\n"),
            (
                "invalid peek.sites value",
                "[peek.sites]\n\"example.com\" = \"tab\"\n",
            ),
            (
                "wildcard peek.sites key",
                "[peek.sites]\n\"*.example.com\" = \"normal\"\n",
            ),
            (
                "bare tld peek.sites key",
                "[peek.sites]\n\"com\" = \"normal\"\n",
            ),
            (
                "uppercase peek.sites key",
                "[peek.sites]\n\"Example.COM\" = \"normal\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(bad_toml).is_err(),
                "must reject {label}"
            );
            assert!(
                RavelConfig::from_toml_str_compat(bad_toml).is_err(),
                "must reject {label} in compat mode"
            );
        }
    }

    #[test]
    fn parses_and_validates_rav6_theme_tabs_and_fallback_strictly() {
        let cfg = RavelConfig::from_toml_str(
            r##"
            [theme]
            mode = "light"
            accent = "#3D6FE0"
            glass_opacity = 0.75
            glass_tint = "#F3F2F5"
            font_family = "Inter Variable"
            include = "~/.config/ravel/omarchy.toml"

            [tabs]
            essential_glow = "workspace"
            link_open_position = "top"
            switch_on_middle_click = true
            inherit_folder = false
            hover_cards = false

            [fallback]
            browser = "chromium"
            domains = ["Netflix.com", "*.Spotify.com", "netflix.com"]
            auto_redirect = false
            "##,
        )
        .expect("parse valid RAV-6 config");

        assert_eq!(cfg.theme.mode, ThemeMode::Light);
        assert_eq!(cfg.theme.accent, "#3D6FE0");
        assert_eq!(cfg.theme.glass_opacity, Some(0.75));
        assert_eq!(cfg.theme.glass_tint, "#F3F2F5");
        assert_eq!(cfg.theme.font_family, "Inter Variable");
        assert_eq!(cfg.theme.include, "~/.config/ravel/omarchy.toml");
        assert_eq!(cfg.tabs.essential_glow, EssentialGlowMode::Workspace);
        assert_eq!(cfg.tabs.link_open_position, LinkOpenPosition::Top);
        assert!(cfg.tabs.switch_on_middle_click);
        assert!(!cfg.tabs.inherit_folder);
        assert!(!cfg.tabs.hover_cards);
        assert_eq!(cfg.fallback.browser, "chromium");
        assert_eq!(
            cfg.fallback.domains,
            vec!["netflix.com".to_owned(), "*.spotify.com".to_owned()]
        );
        assert!(!cfg.fallback.auto_redirect);

        for (label, toml_str) in [
            ("uppercase theme section", "[Theme]\nmode = \"dark\"\n"),
            ("uppercase theme mode", "[theme]\nmode = \"Dark\"\n"),
            ("unknown theme field", "[theme]\nblur = true\n"),
            ("bad theme accent", "[theme]\naccent = \"blue\"\n"),
            ("uppercase system accent", "[theme]\naccent = \"System\"\n"),
            ("bad glass_opacity > 1", "[theme]\nglass_opacity = 1.2\n"),
            ("bad glass_opacity < 0", "[theme]\nglass_opacity = -0.1\n"),
            ("bad glass_tint", "[theme]\nglass_tint = \"#fff\"\n"),
            (
                "bad essential_glow",
                "[tabs]\nessential_glow = \"rainbow\"\n",
            ),
            (
                "uppercase essential_glow",
                "[tabs]\nessential_glow = \"Favicon\"\n",
            ),
            (
                "bad link_open_position",
                "[tabs]\nlink_open_position = \"middle\"\n",
            ),
            (
                "uppercase inherit_folder",
                "[tabs]\ninherit_folder = TRUE\n",
            ),
            ("non-bool hover_cards", "[tabs]\nhover_cards = \"yes\"\n"),
            (
                "uppercase fallback section",
                "[Fallback]\nbrowser = \"firefox\"\n",
            ),
            ("unknown fallback field", "[fallback]\nflag = true\n"),
            ("blank fallback browser", "[fallback]\nbrowser = \"   \"\n"),
            (
                "scheme in fallback domain",
                "[fallback]\ndomains = [\"https://netflix.com\"]\n",
            ),
            (
                "bare wildcard fallback domain",
                "[fallback]\ndomains = [\"*.\"]\n",
            ),
            ("empty fallback domain", "[fallback]\ndomains = [\"\"]\n"),
            (
                "uppercase auto_redirect",
                "[fallback]\nauto_redirect = FALSE\n",
            ),
        ] {
            RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
        }
    }

    #[test]
    fn settings_written_golden_fixture_parses_with_full_parity() {
        let fixture_path =
            Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/settings_written.toml");
        let raw = fs::read_to_string(&fixture_path)
            .expect("settings_written.toml golden fixture must exist");
        let cfg = RavelConfig::from_toml_str(&raw)
            .expect("settings_written.toml must parse cleanly in Rust");

        assert_eq!(cfg.chrome.mode, ChromeMode::None);
        assert_eq!(cfg.sidebar.density, SidebarDensity::Compact);
        assert_eq!(cfg.sidebar.new_tab_position, NewTabPosition::Top);
        assert_eq!(cfg.sidebar.side, SidebarPosition::Right);
        assert_eq!(
            cfg.sidebar.stack_popover_trigger,
            StackPopoverTrigger::Hover
        );
        assert_eq!(cfg.window.controls, WindowControlsMode::Left);
        assert_eq!(cfg.window.glass, GlassMode::On);
        assert_eq!(cfg.window.inset, 8);
        assert_eq!(cfg.window.radius, 14);
        assert_eq!(cfg.theme.accent, "#BB9AF7");
        assert_eq!(cfg.theme.glass_opacity, Some(0.72));
        assert_eq!(cfg.theme.glass_tint, "#161B26");
        assert_eq!(cfg.theme.mode, ThemeMode::Light);
        assert_eq!(cfg.appearance.app_icon, AppIconVariant::Slate);
        assert!(!cfg.appearance.app_icon_desktop);
        assert_eq!(cfg.search.engine, SearchEngine::Kagi);
        assert_eq!(cfg.search.custom_url, "https://kagi.com/search?q=%s");
        assert_eq!(cfg.tabs.archive_after, "24h");
        assert_eq!(cfg.tabs.close_button_behavior, CloseButtonBehavior::Close);
        assert_eq!(
            cfg.tabs.collapsed_group_shows,
            CollapsedGroupShows::ActiveAndLoaded
        );
        assert_eq!(cfg.tabs.essential_glow, EssentialGlowMode::Workspace);
        assert!(!cfg.tabs.hover_cards);
        assert!(!cfg.tabs.inherit_folder);
        assert_eq!(cfg.tabs.link_open_position, LinkOpenPosition::Top);
        assert!(cfg.tabs.show_close_on_active);
        assert!(!cfg.lifecycle.enabled);
        assert_eq!(cfg.lifecycle.freeze_after, "5m");
        assert_eq!(cfg.lifecycle.discard_after, "1h");
        assert!(!cfg.lifecycle.psi_discard);
        assert_eq!(cfg.lifecycle.psi_level, PsiLevel::Full);
        assert_eq!(cfg.lifecycle.psi_stall_ms, 250);
        assert!(!cfg.lifecycle.exempt_pinned);
        assert!(!cfg.lifecycle.exempt_audio);
        assert!(!cfg.palette.enabled);
        assert_eq!(cfg.palette.provider, PaletteProviderMode::Runic);
        assert!(!cfg.palette.disable_builtin_when_external);
        assert_eq!(cfg.palette.shortcut, "Ctrl+Space");
        assert!(!cfg.actions.enabled);
        assert_eq!(cfg.actions.disabled, vec!["builtin:play-mpv".to_owned()]);
        assert!(!cfg.credentials.enabled);
        assert_eq!(
            cfg.credentials.provider,
            CredentialsProviderMode::OnePassword
        );
        assert!(!cfg.credentials.inline_popup);
        assert!(!cfg.credentials.fill_totp);
        assert_eq!(cfg.motion.mode, MotionMode::Reduced);
        assert_eq!(cfg.motion.bounce, MotionBounce::Playful);
        assert!(!cfg.media.auto_pip);
        assert!(!cfg.media.mini_player);
        assert!(!cfg.media.mpris);
        assert!(!cfg.peek.enabled);
        assert!(!cfg.peek.open_external_links_in_peek);
        assert!(!cfg.fallback.auto_redirect);
        assert_eq!(cfg.fallback.browser, "ardia-nightly.desktop");
        assert_eq!(
            cfg.fallback.domains,
            vec!["netflix.com".to_owned(), "*.spotify.com".to_owned()]
        );
        assert!(!cfg.boosts.enabled);
        assert!(cfg.boosts.allow_js);
        assert_eq!(
            cfg.boosts.disabled_domains,
            vec!["news.ycombinator.com".to_owned()]
        );
        assert!(!cfg.vim.enabled);
        assert_eq!(cfg.vim.hint_chars, "jfkdls");
        assert_eq!(cfg.reader.theme, ReaderTheme::Sepia);
        assert_eq!(cfg.reader.font, ReaderFont::Mono);
        assert_eq!(cfg.reader.font_size, 21);
        assert_eq!(cfg.reader.max_width, 800);
        assert!((cfg.reader.line_height - 1.80).abs() < 1e-9);
        assert!(!cfg.automation.enabled);
        let auto_space = cfg
            .automation
            .spaces
            .get("automation")
            .expect("golden fixture must contain [automation.spaces.automation]");
        assert_eq!(auto_space.trust, Some(AutomationTrust::ReadOnly));
        assert!(auto_space.allow_agent_auth);
        assert_eq!(
            auto_space.allowed_domains,
            vec!["netflix.com".to_owned(), "youtube.com".to_owned()]
        );
        let effective = cfg.effective_space_automation("Automation");
        assert_eq!(effective.trust, AutomationTrust::ReadOnly);
        assert!(
            !effective.allow_agent_auth,
            "global kill switch must block effective auth even when space allows it"
        );
    }

    #[test]
    fn parses_and_validates_rav39_search_section_strictly() {
        let default_cfg = RavelConfig::default();
        assert_eq!(default_cfg.search.engine, SearchEngine::Duckduckgo);
        assert!(default_cfg.search.custom_url.is_empty());

        for (raw, expected) in [
            ("duckduckgo", SearchEngine::Duckduckgo),
            ("kagi", SearchEngine::Kagi),
            ("google", SearchEngine::Google),
            ("brave", SearchEngine::Brave),
            ("startpage", SearchEngine::Startpage),
            ("perplexity", SearchEngine::Perplexity),
            ("custom", SearchEngine::Custom),
        ] {
            let cfg = RavelConfig::from_toml_str(&format!("[search]\nengine = \"{raw}\"\n"))
                .expect("valid search engine must parse");
            assert_eq!(cfg.search.engine, expected);
        }

        let local_searx = RavelConfig::from_toml_str(
            "[search]\nengine = \"custom\"\ncustom_url = \"http://localhost:8080/search?q=%s\"\n",
        )
        .expect("localhost http custom search URL must be allowed");
        assert_eq!(local_searx.search.engine, SearchEngine::Custom);
        assert_eq!(
            local_searx.search.custom_url,
            "http://localhost:8080/search?q=%s"
        );

        let loopback_searx = RavelConfig::from_toml_str(
            "[search]\nengine = \"custom\"\ncustom_url = \"http://127.0.0.1:8888/search?q=%s\"\n",
        )
        .expect("127.0.0.1 http custom search URL must be allowed");
        assert_eq!(
            loopback_searx.search.custom_url,
            "http://127.0.0.1:8888/search?q=%s"
        );

        for (label, toml_str) in [
            ("unknown engine", "[search]\nengine = \"bing\"\n"),
            ("uppercase engine", "[search]\nengine = \"Kagi\"\n"),
            ("unknown field", "[search]\nfoo = \"bar\"\n"),
            (
                "missing %s",
                "[search]\ncustom_url = \"https://example.com/search\"\n",
            ),
            (
                "remote http",
                "[search]\ncustom_url = \"http://example.com/search?q=%s\"\n",
            ),
            (
                "javascript scheme",
                "[search]\ncustom_url = \"javascript:alert(%s)\"\n",
            ),
            (
                "whitespace in url",
                "[search]\ncustom_url = \"https://example.com/search?q= %s\"\n",
            ),
            (
                "userinfo in url",
                "[search]\ncustom_url = \"https://user@example.com/search?q=%s\"\n",
            ),
            (
                "port zero",
                "[search]\ncustom_url = \"http://localhost:0/search?q=%s\"\n",
            ),
        ] {
            RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
        }
    }

    #[test]
    fn parses_and_validates_rav7_lifecycle_section_strictly() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [lifecycle]
            enabled = false
            freeze_after = "5m"
            discard_after = "1h"
            psi_discard = false
            psi_level = "full"
            psi_stall_ms = 250
            exempt_pinned = false
            exempt_audio = false
            memory_budget = "3gb"
            "#,
        )
        .expect("parse valid [lifecycle] config");
        assert!(!cfg.lifecycle.enabled);
        assert_eq!(cfg.lifecycle.freeze_after, "5m");
        assert_eq!(cfg.lifecycle.discard_after, "1h");
        assert!(!cfg.lifecycle.psi_discard);
        assert_eq!(cfg.lifecycle.psi_level, PsiLevel::Full);
        assert_eq!(cfg.lifecycle.psi_stall_ms, 250);
        assert!(!cfg.lifecycle.exempt_pinned);
        assert!(!cfg.lifecycle.exempt_audio);
        assert_eq!(cfg.lifecycle.memory_budget, "3gb");

        for valid in ["auto", "off", "512mb", "1536mb", "2gb", "16gb", "128gb"] {
            let parsed =
                RavelConfig::from_toml_str(&format!("[lifecycle]\nmemory_budget = \"{valid}\"\n"))
                    .unwrap_or_else(|e| panic!("expected valid memory_budget '{valid}': {e}"));
            assert_eq!(parsed.lifecycle.memory_budget, valid);
        }

        for (label, toml_str) in [
            (
                "uppercase lifecycle section",
                "[Lifecycle]\nenabled = false\n",
            ),
            ("unknown lifecycle field", "[lifecycle]\nunknown = true\n"),
            ("uppercase enabled bool", "[lifecycle]\nenabled = FALSE\n"),
            (
                "invalid freeze_after",
                "[lifecycle]\nfreeze_after = \"90s\"\n",
            ),
            (
                "invalid discard_after",
                "[lifecycle]\ndiscard_after = \"10m\"\n",
            ),
            ("invalid psi_level", "[lifecycle]\npsi_level = \"all\"\n"),
            ("uppercase psi_level", "[lifecycle]\npsi_level = \"Full\"\n"),
            ("psi_stall_ms too low", "[lifecycle]\npsi_stall_ms = 19\n"),
            ("psi_stall_ms too high", "[lifecycle]\npsi_stall_ms = 501\n"),
            (
                "memory_budget too low",
                "[lifecycle]\nmemory_budget = \"256mb\"\n",
            ),
            (
                "memory_budget too high",
                "[lifecycle]\nmemory_budget = \"256gb\"\n",
            ),
            (
                "memory_budget uppercase",
                "[lifecycle]\nmemory_budget = \"4GB\"\n",
            ),
            (
                "memory_budget with space",
                "[lifecycle]\nmemory_budget = \"4 gb\"\n",
            ),
            (
                "memory_budget non-string",
                "[lifecycle]\nmemory_budget = 4096\n",
            ),
        ] {
            RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
        }
    }

    #[test]
    fn custom_controls_and_desktop_search_require_explicit_opt_in() {
        let input = "[chrome]\nallow_custom_qml = true\n[palette]\nenabled = true\n";
        let cfg = RavelConfig::from_toml_str(input).expect("explicit settings");
        assert!(cfg.chrome.allow_custom_qml && cfg.palette.enabled);
        let (compat, warnings) =
            RavelConfig::from_toml_str_compat(input).expect("runtime settings");
        assert!(warnings.is_empty());
        assert_eq!(compat, cfg);

        let invalid = "[chrome]\nallow_custom_qml = \"true\"\n";
        assert!(RavelConfig::from_toml_str(invalid).is_err());
        assert!(RavelConfig::from_toml_str_compat(invalid).is_err());
    }

    #[test]
    fn parses_and_validates_rav8_palette_section_strictly() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [palette]
            enabled = true
            provider = "walker"
            disable_builtin_when_external = false
            shortcut = "Ctrl+P"
            "#,
        )
        .expect("parse valid [palette] config");
        assert!(cfg.palette.enabled);
        assert_eq!(cfg.palette.provider, PaletteProviderMode::Walker);
        assert!(!cfg.palette.disable_builtin_when_external);
        assert_eq!(cfg.palette.shortcut, "Ctrl+P");
        assert!(
            !cfg.automation.enabled,
            "palette.enabled must remain completely independent of automation.enabled"
        );

        for provider in [
            "builtin", "auto", "runic", "walker", "vicinae", "fuzzel", "rofi", "wofi", "krunner",
            "tofi", "anyrun", "none",
        ] {
            let parsed =
                RavelConfig::from_toml_str(&format!("[palette]\nprovider = \"{provider}\"\n"))
                    .unwrap_or_else(|err| panic!("provider '{provider}' must parse: {err}"));
            assert_eq!(parsed.palette.provider.as_str(), provider);
        }

        for (label, toml_str) in [
            ("uppercase palette section", "[Palette]\nenabled = false\n"),
            ("unknown palette field", "[palette]\nunknown = true\n"),
            ("uppercase palette bool", "[palette]\nenabled = FALSE\n"),
            (
                "invalid palette provider",
                "[palette]\nprovider = \"dmenu\"\n",
            ),
            (
                "uppercase palette provider",
                "[palette]\nprovider = \"Runic\"\n",
            ),
            ("blank palette shortcut", "[palette]\nshortcut = \"   \"\n"),
            (
                "control char shortcut",
                "[palette]\nshortcut = \"Ctrl+K\\n\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(toml_str).is_err(),
                "must reject {label} strictly"
            );
        }
    }

    #[test]
    fn parses_and_validates_rav10_actions_section_strictly() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [actions]
            enabled = false
            disabled = ["builtin:play-mpv", "builtin:play-mpv", "custom-id"]
            "#,
        )
        .expect("parse valid [actions] config");
        assert!(!cfg.actions.enabled);
        assert_eq!(
            cfg.actions.disabled,
            vec!["builtin:play-mpv".to_owned(), "custom-id".to_owned()]
        );

        for (label, toml_str) in [
            ("uppercase actions section", "[Actions]\nenabled = false\n"),
            ("unknown actions field", "[actions]\nunknown = true\n"),
            ("uppercase actions bool", "[actions]\nenabled = FALSE\n"),
            ("blank disabled id", "[actions]\ndisabled = [\"   \"]\n"),
            (
                "control char disabled id",
                "[actions]\ndisabled = [\"foo\\nbar\"]\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(toml_str).is_err(),
                "must reject {label} strictly"
            );
        }
    }

    #[test]
    fn parses_and_validates_rav9_credentials_section_strictly() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [credentials]
            enabled = false
            provider = "1password"
            inline_popup = false
            fill_totp = false
            "#,
        )
        .expect("parse valid [credentials] config");
        assert!(!cfg.credentials.enabled);
        assert_eq!(
            cfg.credentials.provider,
            CredentialsProviderMode::OnePassword
        );
        assert!(!cfg.credentials.inline_popup);
        assert!(!cfg.credentials.fill_totp);
        assert!(
            !cfg.automation.enabled,
            "credentials.enabled must remain independent of automation.enabled"
        );

        for provider in [
            "auto",
            "1password",
            "secret-service",
            "bitwarden",
            "keepassxc",
            "pass",
            "none",
        ] {
            let parsed =
                RavelConfig::from_toml_str(&format!("[credentials]\nprovider = \"{provider}\"\n"))
                    .unwrap_or_else(|err| panic!("provider '{provider}' must parse: {err}"));
            assert_eq!(parsed.credentials.provider.as_str(), provider);
        }

        for (label, toml_str) in [
            (
                "uppercase credentials section",
                "[Credentials]\nenabled = false\n",
            ),
            (
                "unknown credentials field",
                "[credentials]\npassword = \"nope\"\n",
            ),
            (
                "uppercase credentials bool",
                "[credentials]\nenabled = FALSE\n",
            ),
            (
                "uppercase inline_popup bool",
                "[credentials]\ninline_popup = TRUE\n",
            ),
            (
                "uppercase fill_totp bool",
                "[credentials]\nfill_totp = FALSE\n",
            ),
            (
                "invalid credentials provider",
                "[credentials]\nprovider = \"lastpass\"\n",
            ),
            (
                "uppercase credentials provider",
                "[credentials]\nprovider = \"1Password\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(toml_str).is_err(),
                "must reject {label} strictly"
            );
        }
    }

    #[test]
    fn parses_and_validates_rav37_per_space_automation_strictly() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            default_trust = "off"

            [automation.spaces.automation]
            trust = "read-only"
            allow_agent_auth = true
            allowed_domains = ["Netflix.com", "youtube.com", "netflix.com", "localhost", "127.0.0.1"]

            [automation.spaces.work]
            allow_agent_auth = true
            allowed_domains = ["github.com"]
            "#,
        )
        .expect("parse valid per-Space automation config");

        let auto_eff = cfg.effective_space_automation("Automation");
        assert_eq!(auto_eff.trust, AutomationTrust::ReadOnly);
        assert!(auto_eff.allow_agent_auth);
        assert_eq!(
            auto_eff.allowed_domains,
            vec![
                "netflix.com".to_owned(),
                "youtube.com".to_owned(),
                "localhost".to_owned(),
                "127.0.0.1".to_owned(),
            ]
        );

        // Space inheriting default_trust = "off" must NOT allow effective agent auth!
        let work_eff = cfg.effective_space_automation("work");
        assert_eq!(work_eff.trust, AutomationTrust::Off);
        assert!(!work_eff.allow_agent_auth);

        // Domain allowlist matching is fail-closed with strict label boundaries.
        assert!(host_matches_automation_allowlist(
            "netflix.com",
            &auto_eff.allowed_domains
        ));
        assert!(host_matches_automation_allowlist(
            "www.netflix.com",
            &auto_eff.allowed_domains
        ));
        assert!(host_matches_automation_allowlist(
            "m.youtube.com",
            &auto_eff.allowed_domains
        ));
        assert!(host_matches_automation_allowlist(
            "localhost",
            &auto_eff.allowed_domains
        ));
        assert!(host_matches_automation_allowlist(
            "127.0.0.1",
            &auto_eff.allowed_domains
        ));
        assert!(!host_matches_automation_allowlist(
            "evilnetflix.com",
            &auto_eff.allowed_domains
        ));
        assert!(!host_matches_automation_allowlist(
            "evil.localhost",
            &auto_eff.allowed_domains
        ));
        assert!(!host_matches_automation_allowlist(
            "evil.127.0.0.1",
            &auto_eff.allowed_domains
        ));
        assert!(!host_matches_automation_allowlist("netflix.com", &[]));

        // Strict URL validation requires HTTPS for remote hosts (loopback http allowed)
        // and rejects userinfo / non-http schemes.
        assert_eq!(
            validate_auth_http_url("https://www.netflix.com/browse").unwrap(),
            (
                "https://www.netflix.com/browse".to_owned(),
                "www.netflix.com".to_owned()
            )
        );
        assert_eq!(
            validate_auth_http_url("http://127.0.0.1:8080/test").unwrap(),
            (
                "http://127.0.0.1:8080/test".to_owned(),
                "127.0.0.1".to_owned()
            )
        );
        assert_eq!(
            validate_auth_http_url("http://localhost:3000/").unwrap(),
            ("http://localhost:3000/".to_owned(), "localhost".to_owned())
        );
        for bad_url in [
            "http://example.com/private",
            "http://www.netflix.com/browse",
            "file:///etc/passwd",
            "data:text/html,hi",
            "javascript:alert(1)",
            "https://user:pass@netflix.com/browse",
            "https://netflix.com@evil.com/",
            "https://netflix.com:99999/",
            "https://netflix.com:0/",
            "http://localhost:65536/",
            "ftp://netflix.com/",
            "",
        ] {
            assert!(
                validate_auth_http_url(bad_url).is_err(),
                "must reject invalid auth URL '{bad_url}'"
            );
        }
        for bad_port in ["https://netflix.com:99999/", "http://localhost:0/"] {
            let reason = validate_auth_http_url(bad_port).unwrap_err();
            assert!(reason.contains("1 to 65535"), "{bad_port}: {reason}");
            let public = crate::public_web::check_public_web_url(bad_port).unwrap_err();
            assert!(
                public.message().contains("1 to 65535"),
                "{bad_port}: {public}"
            );
        }

        for (label, toml_str) in [
            (
                "wildcard domain",
                "[automation.spaces.auto]\nallowed_domains = [\"*.netflix.com\"]\n",
            ),
            (
                "scheme in domain",
                "[automation.spaces.auto]\nallowed_domains = [\"https://netflix.com\"]\n",
            ),
            (
                "port in domain",
                "[automation.spaces.auto]\nallowed_domains = [\"netflix.com:443\"]\n",
            ),
            (
                "userinfo in domain",
                "[automation.spaces.auto]\nallowed_domains = [\"user@netflix.com\"]\n",
            ),
            (
                "bare TLD",
                "[automation.spaces.auto]\nallowed_domains = [\"com\"]\n",
            ),
            (
                "bare public suffix co.uk",
                "[automation.spaces.auto]\nallowed_domains = [\"co.uk\"]\n",
            ),
            (
                "bare hosting public suffix github.io",
                "[automation.spaces.auto]\nallowed_domains = [\"github.io\"]\n",
            ),
            (
                "bare hosting public suffix herokuapp.com",
                "[automation.spaces.auto]\nallowed_domains = [\"herokuapp.com\"]\n",
            ),
            (
                "bare ccTLD public suffix com.ua",
                "[automation.spaces.auto]\nallowed_domains = [\"com.ua\"]\n",
            ),
            (
                "empty domain",
                "[automation.spaces.auto]\nallowed_domains = [\"\"]\n",
            ),
            (
                "uppercase space key",
                "[automation.spaces.Auto]\ntrust = \"read-only\"\n",
            ),
            (
                "unknown field in space",
                "[automation.spaces.auto]\neval = true\n",
            ),
            (
                "invalid trust",
                "[automation.spaces.auto]\ntrust = \"admin\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(toml_str).is_err(),
                "must reject {label} strictly"
            );
        }
    }

    #[test]
    fn parses_and_validates_rav12_boosts_and_vim_sections() {
        // Safe defaults
        let defaults = RavelConfig::default();
        assert!(defaults.boosts.enabled);
        assert!(
            !defaults.boosts.allow_js,
            "boosts.allow_js must default strictly to false"
        );
        assert!(defaults.boosts.disabled_domains.is_empty());
        assert!(defaults.vim.enabled);
        assert_eq!(defaults.vim.hint_chars, "asdfghjkl");

        // Round-trip parsing + normalization + dedupe
        let parsed = RavelConfig::from_toml_str(
            r#"
            [boosts]
            enabled = true
            allow_js = true
            disabled_domains = ["Example.COM", "sub.example.com", "example.com", "localhost"]

            [vim]
            enabled = false
            hint_chars = "JFKDLS"
            "#,
        )
        .expect("valid [boosts] and [vim] config must parse");
        assert!(parsed.boosts.enabled);
        assert!(parsed.boosts.allow_js);
        assert_eq!(
            parsed.boosts.disabled_domains,
            vec![
                "example.com".to_owned(),
                "sub.example.com".to_owned(),
                "localhost".to_owned(),
            ]
        );
        assert!(!parsed.vim.enabled);
        assert_eq!(parsed.vim.hint_chars, "jfkdls");

        // Validation rejections
        for (label, toml_str) in [
            ("unknown boosts field", "[boosts]\nfoo = true\n"),
            ("uppercase boosts section", "[Boosts]\nenabled = false\n"),
            ("invalid boosts bool", "[boosts]\nallow_js = \"yes\"\n"),
            (
                "boosts path traversal domain",
                "[boosts]\ndisabled_domains = [\"../etc/passwd\"]\n",
            ),
            (
                "boosts wildcard domain",
                "[boosts]\ndisabled_domains = [\"*.example.com\"]\n",
            ),
            (
                "boosts domain with port",
                "[boosts]\ndisabled_domains = [\"example.com:443\"]\n",
            ),
            (
                "boosts bare public suffix",
                "[boosts]\ndisabled_domains = [\"co.uk\"]\n",
            ),
            ("unknown vim field", "[vim]\nscroll = true\n"),
            ("uppercase vim section", "[Vim]\nenabled = false\n"),
            ("vim hint_chars too short", "[vim]\nhint_chars = \"asd\"\n"),
            (
                "vim hint_chars duplicates",
                "[vim]\nhint_chars = \"aasdf\"\n",
            ),
            (
                "vim hint_chars non-ascii/digits",
                "[vim]\nhint_chars = \"asdf12\"\n",
            ),
            (
                "vim hint_chars whitespace",
                "[vim]\nhint_chars = \"as df\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(toml_str).is_err(),
                "must reject {label} strictly"
            );
        }
    }

    #[test]
    fn automation_space_has_its_own_kept_logins_unless_shared_or_private() {
        let logins = |body: &str| {
            RavelConfig::from_toml_str(&format!("[automation]\nenabled = true\n{body}"))
                .expect("config parses")
                .effective_space_automation("automation")
                .effective_logins_str()
        };
        assert_eq!(logins(""), "own");
        let section = "[automation.spaces.automation]\ntrust = \"read-only\"\n";
        assert_eq!(logins(section), "own");
        assert_eq!(logins(&format!("{section}logins = \"own\"\n")), "own");
        assert_eq!(
            logins(&format!(
                "{section}logins = \"own\"\nallow_agent_auth = true\n"
            )),
            "own",
            "an explicit choice of its own logins never uses the person's"
        );
        assert_eq!(
            logins(&format!("{section}logins = \"shared\"\n")),
            "own",
            "without allow_agent_auth nothing is shared"
        );
        assert_eq!(
            logins(&format!("{section}logins = \"sandboxed\"\n")),
            "sandboxed"
        );
        assert_eq!(
            logins(&format!("{section}allow_agent_auth = true\n")),
            "shared"
        );
        assert!(
            RavelConfig::from_toml_str("[automation.spaces.work]\nlogins = \"own\"\n").is_err(),
            "other Spaces can't keep their own logins yet"
        );
    }

    #[test]
    fn sandboxed_personal_spaces_do_not_inherit_automation_trust() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            default_trust = "full-control"
            [automation.spaces.personal]
            logins = "sandboxed"
            [automation.spaces.automation]
            logins = "sandboxed"
            [automation.spaces.explicit]
            logins = "sandboxed"
            trust = "read-only"
            "#,
        )
        .expect("parse config");
        let trust = |id| cfg.effective_space_automation(id).trust;
        assert_eq!(trust("personal"), AutomationTrust::Off);
        assert_eq!(trust("automation"), AutomationTrust::FullControl);
        assert_eq!(trust("explicit"), AutomationTrust::ReadOnly);
    }

    #[test]
    fn space_automation_logins_parsing_roundtrip_and_effective_auth() {
        let parsed = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            default_trust = "off"

            [automation.spaces.automation]
            trust = "full-control"
            allow_agent_auth = false
            allowed_domains = ["github.com"]
            logins = "sandboxed"

            [automation.spaces.work]
            trust = "read-only"
            allow_agent_auth = false
            allowed_domains = ["example.com"]
            logins = "shared"

            [automation.spaces.personal]
            trust = "off"
            logins = "sandboxed"
            "#,
        )
        .expect("valid logins modes must parse");

        let auto_eff = parsed.effective_space_automation("automation");
        assert_eq!(auto_eff.logins, AutomationLogins::Sandboxed);
        assert_eq!(auto_eff.logins.as_str(), "sandboxed");
        assert_eq!(auto_eff.effective_logins_str(), "sandboxed");
        assert!(
            auto_eff.allow_agent_auth,
            "sandboxed Space allows reads without allow_agent_auth when enabled and trust != off"
        );

        let work_eff = parsed.effective_space_automation("work");
        assert_eq!(work_eff.logins, AutomationLogins::Shared);
        assert_eq!(work_eff.logins.as_str(), "shared");
        assert_eq!(work_eff.effective_logins_str(), "off");
        assert!(!work_eff.allow_agent_auth);

        let shared_cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true

            [automation.spaces.personal]
            trust = "full-control"
            allow_agent_auth = true
            "#,
        )
        .expect("shared config must parse");
        assert_eq!(
            shared_cfg
                .effective_space_automation("personal")
                .effective_logins_str(),
            "shared"
        );

        let personal_eff = parsed.effective_space_automation("personal");
        assert_eq!(personal_eff.logins, AutomationLogins::Sandboxed);
        assert!(
            !personal_eff.allow_agent_auth,
            "trust = off stays denied even when logins = sandboxed"
        );

        let unknown_eff = parsed.effective_space_automation("unknown");
        assert_eq!(unknown_eff.logins, AutomationLogins::Shared);
        assert!(!unknown_eff.allow_agent_auth);

        // Round-trip via TOML serialization
        let serialized = toml::to_string(&parsed).expect("serialize config");
        let reparsed = RavelConfig::from_toml_str(&serialized).expect("reparse serialized config");
        assert_eq!(reparsed.automation.spaces, parsed.automation.spaces);

        // Kill switch off keeps logins=sandboxed but denies effective auth
        let disabled = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = false

            [automation.spaces.automation]
            trust = "full-control"
            logins = "sandboxed"
            "#,
        )
        .expect("disabled config with sandboxed logins must parse");
        let dis_eff = disabled.effective_space_automation("automation");
        assert_eq!(dis_eff.logins, AutomationLogins::Sandboxed);
        assert!(!dis_eff.allow_agent_auth);

        // Strict rejection of invalid logins value and unknown fields
        assert!(
            RavelConfig::from_toml_str(
                r#"
                [automation.spaces.automation]
                logins = "private"
                "#
            )
            .is_err(),
            "must reject logins = private"
        );
        assert!(
            RavelConfig::from_toml_str(
                r#"
                [automation.spaces.automation]
                login_mode = "sandboxed"
                "#
            )
            .is_err(),
            "deny_unknown_fields must reject typos"
        );
    }

    #[test]
    fn defaults_reader_section() {
        let cfg = RavelConfig::default();
        assert_eq!(cfg.reader.theme, ReaderTheme::Match);
        assert_eq!(cfg.reader.font, ReaderFont::Serif);
        assert_eq!(cfg.reader.font_size, 18);
        assert_eq!(cfg.reader.max_width, 680);
        assert!((cfg.reader.line_height - 1.65).abs() < 1e-9);
    }

    #[test]
    fn parses_reader_section() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [reader]
            theme = "sepia"
            font = "mono"
            font_size = 22
            max_width = 800
            line_height = 1.85
            "#,
        )
        .expect("valid [reader] section must parse");
        assert_eq!(cfg.reader.theme, ReaderTheme::Sepia);
        assert_eq!(cfg.reader.font, ReaderFont::Mono);
        assert_eq!(cfg.reader.font_size, 22);
        assert_eq!(cfg.reader.max_width, 800);
        assert!((cfg.reader.line_height - 1.85).abs() < 1e-9);

        for (raw, expected) in [
            ("match", ReaderTheme::Match),
            ("light", ReaderTheme::Light),
            ("dark", ReaderTheme::Dark),
            ("sepia", ReaderTheme::Sepia),
        ] {
            let parsed = RavelConfig::from_toml_str(&format!("[reader]\ntheme = \"{raw}\"\n"))
                .expect("valid reader.theme");
            assert_eq!(parsed.reader.theme, expected);
        }
        for (raw, expected) in [
            ("sans", ReaderFont::Sans),
            ("serif", ReaderFont::Serif),
            ("mono", ReaderFont::Mono),
        ] {
            let parsed = RavelConfig::from_toml_str(&format!("[reader]\nfont = \"{raw}\"\n"))
                .expect("valid reader.font");
            assert_eq!(parsed.reader.font, expected);
        }
    }

    #[test]
    fn rejects_reader_font_size_out_of_range() {
        for bad in [13, 27] {
            let err = RavelConfig::from_toml_str(&format!("[reader]\nfont_size = {bad}\n"))
                .expect_err("out-of-range reader.font_size must fail");
            assert!(
                err.to_string()
                    .contains("reader.font_size must be between 14 and 26"),
                "unexpected error: {err}"
            );
        }
        RavelConfig::from_toml_str("[reader]\nfont_size = 300\n")
            .expect_err("u8 overflow reader.font_size must fail");
    }

    #[test]
    fn rejects_reader_max_width_out_of_range() {
        for bad in [559, 841] {
            let err = RavelConfig::from_toml_str(&format!("[reader]\nmax_width = {bad}\n"))
                .expect_err("out-of-range reader.max_width must fail");
            assert!(
                err.to_string()
                    .contains("reader.max_width must be between 560 and 840"),
                "unexpected error: {err}"
            );
        }
    }

    #[test]
    fn rejects_reader_line_height_out_of_range() {
        for bad in ["1.39", "2.01", "nan", "inf"] {
            let err = RavelConfig::from_toml_str(&format!("[reader]\nline_height = {bad}\n"))
                .expect_err("out-of-range/non-finite reader.line_height must fail");
            assert!(
                err.to_string()
                    .contains("reader.line_height must be between 1.4 and 2.0"),
                "unexpected error for {bad}: {err}"
            );
        }
    }

    #[test]
    fn rejects_unknown_reader_field() {
        RavelConfig::from_toml_str("[reader]\nunknown_key = true\n")
            .expect_err("unknown field in [reader] must fail");
    }

    #[test]
    fn rejects_bad_reader_enum() {
        for toml_str in [
            "[reader]\ntheme = \"paper\"\n",
            "[reader]\ntheme = \"Dark\"\n",
            "[reader]\nfont = \"comic\"\n",
            "[reader]\nfont = \"Serif\"\n",
        ] {
            RavelConfig::from_toml_str(toml_str).expect_err("bad enum in [reader] must fail");
        }
    }

    #[test]
    fn appearance_defaults_are_carbon_and_desktop_on() {
        let cfg = RavelConfig::default();
        assert_eq!(cfg.appearance.app_icon, AppIconVariant::Carbon);
        assert!(cfg.appearance.app_icon_desktop);
    }

    #[test]
    fn appearance_parses_all_variants() {
        for variant in AppIconVariant::ALL {
            let raw = format!("[appearance]\napp_icon = \"{}\"\n", variant.as_str());
            let parsed = RavelConfig::from_toml_str(&raw)
                .unwrap_or_else(|err| panic!("variant '{}' must parse: {err}", variant.as_str()));
            assert_eq!(parsed.appearance.app_icon, variant);
            assert!(parsed.appearance.app_icon_desktop);
            let serialized = toml::to_string(&parsed).expect("serialize appearance config");
            let reparsed =
                RavelConfig::from_toml_str(&serialized).expect("reparse appearance config");
            assert_eq!(reparsed.appearance, parsed.appearance);
        }
    }

    #[test]
    fn appearance_rejects_bad_values() {
        for (label, toml_str) in [
            ("uppercase variant", "[appearance]\napp_icon = \"Vapor\"\n"),
            ("unknown variant", "[appearance]\napp_icon = \"neon\"\n"),
            ("non-string app_icon", "[appearance]\napp_icon = 1\n"),
            (
                "non-bool app_icon_desktop",
                "[appearance]\napp_icon_desktop = \"yes\"\n",
            ),
            ("unknown field", "[appearance]\nicon = \"vapor\"\n"),
        ] {
            let err = RavelConfig::from_toml_str(toml_str)
                .expect_err(&format!("must reject {label} strictly"));
            assert!(
                matches!(err, ConfigError::Parse(_)),
                "expected ConfigError::Parse for {label}, got {err:?}"
            );
        }
    }

    #[test]
    fn known_section_fields_table_matches_full_serialized_schema() {
        let mut full = RavelConfig::default();
        full.theme.glass_opacity = Some(0.8);
        full.automation.spaces.insert(
            "automation".to_owned(),
            SpaceAutomationConfig {
                agent_mode: Some(AgentMode::Smart),
                trust: Some(AutomationTrust::FullControl),
                allow_agent_auth: true,
                allow_silent_upload: false,
                shared_only: true,
                allowed_domains: vec!["example.com".to_owned()],
                logins: Some(AutomationLogins::Sandboxed),
                web: Some(AutomationWeb::Public),
            },
        );
        let kind = SleepKindConfig {
            sleep: Some(SleepLevel::Unload),
            unload_after: Some("2h".to_owned()),
        };
        full.lifecycle.essentials = Some(kind.clone());
        full.lifecycle.pinned = Some(kind.clone());
        full.lifecycle.today = Some(kind);

        let value = toml::Value::try_from(&full).expect("serialize full RavelConfig");
        let mut table = match value {
            toml::Value::Table(t) => t,
            other => panic!("expected top-level TOML table, got {other:?}"),
        };

        // Every serialized top-level section and nested field must be listed in KNOWN_SECTION_FIELDS.
        let mut expected_sections: Vec<&str> =
            KNOWN_SECTION_FIELDS.iter().map(|(s, _)| *s).collect();
        expected_sections.sort_unstable();
        let mut actual_sections: Vec<&str> = table.keys().map(String::as_str).collect();
        actual_sections.sort_unstable();
        assert_eq!(
            actual_sections, expected_sections,
            "KNOWN_SECTION_FIELDS top-level sections drifted from RavelConfig"
        );

        for &(section, fields) in KNOWN_SECTION_FIELDS {
            let sub = table
                .get(section)
                .and_then(toml::Value::as_table)
                .unwrap_or_else(|| panic!("section '{section}' must serialize as a TOML table"));
            let mut expected_fields: Vec<&str> = fields.to_vec();
            expected_fields.sort_unstable();
            let mut actual_fields: Vec<&str> = sub.keys().map(String::as_str).collect();
            actual_fields.sort_unstable();
            assert_eq!(
                actual_fields, expected_fields,
                "KNOWN_SECTION_FIELDS fields for [{section}] drifted from struct definition"
            );
        }

        for &kind in LIFECYCLE_KIND_TABLES {
            let kind_sub = table["lifecycle"][kind]
                .as_table()
                .unwrap_or_else(|| panic!("lifecycle.{kind} must be a table"));
            let mut expected: Vec<&str> = KNOWN_LIFECYCLE_KIND_FIELDS.to_vec();
            expected.sort_unstable();
            let mut actual: Vec<&str> = kind_sub.keys().map(String::as_str).collect();
            actual.sort_unstable();
            assert_eq!(
                actual, expected,
                "KNOWN_LIFECYCLE_KIND_FIELDS drifted from SleepKindConfig"
            );
        }

        let space_sub = table["automation"]["spaces"]["automation"]
            .as_table()
            .expect("automation.spaces.automation must be a table");
        let mut expected_space_fields: Vec<&str> = KNOWN_SPACE_AUTOMATION_FIELDS.to_vec();
        expected_space_fields.sort_unstable();
        let mut actual_space_fields: Vec<&str> = space_sub.keys().map(String::as_str).collect();
        actual_space_fields.sort_unstable();
        assert_eq!(
            actual_space_fields, expected_space_fields,
            "KNOWN_SPACE_AUTOMATION_FIELDS drifted from SpaceAutomationConfig"
        );

        let warnings = strip_unknown_config_keys(&mut table);
        assert!(
            warnings.is_empty(),
            "full schema must produce zero warnings, got {warnings:?}"
        );
    }

    #[test]
    fn strict_rejects_but_compat_accepts_unknown_sections_and_fields_with_warnings() {
        let raw = r##"
            future_schema_version = 2

            [future_feature]
            foo = true
            nested = { a = 1 }

            [theme]
            mode = "dark"
            accent = "#7AA2F7"
            future_key = 1

            [reader]
            theme = "sepia"
            font_size = 20
            future_margin = 12

            [automation]
            enabled = true
            default_trust = "off"
            future_toggle = true

            [automation.spaces.automation]
            trust = "full-control"
            allowed_domains = ["example.com"]
            logins = "sandboxed"
            future_space_flag = "v2"
        "##;

        // 1. Strict parser (`raveld --check-config`) MUST reject unknown sections/fields.
        let strict_err = RavelConfig::from_toml_str(raw)
            .expect_err("strict config parsing must reject unknown sections and fields");
        assert!(
            matches!(strict_err, ConfigError::Parse(_)),
            "expected ConfigError::Parse, got {strict_err:?}"
        );

        // 2. Runtime forward-compatible parser MUST succeed with warnings & accurate known fields.
        let (cfg, warnings) = RavelConfig::from_toml_str_compat(raw)
            .expect("forward-compatible runtime parsing must accept unknown sections/fields");
        assert_eq!(
            warnings,
            vec![
                "[future_feature]".to_owned(),
                "automation.future_toggle".to_owned(),
                "automation.spaces.automation.future_space_flag".to_owned(),
                "future_schema_version".to_owned(),
                "reader.future_margin".to_owned(),
                "theme.future_key".to_owned(),
            ]
        );
        assert_eq!(cfg.theme.mode, ThemeMode::Dark);
        assert_eq!(cfg.theme.accent, "#7AA2F7");
        assert_eq!(cfg.reader.theme, ReaderTheme::Sepia);
        assert_eq!(cfg.reader.font_size, 20);
        assert!(cfg.automation.enabled);
        let auto_space = cfg.effective_space_automation("automation");
        assert_eq!(auto_space.trust, AutomationTrust::FullControl);
        assert_eq!(auto_space.logins, AutomationLogins::Sandboxed);
        assert_eq!(auto_space.allowed_domains, vec!["example.com".to_owned()]);

        // 3. File-based compat loader populates LoadedConfig::warnings and warning_message().
        let dir = tempfile::tempdir().expect("tempdir");
        let path = dir.path().join("config.toml");
        fs::write(&path, raw).expect("write config");
        let loaded =
            RavelConfig::load_from_path_compat(&path).expect("load_from_path_compat must succeed");
        assert_eq!(loaded.source, ConfigSource::File);
        assert_eq!(loaded.warnings, warnings);
        let msg = loaded
            .warning_message()
            .expect("warning_message must be Some when unknown keys exist");
        assert!(msg.contains("[future_feature]"));
        assert!(msg.contains("theme.future_key"));
        assert!(msg.contains("raveld --check-config"));

        // Strict file loader still rejects the exact same file.
        assert!(RavelConfig::load_from_path(&path).is_err());
    }

    #[test]
    fn compat_still_rejects_invalid_toml_syntax_wrong_types_and_bad_bounds() {
        for (label, toml_str) in [
            ("broken TOML syntax", "[automation\nenabled = true\n"),
            (
                "wrong type for known field",
                "[sidebar]\nwidth = \"wide\"\n",
            ),
            (
                "wrong type for known bool",
                "[tabs]\nhover_cards = \"yes\"\n",
            ),
            ("wrong enum variant", "[theme]\nmode = \"Dark\"\n"),
            ("wrong section type", "theme = \"dark\"\n"),
            ("wrong spaces map type", "[automation]\nspaces = \"bad\"\n"),
            (
                "wrong space entry type",
                "[automation.spaces]\nwork = true\n",
            ),
            ("out-of-range sidebar.width", "[sidebar]\nwidth = 100\n"),
            (
                "out-of-range reader.font_size",
                "[reader]\nfont_size = 50\n",
            ),
            (
                "uppercase space key",
                "[automation.spaces.Work]\ntrust = \"read-only\"\n",
            ),
            (
                "valid unknown section + broken known field",
                "[future_feature]\nfoo = true\n[theme]\nmode = \"NotAMode\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str_compat(toml_str).is_err(),
                "compat parser must STILL reject {label}"
            );
        }
    }

    #[test]
    fn compat_warnings_sanitize_ansi_and_control_escapes_in_unknown_keys() {
        let hostile_toml = concat!(
            "[\"\\u001b[31mfuture\\u001b[0m\"]\n",
            "ok = true\n",
            "[theme]\n",
            "\"\\u001b]52;c;SGk=\\u0007bad\\nkey\" = 1\n",
        );
        let (_cfg, warnings) = RavelConfig::from_toml_str_compat(hostile_toml)
            .expect("hostile unknown keys must still parse forward-compatibly");
        assert_eq!(warnings.len(), 2);
        let msg = format_config_warnings(Path::new("/tmp/\x1b[31mcfg\x1b[0m.toml"), &warnings)
            .expect("warning message");
        assert!(
            !msg.as_bytes().contains(&0x1b),
            "ESC must never reach stderr warnings: {msg:?}"
        );
        assert!(
            !msg.as_bytes().contains(&0x07),
            "BEL must never reach stderr warnings: {msg:?}"
        );
        assert!(
            !msg.chars()
                .any(|c| c <= '\u{001F}' || ('\u{007F}'..='\u{009F}').contains(&c)),
            "control chars must never reach stderr warnings: {msg:?}"
        );
        assert!(
            msg.contains("[future]"),
            "clean section name preserved: {msg}"
        );
        assert!(
            msg.contains("theme.bad key"),
            "clean key name preserved: {msg}"
        );
    }

    #[test]
    fn automation_space_enabled_defaults_roundtrips_and_validates() {
        let def = RavelConfig::default();
        assert!(!def.automation.enabled);
        assert!(def.automation.automation_space_enabled);

        let parsed_off = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            automation_space_enabled = false
            "#,
        )
        .expect("parse automation_space_enabled = false");
        assert!(parsed_off.automation.enabled);
        assert!(!parsed_off.automation.automation_space_enabled);

        let parsed_on = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            automation_space_enabled = true
            "#,
        )
        .expect("parse automation_space_enabled = true");
        assert!(parsed_on.automation.enabled);
        assert!(parsed_on.automation.automation_space_enabled);

        let serialized = toml::to_string(&parsed_off).expect("serialize config");
        assert!(serialized.contains("automation_space_enabled = false"));
        let reparsed = RavelConfig::from_toml_str(&serialized).expect("reparse config");
        assert!(!reparsed.automation.automation_space_enabled);

        assert!(
            RavelConfig::from_toml_str("[automation]\nautomation_space_enabled = \"no\"\n")
                .is_err(),
            "strict parser must reject non-bool automation_space_enabled"
        );
        assert!(
            RavelConfig::from_toml_str_compat("[automation]\nautomation_space_enabled = 1\n")
                .is_err(),
            "compat parser must reject non-bool automation_space_enabled"
        );
    }

    #[test]
    fn compat_tolerates_unknown_field_in_every_nested_section() {
        // RAV-49 / RAV-6: an older binary must warn (never crash) on a newer option in ANY
        // `deny_unknown_fields` section, including `[reader]` and per-Space automation tables.
        for &(section, _) in KNOWN_SECTION_FIELDS {
            let raw = format!("[{section}]\nzz_future_option = true\n");
            let (_, warnings) = RavelConfig::from_toml_str_compat(&raw)
                .unwrap_or_else(|e| panic!("compat must accept unknown field in [{section}]: {e}"));
            assert_eq!(warnings, vec![format!("{section}.zz_future_option")]);
            assert!(
                RavelConfig::from_toml_str(&raw).is_err(),
                "strict parser must still reject unknown field in [{section}]"
            );
        }
        let raw = "[automation.spaces.automation]\ntrust = \"read-only\"\nzz_future_option = 1\n";
        let (cfg, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat space");
        assert_eq!(
            warnings,
            vec!["automation.spaces.automation.zz_future_option".to_owned()]
        );
        assert_eq!(
            cfg.automation.spaces["automation"].trust,
            Some(AutomationTrust::ReadOnly)
        );
    }

    #[test]
    fn space_web_public_parses_and_resolves_effective_policy() {
        let raw = r#"
            [automation]
            enabled = true

            [automation.spaces.automation]
            trust = "full-control"
            allow_agent_auth = true
            allowed_domains = ["netflix.com"]
            web = "public"

            [automation.spaces.work]
            trust = "read-only"

            [automation.spaces.quiet]
            trust = "off"
            web = "public"
        "#;
        let cfg = RavelConfig::from_toml_str(raw).expect("strict parse with web = public");
        assert_eq!(
            cfg.automation.spaces["automation"].web,
            Some(AutomationWeb::Public)
        );
        let auto = cfg.effective_space_automation("automation");
        assert!(auto.public_web);
        // Public web does not loosen signed-in reads: allowlist is untouched.
        assert_eq!(auto.allowed_domains, vec!["netflix.com".to_owned()]);
        assert!(!host_matches_automation_allowlist(
            "en.wikipedia.org",
            &auto.allowed_domains
        ));
        // Default is allowed-only.
        assert!(!cfg.effective_space_automation("work").public_web);
        // Trust `off` wins over web = public.
        assert!(!cfg.effective_space_automation("quiet").public_web);
        // Unknown Spaces never get public web.
        assert!(!cfg.effective_space_automation("nope").public_web);

        // Global kill switch wins over web = public.
        let off = RavelConfig::from_toml_str(&raw.replace("enabled = true", "enabled = false"))
            .expect("parse");
        assert!(!off.effective_space_automation("automation").public_web);

        // Explicit allowed-only round-trips.
        let allowed =
            RavelConfig::from_toml_str("[automation.spaces.automation]\nweb = \"allowed-only\"\n")
                .expect("allowed-only");
        assert_eq!(
            allowed.automation.spaces["automation"].web,
            Some(AutomationWeb::AllowedOnly)
        );
    }

    #[test]
    fn space_web_unknown_value_fails_closed_in_compat_and_strict_rejects() {
        let raw = "[automation]\nenabled = true\n[automation.spaces.automation]\ntrust = \"full-control\"\nweb = \"everything\"\n";
        assert!(RavelConfig::from_toml_str(raw).is_err());
        let (cfg, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat");
        assert_eq!(
            warnings,
            vec!["automation.spaces.automation.web".to_owned()]
        );
        assert_eq!(cfg.automation.spaces["automation"].web, None);
        assert!(!cfg.effective_space_automation("automation").public_web);
        // Wrong type is still a hard error.
        assert!(
            RavelConfig::from_toml_str_compat("[automation.spaces.automation]\nweb = true\n")
                .is_err()
        );
    }

    #[test]
    fn rav48_lifecycle_sleep_tables_parse_validate_and_default() {
        let cfg = RavelConfig::default();
        assert!(cfg.lifecycle.notifications_doze);
        assert!(cfg.lifecycle.essentials.is_none());
        assert!(cfg.lifecycle.pinned.is_none());
        assert!(cfg.lifecycle.today.is_none());

        let raw = r#"
            [lifecycle]
            notifications_doze = false

            [lifecycle.essentials]
            sleep = "doze"

            [lifecycle.pinned]
            sleep = "unload"
            unload_after = "4h"

            [lifecycle.today]
            unload_after = "15m"
        "#;
        let cfg = RavelConfig::from_toml_str(raw).expect("strict parse of the new tables");
        assert!(!cfg.lifecycle.notifications_doze);
        assert_eq!(
            cfg.lifecycle.essentials.as_ref().and_then(|t| t.sleep),
            Some(SleepLevel::Doze)
        );
        let pinned = cfg.lifecycle.pinned.as_ref().expect("pinned table");
        assert_eq!(pinned.sleep, Some(SleepLevel::Unload));
        assert_eq!(pinned.unload_after.as_deref(), Some("4h"));
        let today = cfg.lifecycle.today.as_ref().expect("today table");
        assert_eq!(today.sleep, None);
        assert_eq!(today.unload_after.as_deref(), Some("15m"));
        let (compat, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat parse");
        assert!(
            warnings.is_empty(),
            "no warnings for known tables: {warnings:?}"
        );
        assert_eq!(compat.lifecycle, cfg.lifecycle);

        for bad in [
            "0m", "8d", "90s", "1.5h", "h", "", "-5m", "2w", " 2h", "2 h", "2h ", "0000120m", "2H",
        ] {
            let raw = format!("[lifecycle.today]\nsleep = \"unload\"\nunload_after = \"{bad}\"\n");
            assert!(
                RavelConfig::from_toml_str(&raw).is_err(),
                "unload_after '{bad}' must be rejected"
            );
        }
        assert_eq!(parse_sleep_duration_minutes("1m"), Some(1));
        assert_eq!(parse_sleep_duration_minutes("2h"), Some(120));
        assert_eq!(parse_sleep_duration_minutes("7d"), Some(7 * 24 * 60));
        assert_eq!(parse_sleep_duration_minutes("000120m"), Some(120));
        assert_eq!(parse_sleep_duration_minutes("5\u{00e9}"), None);
    }

    #[test]
    fn rav48_old_style_lifecycle_config_still_loads() {
        let raw = r#"
            [lifecycle]
            enabled = true
            discard_after = "1h"
            exempt_pinned = true
        "#;
        let cfg = RavelConfig::from_toml_str(raw).expect("old-style config stays valid");
        assert_eq!(cfg.lifecycle.discard_after, "1h");
        assert!(cfg.lifecycle.exempt_pinned);
        let (_, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat");
        assert!(warnings.is_empty());
    }

    #[test]
    fn rav48_future_sleep_levels_and_fields_are_warnings_in_compat() {
        let raw = r#"
            [lifecycle.today]
            sleep = "hibernate"
            unload_after = "1h"
            cpu_cap = 10

            [lifecycle.pinned]
            sleep = "freeze"

            [lifecycle.essentials]
            sleep = "unload"
            unload_after = "never"
        "#;
        assert!(
            RavelConfig::from_toml_str(raw).is_err(),
            "the strict parser still rejects unknown levels and fields"
        );
        let (cfg, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat must load");
        assert_eq!(
            warnings,
            vec![
                "lifecycle.essentials.unload_after".to_owned(),
                "lifecycle.today.cpu_cap".to_owned(),
                "lifecycle.today.sleep".to_owned()
            ]
        );
        let essentials = cfg.lifecycle.essentials.as_ref().expect("essentials kept");
        assert_eq!(essentials.sleep, Some(SleepLevel::Unload));
        assert_eq!(
            essentials.unload_after, None,
            "an unknown duration falls back to the default"
        );
        let today = cfg.lifecycle.today.as_ref().expect("today table kept");
        assert_eq!(
            today.sleep, None,
            "an unknown level falls back to the default"
        );
        assert_eq!(today.unload_after.as_deref(), Some("1h"));
        assert_eq!(
            cfg.lifecycle.pinned.as_ref().and_then(|t| t.sleep),
            Some(SleepLevel::Freeze)
        );
    }

    #[test]
    fn rav53_motion_system_mode_and_bounce_parse_strict_and_compat() {
        for (mode, want_mode) in [
            ("system", MotionMode::System),
            ("full", MotionMode::Full),
            ("reduced", MotionMode::Reduced),
            ("off", MotionMode::Off),
        ] {
            for (bounce, want_bounce) in [
                ("none", MotionBounce::None),
                ("subtle", MotionBounce::Subtle),
                ("playful", MotionBounce::Playful),
            ] {
                let raw = format!("[motion]\nmode = \"{mode}\"\nbounce = \"{bounce}\"\n");
                let strict = RavelConfig::from_toml_str(&raw).expect("strict parses new keys");
                assert_eq!(strict.motion.mode, want_mode);
                assert_eq!(strict.motion.bounce, want_bounce);
                let (compat, warnings) =
                    RavelConfig::from_toml_str_compat(&raw).expect("compat parses new keys");
                assert!(
                    warnings.is_empty(),
                    "no warnings for known values: {warnings:?}"
                );
                assert_eq!(compat.motion, strict.motion);
            }
        }
        // A missing key means "follow the desktop" and Subtle.
        let cfg = RavelConfig::from_toml_str("[motion]\n").expect("empty motion table");
        assert_eq!(cfg.motion.mode, MotionMode::System);
        assert_eq!(cfg.motion.bounce, MotionBounce::Subtle);
        // An existing `mode = "full"` keeps Full.
        let cfg = RavelConfig::from_toml_str("[motion]\nmode = \"full\"\n").expect("full");
        assert_eq!(cfg.motion.mode, MotionMode::Full);
        // Invalid values still fail the strict parser (raveld --check-config).
        assert!(RavelConfig::from_toml_str("[motion]\nbounce = \"wobbly\"\n").is_err());
        assert!(RavelConfig::from_toml_str("[motion]\nmode = \"fast\"\n").is_err());
    }

    #[test]
    fn rav62_media_sidebar_player_keys_parse_strict_and_compat() {
        let raw = "[media]\nhide_when_watching = false\nplaying_elsewhere = \"pause\"\npaused_elsewhere = \"follow\"\nleft_paused = \"hide\"\nkeep_paused = \"1h\"\n";
        let strict = RavelConfig::from_toml_str(raw).expect("strict parses RAV-62 keys");
        assert!(!strict.media.hide_when_watching);
        assert_eq!(strict.media.playing_elsewhere, MediaPlayingElsewhere::Pause);
        assert_eq!(strict.media.paused_elsewhere, MediaPausedElsewhere::Follow);
        assert_eq!(strict.media.left_paused, MediaLeftPaused::Hide);
        assert_eq!(strict.media.keep_paused, MediaKeepPaused::OneHour);
        for (value, want) in [
            ("show", MediaLeftPaused::Show),
            ("hide", MediaLeftPaused::Hide),
        ] {
            let cfg = RavelConfig::from_toml_str(&format!("[media]\nleft_paused = \"{value}\"\n"))
                .expect("left_paused value");
            assert_eq!(cfg.media.left_paused, want);
        }
        for (value, want) in [
            ("dismissed", MediaKeepPaused::UntilDismissed),
            ("1h", MediaKeepPaused::OneHour),
            ("1d", MediaKeepPaused::OneDay),
            ("off", MediaKeepPaused::Off),
        ] {
            let cfg = RavelConfig::from_toml_str(&format!("[media]\nkeep_paused = \"{value}\"\n"))
                .expect("keep_paused value");
            assert_eq!(cfg.media.keep_paused, want);
        }
        // A newer value keeps the default with a warning in the forward-compatible loader, and
        // still fails the strict parser.
        let raw =
            "[media]\nplaying_elsewhere = \"teleport\"\nleft_paused = \"always\"\nkeep_paused = \"1w\"\nmpris = false\n";
        let (compat, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat");
        assert_eq!(
            compat.media.playing_elsewhere,
            MediaPlayingElsewhere::Follow
        );
        assert_eq!(compat.media.left_paused, MediaLeftPaused::Show);
        assert_eq!(compat.media.keep_paused, MediaKeepPaused::UntilDismissed);
        assert!(!compat.media.mpris);
        assert!(warnings.contains(&"media.playing_elsewhere".to_string()));
        assert!(warnings.contains(&"media.left_paused".to_string()));
        assert!(warnings.contains(&"media.keep_paused".to_string()));
        assert!(RavelConfig::from_toml_str(raw).is_err());
        // A wrong type fails both.
        assert!(
            RavelConfig::from_toml_str_compat("[media]\nhide_when_watching = \"yes\"\n").is_err()
        );
        assert!(RavelConfig::from_toml_str_compat("[media]\nleft_paused = true\n").is_err());
        assert!(RavelConfig::from_toml_str("[media]\nleft_paused = true\n").is_err());
    }

    #[test]
    fn rav53_motion_config_round_trips_through_serde() {
        let motion = MotionConfig {
            mode: MotionMode::System,
            bounce: MotionBounce::Playful,
        };
        let raw = toml::to_string(&motion).expect("serialize");
        assert!(raw.contains("mode = \"system\""), "{raw}");
        assert!(raw.contains("bounce = \"playful\""), "{raw}");
        let back: MotionConfig = toml::from_str(&raw).expect("deserialize");
        assert_eq!(back, motion);
    }

    #[test]
    fn rav53_future_motion_values_are_warnings_in_compat() {
        // A config written by a newer shell: an unknown mode, bounce level and field.
        let raw = r#"
            [motion]
            mode = "cinematic"
            bounce = "boing"
            spring_scale = 1.5
        "#;
        assert!(
            RavelConfig::from_toml_str(raw).is_err(),
            "the strict parser still rejects unknown values and fields"
        );
        let (cfg, warnings) = RavelConfig::from_toml_str_compat(raw).expect("compat must load");
        assert_eq!(
            warnings,
            vec![
                "motion.bounce".to_owned(),
                "motion.mode".to_owned(),
                "motion.spring_scale".to_owned()
            ]
        );
        assert_eq!(cfg.motion.mode, MotionMode::System);
        assert_eq!(cfg.motion.bounce, MotionBounce::Subtle);
    }

    #[test]
    fn rav85_scrolling_config_defaults_round_trip_and_validation() {
        let defaults = RavelConfig::from_toml_str("").expect("empty config parses with defaults");
        assert!(defaults.scrolling.smooth);

        let off = ScrollingConfig { smooth: false };
        let raw_off = toml::to_string(&off).expect("serialize");
        assert!(raw_off.contains("smooth = false"), "{raw_off}");
        let back_off: ScrollingConfig = toml::from_str(&raw_off).expect("deserialize");
        assert_eq!(back_off, off);

        let on = ScrollingConfig { smooth: true };
        let raw_on = toml::to_string(&on).expect("serialize");
        assert!(raw_on.contains("smooth = true"), "{raw_on}");
        let back_on: ScrollingConfig = toml::from_str(&raw_on).expect("deserialize");
        assert_eq!(back_on, on);

        let wrong_type = "[scrolling]\nsmooth = \"yes\"\n";
        assert!(RavelConfig::from_toml_str(wrong_type).is_err());
        assert!(RavelConfig::from_toml_str_compat(wrong_type).is_err());

        let unknown_field = "[scrolling]\nsmooth = false\nfuture_curve = \"linear\"\n";
        assert!(RavelConfig::from_toml_str(unknown_field).is_err());
        let (compat, warnings) =
            RavelConfig::from_toml_str_compat(unknown_field).expect("compat must load");
        assert!(!compat.scrolling.smooth);
        assert_eq!(warnings, vec!["scrolling.future_curve".to_owned()]);
    }

    #[test]
    fn rav71_privacy_config_defaults_parsing_normalization_and_validation() {
        let defaults = RavelConfig::from_toml_str("").expect("empty config parses with defaults");
        assert!(defaults.privacy.block_ads_and_trackers);
        assert!(defaults.privacy.hide_cookie_popups);
        assert!(!defaults.privacy.update_lists_daily);
        assert!(defaults.privacy.allowed_sites.is_empty());

        let parsed = RavelConfig::from_toml_str(
            r#"
            [privacy]
            block_ads_and_trackers = false
            hide_cookie_popups = false
            update_lists_daily = true
            allowed_sites = ["Example.COM", "www.news.example.com", "example.com", "192.168.1.10", "localhost"]
            "#,
        )
        .expect("valid [privacy] config must parse");
        assert!(!parsed.privacy.block_ads_and_trackers);
        assert!(!parsed.privacy.hide_cookie_popups);
        assert!(parsed.privacy.update_lists_daily);
        assert_eq!(
            parsed.privacy.allowed_sites,
            vec![
                "example.com".to_owned(),
                "www.news.example.com".to_owned(),
                "192.168.1.10".to_owned(),
                "localhost".to_owned(),
            ]
        );

        for (label, toml_str) in [
            ("unknown privacy field", "[privacy]\nextra = true\n"),
            (
                "uppercase privacy section",
                "[Privacy]\nblock_ads_and_trackers = false\n",
            ),
            (
                "invalid block_ads_and_trackers bool",
                "[privacy]\nblock_ads_and_trackers = \"yes\"\n",
            ),
            (
                "invalid hide_cookie_popups bool",
                "[privacy]\nhide_cookie_popups = 1\n",
            ),
            (
                "invalid update_lists_daily bool",
                "[privacy]\nupdate_lists_daily = \"true\"\n",
            ),
            (
                "wildcard site",
                "[privacy]\nallowed_sites = [\"*.example.com\"]\n",
            ),
            (
                "site with port",
                "[privacy]\nallowed_sites = [\"example.com:8443\"]\n",
            ),
            (
                "site with scheme",
                "[privacy]\nallowed_sites = [\"https://example.com\"]\n",
            ),
            (
                "site with path",
                "[privacy]\nallowed_sites = [\"example.com/news\"]\n",
            ),
            ("bare tld", "[privacy]\nallowed_sites = [\"com\"]\n"),
            (
                "bare public suffix",
                "[privacy]\nallowed_sites = [\"co.uk\"]\n",
            ),
            (
                "invalid ipv4 octet",
                "[privacy]\nallowed_sites = [\"256.1.1.1\"]\n",
            ),
            (
                "leading zero ipv4",
                "[privacy]\nallowed_sites = [\"192.168.01.10\"]\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(toml_str).is_err(),
                "must reject {label} strictly"
            );
        }
    }

    #[test]
    fn rav71_example_config_matches_defaults_strictly() {
        let example_path =
            Path::new(env!("CARGO_MANIFEST_DIR")).join("../../docs/config.example.toml");
        let raw = fs::read_to_string(&example_path)
            .unwrap_or_else(|e| panic!("failed to read {}: {e}", example_path.display()));
        let parsed = RavelConfig::from_toml_str(&raw)
            .expect("docs/config.example.toml must parse under strict schema");
        assert_eq!(parsed, RavelConfig::default());
    }

    #[test]
    fn http_url_rules_distinguish_settings_from_signed_in_reads() {
        let explicit = "HTTPS://Example.com:+443/?q=%s";
        assert_eq!(validate_search_custom_url(explicit).unwrap(), explicit);
        assert_eq!(validate_new_tab_url(explicit).unwrap(), explicit);
        assert!(validate_new_tab_url("example.com:+443").is_err());
        assert_eq!(
            validate_auth_http_url(explicit).unwrap_err(),
            crate::protocol::IMPOSSIBLE_PORT
        );

        let dotted = "https://Example.com./?q=%s";
        assert!(validate_search_custom_url(dotted).is_err());
        assert!(validate_new_tab_url(dotted).is_err());
        assert_eq!(validate_auth_http_url(dotted).unwrap().1, "example.com");

        let remote = "http://example.com/?q=%s";
        assert!(validate_search_custom_url(remote).is_err());
        assert_eq!(validate_new_tab_url(remote).unwrap(), remote);
        assert!(validate_auth_http_url(remote).is_err());
    }

    #[test]
    fn rav67_start_page_tabs_config_validates_and_round_trips() {
        let raw = r#"
            [tabs]
            new_tab_page = "website"
            new_tab_url = "kagi.com"
            start_page_layout = "search-and-shortcuts"
            start_page_shortcut_labels = true
            start_page_shortcuts = "both"
        "#;
        let cfg = RavelConfig::from_toml_str(raw).expect("valid start page config");
        assert_eq!(cfg.tabs.new_tab_page, NewTabPage::Website);
        assert_eq!(cfg.tabs.new_tab_url, "https://kagi.com");
        assert_eq!(
            cfg.tabs.start_page_layout,
            StartPageLayout::SearchAndShortcuts
        );
        assert!(cfg.tabs.start_page_shortcut_labels);
        assert_eq!(cfg.tabs.start_page_shortcuts, StartPageShortcuts::Both);
        assert_eq!(
            validate_new_tab_url("localhost:8080/home").expect("localhost:port valid"),
            "https://localhost:8080/home"
        );

        for (name, bad) in [
            ("bad new_tab_page", "[tabs]\nnew_tab_page = \"clock\"\n"),
            ("bad layout", "[tabs]\nstart_page_layout = \"grid\"\n"),
            ("bad shortcuts", "[tabs]\nstart_page_shortcuts = \"none\"\n"),
            (
                "non-bool shortcut labels",
                "[tabs]\nstart_page_shortcut_labels = \"yes\"\n",
            ),
            (
                "javascript new_tab_url",
                "[tabs]\nnew_tab_url = \"javascript:alert(1)\"\n",
            ),
            (
                "javascript numeric",
                "[tabs]\nnew_tab_url = \"javascript:123\"\n",
            ),
            (
                "file new_tab_url",
                "[tabs]\nnew_tab_url = \"file:///etc/passwd\"\n",
            ),
            (
                "data new_tab_url",
                "[tabs]\nnew_tab_url = \"data:text/html,x\"\n",
            ),
            ("bare invalid host", "[tabs]\nnew_tab_url = \"notahost\"\n"),
        ] {
            assert!(
                RavelConfig::from_toml_str(bad).is_err(),
                "{name} must be rejected strictly"
            );
        }
    }

    #[test]
    fn rav178_automation_upload_folders_defaults_normalization_and_validation() {
        let def = RavelConfig::default();
        assert_eq!(def.automation.upload_folders, vec!["~/Pictures".to_owned()]);

        let custom = RavelConfig::from_toml_str(
            r#"
[automation]
enabled = true
upload_folders = ["~/Pictures/", " ~/Work//Assets/ ", "/home/user/uploads/", "~/Pictures"]
"#,
        )
        .expect("custom upload_folders");
        assert_eq!(
            custom.automation.upload_folders,
            vec![
                "~/Pictures".to_owned(),
                "~/Work/Assets".to_owned(),
                "/home/user/uploads".to_owned(),
            ]
        );

        let empty = RavelConfig::from_toml_str("[automation]\nupload_folders = []\n")
            .expect("empty upload_folders");
        assert!(empty.automation.upload_folders.is_empty());

        for (label, bad) in [
            ("bare root", "[automation]\nupload_folders = [\"/\"]\n"),
            ("bare tilde", "[automation]\nupload_folders = [\"~\"]\n"),
            (
                "relative path",
                "[automation]\nupload_folders = [\"Pictures\"]\n",
            ),
            (
                "dotdot escape",
                "[automation]\nupload_folders = [\"~/Pictures/../Secrets\"]\n",
            ),
            (
                "hidden folder",
                "[automation]\nupload_folders = [\"~/.ssh\"]\n",
            ),
            (
                "nested hidden folder",
                "[automation]\nupload_folders = [\"~/Pictures/.private\"]\n",
            ),
            (
                "system path etc",
                "[automation]\nupload_folders = [\"/etc\"]\n",
            ),
            (
                "system path proc",
                "[automation]\nupload_folders = [\"/proc/self\"]\n",
            ),
            (
                "non-array type",
                "[automation]\nupload_folders = \"~/Pictures\"\n",
            ),
        ] {
            assert!(
                RavelConfig::from_toml_str(bad).is_err(),
                "{label} must be rejected"
            );
        }
    }

    #[test]
    fn fix04_custom_search_url_bounds() {
        let ok = RavelConfig::from_toml_str(
            "[search]\nengine = \"custom\"\ncustom_url = \"https://search.example/?q=%s\"\n",
        );
        assert!(ok.is_ok());

        let multi = RavelConfig::from_toml_str(
            "[search]\nengine = \"custom\"\ncustom_url = \"https://search.example/?q=%s&b=%s\"\n",
        );
        assert!(multi.is_err(), "multiple %s placeholders must be rejected");

        let long_url = format!("https://search.example/{}?q=%s", "a".repeat(1020));
        let over = RavelConfig::from_toml_str(&format!(
            "[search]\nengine = \"custom\"\ncustom_url = \"{long_url}\"\n"
        ));
        assert!(
            over.is_err(),
            "custom_url > 1024 scalar values must be rejected"
        );

        // Shared Unicode scalar value boundary tests (1023, 1024, 1025) matching C++:
        // BMP multibyte (`é`, U+00E9, 2 UTF-8 bytes) and supplementary (`😀`, U+1F600, 4 UTF-8 bytes).
        let prefix = "https://search.example/"; // 23 scalars
        let suffix = "?q=%s"; // 5 scalars (28 total)
        for (label, ch) in [("BMP-e-acute", "é"), ("supplementary-emoji", "😀")] {
            for (len, expect_ok) in [(1023usize, true), (1024usize, true), (1025usize, false)] {
                let candidate = format!("{prefix}{}{suffix}", ch.repeat(len - 28));
                assert_eq!(candidate.chars().count(), len);
                let parsed = RavelConfig::from_toml_str(&format!(
                    "[search]\nengine = \"custom\"\ncustom_url = \"{candidate}\"\n"
                ));
                assert_eq!(
                    parsed.is_ok(),
                    expect_ok,
                    "{label} length {len} scalar values expected ok={expect_ok}"
                );
            }
        }
    }
}
