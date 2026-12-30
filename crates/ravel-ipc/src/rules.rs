//! RAV-48 step 5: the shared rules file (`~/.config/ravel/rules.toml` and `rules.d/*.toml`).
//!
//! A line-for-line port of `shell/src/rules/RulesFile.cpp`. Both parsers must produce identical
//! JSON for every fixture in `tests/fixtures/rules/` (warnings and syntax errors included), so
//! change one, change the other, and run both test suites. The format is documented for users in
//! `docs/rules.md` and designed in `docs/design/rav-48-sleep-levels.md` §4.
//!
//! This is deliberately not `serde` or `toml::Value`: those have no line numbers and accept TOML
//! the shell's parser doesn't, so the two could never agree. The supported subset: comments,
//! `[[rule]]` and `[table]` headers with bare names, bare keys, single-line basic and literal
//! strings, whole numbers, `true`/`false`, and one-level arrays (which may span lines).

use serde_json::{json, Map, Value as Json};
use std::collections::HashMap;
use std::ffi::CString;
use std::fs;
use std::io;
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};

pub const MAX_FILE_BYTES: usize = 256 * 1024;
pub const MAX_RULES: usize = 1000;
pub const MAX_PATTERNS_PER_KEY: usize = 64;
pub const MAX_PATTERN_CHARS: usize = 2048;
/// Problems kept per file; the rest become one "...and N more" line.
pub const MAX_PROBLEMS_PER_FILE: usize = 200;
pub const KNOWN_VERSION: i64 = 1;

const SKIPPED: &str = " That setting was skipped; the rule still applies.";

const KNOWN_RULE_KEYS: &[&str] = &[
    "name",
    "host",
    "url",
    "folder",
    "space",
    "kind",
    "download",
    "sleep",
    "unload_after",
    "open_in_space",
    "rewrite",
    "download_to",
    "run",
    "on",
];
const MATCH_KEYS: &[&str] = &["host", "url", "folder", "space", "kind", "download"];
const SLEEP_LEVELS: &[&str] = &["always-awake", "doze", "freeze", "unload"];
const TAB_KINDS: &[&str] = &["essential", "pinned", "today"];
const REWRITE_PLACEHOLDERS: &[&str] = &["scheme", "host", "path", "query", "fragment", "url"];
/// The action keys, in evaluation order.
pub const ACTION_KEYS: &[&str] = &["sleep", "open_in_space", "rewrite", "download_to", "run"];
/// Events a `run` hook can fire on.
pub const RUN_EVENTS: &[&str] = &[
    "page-loaded",
    "tab-opened",
    "tab-slept",
    "tab-woke",
    "download-finished",
];

/// `sleep` is applied now; every other action is parsed and checked but applied later.
pub fn is_later_key(key: &str) -> bool {
    key != "sleep"
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Severity {
    /// One key or setting was skipped.
    Warning,
    /// A whole rule was skipped.
    Error,
}

impl Severity {
    pub fn as_str(self) -> &'static str {
        match self {
            Severity::Warning => "warning",
            Severity::Error => "error",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Problem {
    pub file: String,
    /// 0 = the whole file.
    pub line: usize,
    pub severity: Severity,
    /// A plain sentence, without the "line N:" prefix.
    pub message: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct SyntaxError {
    pub line: usize,
    pub column: usize,
    pub message: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct NeverApplies {
    pub key: String,
    pub event: String,
    pub winner_label: String,
    pub winner_file: String,
    pub winner_line: usize,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Rule {
    pub file: String,
    pub line: usize,
    pub index: usize,
    pub name: Option<String>,
    pub host: Option<Vec<String>>,
    pub url: Option<Vec<String>>,
    pub folder: Option<Vec<String>>,
    pub space: Option<Vec<String>>,
    pub kind: Option<Vec<String>>,
    pub download: Option<Vec<String>>,
    pub sleep: String,
    pub unload_after: String,
    pub unload_after_ms: i64,
    pub open_in_space: String,
    pub rewrite: String,
    pub download_to: String,
    pub run: Vec<String>,
    pub on: String,
    pub never_applies: Vec<NeverApplies>,
}

impl Rule {
    /// The rule's name, or "Rule 4".
    pub fn label(&self) -> String {
        match &self.name {
            Some(n) => n.clone(),
            None => format!("Rule {}", self.index),
        }
    }

    pub fn has_run(&self) -> bool {
        !self.run.is_empty()
    }

    /// Later-only actions this rule sets, in key order.
    pub fn later_actions(&self) -> Vec<&'static str> {
        let mut out = Vec::new();
        if !self.open_in_space.is_empty() {
            out.push("open_in_space");
        }
        if !self.rewrite.is_empty() {
            out.push("rewrite");
        }
        if !self.download_to.is_empty() {
            out.push("download_to");
        }
        if self.has_run() {
            out.push("run");
        }
        out
    }

    pub fn sets_key(&self, key: &str, event: &str) -> bool {
        match key {
            "sleep" => !self.sleep.is_empty(),
            "open_in_space" => !self.open_in_space.is_empty(),
            "rewrite" => !self.rewrite.is_empty(),
            "download_to" => !self.download_to.is_empty(),
            "run" => self.has_run() && (event.is_empty() || self.on == event),
            _ => false,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileResult {
    pub file: String,
    pub ok: bool,
    pub error: SyntaxError,
    pub version: i64,
    pub rules: Vec<Rule>,
    pub problems: Vec<Problem>,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct RuleSet {
    pub files: Vec<FileResult>,
    pub rules: Vec<Rule>,
    pub problems: Vec<Problem>,
}

/// What a rule is matched against. Empty fields are unknown and never match a key that needs them.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Target {
    pub url: String,
    pub space_name: String,
    pub space_id: String,
    /// Nearest folder first, then its parents.
    pub folders: Vec<String>,
    pub kind: String,
    pub download_ext: String,
    pub download_mime: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Decision {
    pub key: String,
    pub event: String,
    pub matched: bool,
    pub value: String,
    pub unload_after: String,
    pub unload_after_ms: i64,
    pub later: bool,
    pub rule_label: String,
    pub rule_file: String,
    pub rule_line: usize,
}

// ---- small helpers ----

fn is_control(c: char) -> bool {
    (c as u32) < 0x20 || c as u32 == 0x7f
}

fn has_control(s: &str, allow_tab: bool) -> bool {
    s.chars()
        .any(|c| !(allow_tab && c == '\t') && is_control(c))
}

fn has_whitespace_or_control(s: &str) -> bool {
    s.chars().any(|c| c.is_whitespace() || is_control(c))
}

fn is_bare_key_char(c: char) -> bool {
    c.is_ascii_alphanumeric() || c == '_' || c == '-'
}

/// Per-character lower case with no context (no Greek final-sigma rule), the same as Qt's
/// `QString::toLower`.
fn eq_ignore_case(a: &str, b: &str) -> bool {
    a.chars()
        .flat_map(char::to_lowercase)
        .eq(b.chars().flat_map(char::to_lowercase))
}

/// Control characters in text echoed back in a message are written as `\u001b`, so a message
/// can't repaint a terminal.
fn escape_controls(s: String) -> String {
    let bad = |c: char| {
        c.is_control()
            || matches!(c as u32, 0x061c | 0x200b..=0x200f | 0x2028..=0x202e | 0x2066..=0x2069)
    };
    if !s.chars().any(bad) {
        return s;
    }
    let mut out = String::with_capacity(s.len() + 16);
    for c in s.chars() {
        if bad(c) {
            out.push_str(&format!("\\u{:04x}", c as u32));
        } else {
            out.push(c);
        }
    }
    out
}

/// Text for a terminal: every line of `s` with its control characters escaped (see
/// `escape_controls`); the line breaks stay.
pub fn escape_for_terminal(s: &str) -> String {
    s.split('\n')
        .map(|line| escape_controls(line.to_owned()))
        .collect::<Vec<_>>()
        .join("\n")
}

fn did_you_mean(word: &str, choices: &[&str]) -> String {
    let s = suggest(word, choices);
    if s.is_empty() {
        String::new()
    } else {
        format!(" Did you mean \"{s}\"?")
    }
}

/// Levenshtein distance over characters.
pub fn edit_distance(a: &str, b: &str) -> usize {
    let x: Vec<char> = a.chars().collect();
    let y: Vec<char> = b.chars().collect();
    let mut prev: Vec<usize> = (0..=y.len()).collect();
    let mut curr = vec![0usize; y.len() + 1];
    for i in 1..=x.len() {
        curr[0] = i;
        for j in 1..=y.len() {
            let cost = usize::from(x[i - 1] != y[j - 1]);
            curr[j] = (prev[j] + 1).min(curr[j - 1] + 1).min(prev[j - 1] + cost);
        }
        std::mem::swap(&mut prev, &mut curr);
    }
    prev[y.len()]
}

/// A close known word (edit distance ≤ 2, and at most half the word), or "".
pub fn suggest(word: &str, choices: &[&str]) -> String {
    let lw = word.to_ascii_lowercase();
    let mut best = usize::MAX;
    let mut best_choice = "";
    for c in choices {
        let d = edit_distance(&lw, c);
        if d < best {
            best = d;
            best_choice = c;
        }
    }
    if best_choice.is_empty() || best > 2 || best * 2 > word.chars().count() || best_choice == word
    {
        return String::new();
    }
    best_choice.to_owned()
}

fn strip_fragment(s: &str) -> &str {
    match s.find('#') {
        Some(i) => &s[..i],
        None => s,
    }
}

fn scheme_end(t: &str) -> Option<usize> {
    let bytes: Vec<char> = t.chars().collect();
    if bytes.is_empty() || !bytes[0].is_ascii_alphabetic() {
        return None;
    }
    let mut j = 1;
    while j < bytes.len() {
        let c = bytes[j];
        if c.is_ascii_alphanumeric() || c == '+' || c == '-' || c == '.' {
            j += 1;
        } else {
            break;
        }
    }
    if j < bytes.len() && bytes[j] == ':' {
        Some(j) // ASCII only before this point, so char index == byte index
    } else {
        None
    }
}

fn strip_ascii_tab_or_newline(s: &str) -> String {
    s.chars()
        .filter(|&c| c != '\t' && c != '\r' && c != '\n')
        .collect()
}

fn is_special_scheme(scheme: &str) -> bool {
    matches!(scheme, "http" | "https" | "ws" | "wss" | "ftp")
}

fn normalize_numeric_port(port: &str) -> String {
    if port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
        return port.to_owned();
    }
    let trimmed = port.trim_start_matches('0');
    if trimmed.is_empty() {
        "0".to_owned()
    } else {
        trimmed.to_owned()
    }
}

fn normalize_url_impl(url: &str, pattern: bool) -> (String, String) {
    let owned;
    let t = if pattern {
        url.trim()
    } else {
        owned = strip_ascii_tab_or_newline(url);
        owned.trim()
    };
    let Some(j) = scheme_end(t) else {
        return (t.to_owned(), String::new());
    };
    let scheme = t[..j].to_ascii_lowercase();
    let rest_raw = &t[j + 1..];
    // WHATWG special-scheme backslash normalization (DIFF-01 / RULES-04):
    // convert backslashes before '?' or '#' into '/' so `https://evil.com\@bank.com/`
    // normalizes to `https://evil.com/@bank.com/`, matching Ladybird's URL::Parser.
    let rest_owned;
    let rest = if is_special_scheme(&scheme)
        && rest_raw.len() >= 2
        && matches!(rest_raw.as_bytes()[0], b'/' | b'\\')
        && matches!(rest_raw.as_bytes()[1], b'/' | b'\\')
    {
        let end_idx = rest_raw.find(['?', '#']).unwrap_or(rest_raw.len());
        let mut norm = rest_raw[..end_idx].replace('\\', "/");
        norm.push_str(&rest_raw[end_idx..]);
        rest_owned = norm;
        rest_owned.as_str()
    } else {
        rest_raw
    };
    let Some(after_slashes) = rest.strip_prefix("//") else {
        return (format!("{scheme}:{}", strip_fragment(rest)), String::new());
    };
    let auth_end = after_slashes
        .find(['/', '?', '#'])
        .unwrap_or(after_slashes.len());
    let mut authority = &after_slashes[..auth_end];
    let mut tail = strip_fragment(&after_slashes[auth_end..]).to_owned();
    if let Some(at) = authority.rfind('@') {
        authority = &authority[at + 1..];
    }
    if !pattern || !authority.contains('*') {
        let input = format!("{scheme}://{authority}{}", if pattern { "" } else { &tail });
        let Ok(mut parsed) = url::Url::parse(&input) else {
            return Default::default();
        };
        let host = parsed
            .host_str()
            .unwrap_or_default()
            .trim_end_matches('.')
            .to_owned();
        if host.is_empty() || parsed.port() == Some(0) || parsed.set_host(Some(&host)).is_err() {
            return Default::default();
        }
        if pattern {
            let base = parsed.as_str().trim_end_matches('/');
            if tail.is_empty() || tail.starts_with('?') {
                tail.insert(0, '/');
            }
            return (format!("{base}{tail}"), host);
        }
        return (parsed.into(), host);
    }
    let (mut host, raw_port) = if authority.starts_with('[') {
        match authority.find(']') {
            None => (authority.to_owned(), String::new()),
            Some(close) => {
                let after = &authority[close + 1..];
                let port = after.strip_prefix(':').unwrap_or("").to_owned();
                (authority[..=close].to_owned(), port)
            }
        }
    } else {
        match authority.find(':') {
            Some(colon) => (
                authority[..colon].to_owned(),
                authority[colon + 1..].to_owned(),
            ),
            None => (authority.to_owned(), String::new()),
        }
    };
    host = host.to_ascii_lowercase();
    while host.ends_with('.') {
        host.pop();
    }
    let port = normalize_numeric_port(&raw_port);
    let default_port = port.is_empty()
        || ((scheme == "http" || scheme == "ws") && port == "80")
        || ((scheme == "https" || scheme == "wss") && port == "443");
    let wild_authority = pattern && authority.contains('*');
    if !wild_authority && (tail.is_empty() || tail.starts_with('?')) {
        tail.insert(0, '/');
    }
    let mut out = format!("{scheme}://{host}");
    if !default_port {
        out.push(':');
        out.push_str(&port);
    }
    out.push_str(&tail);
    (out, host)
}

/// Normalizes a URL for matching: lowercase scheme and host, no user info, no default port, no
/// fragment, and "/" for an empty path. Returns the URL and its host ("" when it has none).
pub fn normalize_url(url: &str) -> (String, String) {
    normalize_url_impl(url, false)
}

fn raw_glob_match(pattern: &str, text: &str) -> bool {
    let p: Vec<char> = pattern.chars().collect();
    let t: Vec<char> = text.chars().collect();
    let (mut pi, mut ti) = (0usize, 0usize);
    let mut star: Option<usize> = None;
    let mut mark = 0usize;
    while ti < t.len() {
        if pi < p.len() && p[pi] == '*' {
            star = Some(pi);
            pi += 1;
            mark = ti;
        } else if pi < p.len() && p[pi] == t[ti] {
            pi += 1;
            ti += 1;
        } else if let Some(s) = star {
            pi = s + 1;
            mark += 1;
            ti = mark;
        } else {
            return false;
        }
    }
    while pi < p.len() && p[pi] == '*' {
        pi += 1;
    }
    pi == p.len()
}

fn split_url_for_glob(s: &str, sep_idx: usize) -> (&str, &str, &str) {
    let scheme = &s[..sep_idx];
    let after = &s[sep_idx + 3..];
    let auth_end = after.find(['/', '?', '#']).unwrap_or(after.len());
    (scheme, &after[..auth_end], &after[auth_end..])
}

fn split_authority_host_port(auth: &str) -> (&str, &str) {
    if auth.starts_with('[') {
        match auth.find(']') {
            None => (auth, ""),
            Some(close) => {
                let host = &auth[..=close];
                let after = &auth[close + 1..];
                let port = after.strip_prefix(':').unwrap_or("");
                (host, port)
            }
        }
    } else {
        match auth.find(':') {
            Some(colon) => (&auth[..colon], &auth[colon + 1..]),
            None => (auth, ""),
        }
    }
}

fn match_host_glob(p_host: &str, t_host: &str) -> bool {
    if t_host.is_empty() {
        return false;
    }
    if p_host == "*" {
        return true;
    }
    if let Some(prefix) = p_host.strip_suffix('*') {
        if prefix.is_empty() {
            return true;
        }
        if prefix.ends_with('.') {
            let Some(last_dot) = t_host.rfind('.') else {
                return false;
            };
            if last_dot + 1 >= t_host.len() {
                return false;
            }
            return raw_glob_match(prefix, &t_host[..=last_dot]);
        }
        return raw_glob_match(prefix, t_host);
    }
    raw_glob_match(p_host, t_host)
}

/// Structured (scheme, host, port, tail) URL glob matcher (PREFIX-03): host and port are parsed
/// and matched independently so `*` in a host pattern never crosses `/`, `?`, `#`, `:`, or `@`,
/// and a trailing host `*` (e.g. `https://bank.test*`) never matches a suffix-extended domain
/// like `https://bank.test.evil.test/`.
pub fn glob_match(pattern: &str, text: &str) -> bool {
    let Some(p_sep) = pattern.find("://") else {
        return raw_glob_match(pattern, text);
    };
    let Some(t_sep) = text.find("://") else {
        return false;
    };
    let (p_scheme, p_auth, p_tail) = split_url_for_glob(pattern, p_sep);
    let (t_scheme, t_auth, t_tail) = split_url_for_glob(text, t_sep);

    if !raw_glob_match(p_scheme, t_scheme) {
        return false;
    }
    if t_auth.is_empty() {
        return false;
    }
    if t_auth.contains('@') && !p_auth.contains('@') {
        return false;
    }

    let (p_host, p_port) = split_authority_host_port(p_auth);
    let (t_host, t_port) = split_authority_host_port(t_auth);

    if !match_host_glob(p_host, t_host) {
        return false;
    }

    let terminal_host_wild = p_port.is_empty() && p_tail.is_empty() && p_host.ends_with('*');
    if terminal_host_wild {
        return true;
    }

    if p_port.is_empty() {
        if !t_port.is_empty() {
            return false;
        }
    } else if !raw_glob_match(p_port, t_port) {
        return false;
    }

    if p_tail.is_empty() && p_port.ends_with('*') {
        return true;
    }
    raw_glob_match(p_tail, t_tail)
}

/// PREFIX-06: Lexical + `O_NOFOLLOW` existing-directory component check beneath `home_dir`.
/// Rejects symlinks or non-directories along any existing prefix of `~/Downloads` or
/// `~/Documents`. Missing trailing directories (`ENOENT`) are allowed while `download_to`
/// remains a dormant later action; any eventual write must re-enforce `O_NOFOLLOW` at open time.
pub fn download_to_directory_safe(download_to: &str, home_dir: &Path) -> bool {
    let t = download_to.trim();
    if !download_to_valid(t) || home_dir.as_os_str().is_empty() {
        return false;
    }
    let rel = &t[2..]; // strip leading "~/"
    let Ok(home_c) = CString::new(home_dir.as_os_str().as_bytes()) else {
        return false;
    };
    let mut cur_fd = unsafe {
        libc::open(
            home_c.as_ptr(),
            libc::O_RDONLY | libc::O_DIRECTORY | libc::O_CLOEXEC,
        )
    };
    if cur_fd < 0 {
        let err = io::Error::last_os_error().raw_os_error().unwrap_or(0);
        return err == libc::ENOENT;
    }
    for comp in rel.split('/').filter(|s| !s.is_empty()) {
        let Ok(comp_c) = CString::new(comp.as_bytes()) else {
            unsafe { libc::close(cur_fd) };
            return false;
        };
        let next_fd = unsafe {
            libc::openat(
                cur_fd,
                comp_c.as_ptr(),
                libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            )
        };
        if next_fd < 0 {
            let err = io::Error::last_os_error().raw_os_error().unwrap_or(0);
            unsafe { libc::close(cur_fd) };
            return err == libc::ENOENT;
        }
        unsafe { libc::close(cur_fd) };
        cur_fd = next_fd;
    }
    unsafe { libc::close(cur_fd) };
    true
}

fn strip_star(host: &str) -> &str {
    host.strip_prefix("*.").unwrap_or(host)
}

/// `slack.com` and `*.slack.com` both match `slack.com` and every subdomain; `*` matches any host.
pub fn host_matches(pattern: &str, host: &str) -> bool {
    let mut h = host.to_ascii_lowercase();
    while h.ends_with('.') {
        h.pop();
    }
    if h.is_empty() {
        return false;
    }
    if pattern == "*" {
        return true;
    }
    let base = strip_star(pattern);
    h == base || h.ends_with(&format!(".{base}"))
}

/// The byte offset of the first bad UTF-8 sequence, as `std::str::from_utf8` reports it.
fn first_invalid_utf8(bytes: &[u8]) -> Option<usize> {
    std::str::from_utf8(bytes).err().map(|e| e.valid_up_to())
}

// ---- match-key value checks ----

fn check_host(item: &str, ref_cap: &str) -> Result<String, String> {
    let trimmed = item.trim();
    let t = trimmed.to_ascii_lowercase();
    if t == "*" {
        return Ok(t);
    }
    if t.contains("://") || t.contains('/') {
        return Err(format!(
            "host \"{trimmed}\" isn't a host name. Use url for full addresses, or write just the host, like \"slack.com\". {ref_cap} skipped."
        ));
    }
    let star = t.starts_with("*.");
    let mut base = if star { t[2..].to_owned() } else { t.clone() };
    if base.ends_with('.') {
        base.pop();
    }
    let mut ok =
        !base.is_empty() && !base.starts_with('.') && !base.ends_with('.') && !base.contains("..");
    if ok {
        ok = base.chars().all(|c| {
            c.is_ascii_lowercase()
                || c.is_ascii_digit()
                || c == '-'
                || c == '_'
                || c == '.'
                || c as u32 > 0x7f
        });
    }
    if !ok {
        return Err(format!(
            "host \"{trimmed}\" isn't a valid host name. {ref_cap} skipped."
        ));
    }
    Ok(if star { format!("*.{base}") } else { base })
}

fn check_url_pattern(item: &str, ref_cap: &str) -> Result<String, String> {
    let t = item.trim();
    let mut ok = !t.is_empty() && !has_whitespace_or_control(t);
    if ok && !t.starts_with('*') {
        ok = scheme_end(t).is_some();
    }
    if ok {
        let mut depth = 0i32;
        for c in t.chars() {
            if c == '[' {
                if depth > 0 {
                    ok = false;
                    break;
                }
                depth += 1;
            } else if c == ']' {
                if depth == 0 {
                    ok = false;
                    break;
                }
                depth -= 1;
            }
        }
        ok = ok && depth == 0;
    }
    if !ok {
        return Err(format!(
            "url \"{t}\" isn't a valid pattern. {ref_cap} skipped."
        ));
    }
    Ok(normalize_url_impl(t, true).0)
}

fn check_name(key: &str, item: &str, ref_cap: &str) -> Result<String, String> {
    let t = item.trim();
    if t.is_empty() {
        return Err(format!("{key} can't be empty. {ref_cap} skipped."));
    }
    if has_control(t, false) {
        return Err(format!(
            "{key} \"{t}\" isn't a valid name. {ref_cap} skipped."
        ));
    }
    Ok(t.to_owned())
}

fn check_kind(item: &str, ref_cap: &str) -> Result<String, String> {
    let trimmed = item.trim();
    let t = trimmed.to_ascii_lowercase();
    if TAB_KINDS.contains(&t.as_str()) {
        return Ok(t);
    }
    Err(format!(
        "kind \"{trimmed}\" isn't a tab kind. Use essential, pinned or today. {ref_cap} skipped.{}",
        did_you_mean(trimmed, TAB_KINDS)
    ))
}

fn is_mime_char(c: char) -> bool {
    c.is_ascii_lowercase() || c.is_ascii_digit() || "!#$&^_.+-".contains(c)
}

fn check_download(item: &str, ref_cap: &str) -> Result<String, String> {
    let trimmed = item.trim();
    let mut t = trimmed.to_ascii_lowercase();
    let ok = if let Some(slash) = t.find('/') {
        let ty = &t[..slash];
        let sub = &t[slash + 1..];
        !ty.is_empty()
            && !sub.is_empty()
            && !sub.contains('/')
            && ty.chars().chain(sub.chars()).all(is_mime_char)
    } else {
        if let Some(stripped) = t.strip_prefix('.') {
            t = stripped.to_owned();
        }
        // Counted in UTF-16 units in C++; only ASCII passes the character check anyway.
        !t.is_empty()
            && t.encode_utf16().count() <= 16
            && t.chars()
                .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit())
    };
    if !ok {
        return Err(format!(
            "download \"{trimmed}\" isn't a file extension or type, like \"pdf\" or \"application/epub+zip\". {ref_cap} skipped."
        ));
    }
    Ok(t)
}

fn rewrite_problem(v: &Value) -> Option<String> {
    let base = format!("rewrite must be an address that starts with https:// or http://.{SKIPPED}");
    let Value::Str(s) = v else {
        return Some(base);
    };
    let t = s.trim();
    if t.is_empty() || has_whitespace_or_control(t) {
        return Some(base);
    }
    let lower = t.to_ascii_lowercase();
    if !lower.starts_with("https://") && !lower.starts_with("http://") {
        return Some(base);
    }
    let authority = t
        .split_once("://")
        .unwrap()
        .1
        .split(['/', '?', '#'])
        .next()
        .unwrap_or_default();
    if authority.is_empty() || authority.contains('@') || t.contains('\\') {
        return Some(base);
    }
    let mut i = 0usize;
    while i < t.len() {
        if t[i..].starts_with('{') {
            let Some(rel) = t[i + 1..].find('}') else {
                return Some(format!("rewrite has a \"{{\" that isn't closed.{SKIPPED}"));
            };
            let close = i + 1 + rel;
            let name = &t[i + 1..close];
            if name.contains('{') {
                return Some(format!("rewrite has a \"{{\" that isn't closed.{SKIPPED}"));
            }
            if !REWRITE_PLACEHOLDERS.contains(&name) {
                return Some(format!(
                    "rewrite uses \"{{{name}}}\", which isn't a placeholder. Use {{scheme}}, {{host}}, {{path}}, {{query}}, {{fragment}} or {{url}}.{SKIPPED}"
                ));
            }
            i = close + 1;
        } else {
            i += t[i..].chars().next().map_or(1, char::len_utf8);
        }
    }
    None
}

fn download_to_valid(t: &str) -> bool {
    if t.is_empty() || has_control(t, false) || t.contains('\\') {
        return false;
    }
    // PREFIX-06 / RULES-04: Confine `download_to` strictly to ~/Downloads or ~/Documents
    // (or non-hidden subdirectories within them). Never allow arbitrary absolute paths
    // (/etc/cron.d, /tmp), bare ~, ~/bin, or dot-prefixed segments (.., .config, .ssh).
    let in_allowed_root = t == "~/Downloads"
        || t.starts_with("~/Downloads/")
        || t == "~/Documents"
        || t.starts_with("~/Documents/");
    if !in_allowed_root {
        return false;
    }
    !t.split('/').any(|comp| comp.starts_with('.'))
}

/// `(valid, format_ok, ms)` for `<n>m|h|d`, 1 minute to 7 days.
fn parse_duration_ms(t: &str) -> (bool, bool, i64) {
    let chars: Vec<char> = t.chars().collect();
    if chars.len() < 2 || chars.len() > 7 {
        return (false, false, 0);
    }
    let unit = chars[chars.len() - 1];
    if unit != 'm' && unit != 'h' && unit != 'd' {
        return (false, false, 0);
    }
    let mut n: i64 = 0;
    for c in &chars[..chars.len() - 1] {
        if !c.is_ascii_digit() {
            return (false, false, 0);
        }
        n = n * 10 + i64::from(*c as u8 - b'0');
    }
    let unit_ms = match unit {
        'm' => 60_000,
        'h' => 3_600_000,
        _ => 86_400_000,
    };
    let ms = n * unit_ms;
    ((60_000..=7 * 86_400_000).contains(&ms), true, ms)
}

fn all_ascii_digits(t: &str) -> bool {
    !t.is_empty() && t.chars().all(|c| c.is_ascii_digit())
}

// ---- the parser ----

#[derive(Debug, Clone)]
enum Value {
    Str(String),
    Int(i64),
    Bool,
    Arr(Vec<Value>),
}

#[derive(Debug, Clone)]
struct Entry {
    key: String,
    value: Value,
    line: usize,
}

#[derive(Debug, Clone)]
struct Dupe {
    key: String,
    line: usize,
    first_line: usize,
}

#[derive(Debug, Clone, Default)]
struct RawRule {
    line: usize,
    index: usize,
    entries: Vec<Entry>,
    dupes: Vec<Dupe>,
    /// key -> index in `entries`
    by_key: HashMap<String, usize>,
}

impl RawRule {
    fn find(&self, key: &str) -> Option<&Entry> {
        self.by_key.get(key).map(|&i| &self.entries[i])
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum State {
    Top,
    Rule,
    Ignore,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum St {
    Absent,
    Valid,
    Invalid,
}

struct Parser {
    lines: Vec<Vec<char>>,
    file: String,
    home_dir: Option<PathBuf>,
    li: usize,
    ci: usize,
    list_open: (usize, usize),
    state: State,
    raw: RawRule,
    rule_counter: usize,
    limit_warned: bool,
    version: i64,
    version_line: usize,
    rules: Vec<Rule>,
    problems: Vec<Problem>,
}

type PResult<T> = Result<T, SyntaxError>;

impl Parser {
    fn at_eol(&self) -> bool {
        self.ci >= self.lines[self.li].len()
    }

    fn cur(&self) -> char {
        self.lines[self.li][self.ci]
    }

    fn skip_ws(&mut self) {
        while !self.at_eol() && (self.cur() == ' ' || self.cur() == '\t') {
            self.ci += 1;
        }
    }

    fn fail<T>(&self, message: impl Into<String>) -> PResult<T> {
        Self::fail_at(self.li + 1, self.ci + 1, message)
    }

    fn fail_at<T>(line: usize, column: usize, message: impl Into<String>) -> PResult<T> {
        Err(SyntaxError {
            line,
            column,
            message: escape_controls(message.into()),
        })
    }

    fn add_problem(&mut self, line: usize, severity: Severity, message: String) {
        self.problems.push(Problem {
            file: self.file.clone(),
            line,
            severity,
            message: escape_controls(message),
        });
    }

    /// At a '#': the rest of the line is a comment. TOML allows tab but no other control
    /// characters there (a lone CR included). Fails at the first one.
    fn check_comment(&mut self) -> PResult<()> {
        let start = self.ci + 1;
        let bad = self.lines[self.li][start..]
            .iter()
            .position(|&c| is_control(c) && c != '\t');
        if let Some(k) = bad {
            self.ci = start + k;
            return self.fail("control characters aren't allowed in comments");
        }
        Ok(())
    }

    /// Inside a list: skip spaces, comments and line ends. `Ok(false)` at the end of the file.
    fn skip_list_gap(&mut self) -> PResult<bool> {
        loop {
            self.skip_ws();
            if !self.at_eol() && self.cur() != '#' {
                return Ok(true);
            }
            if !self.at_eol() {
                self.check_comment()?;
            }
            if self.li + 1 >= self.lines.len() {
                return Ok(false);
            }
            self.li += 1;
            self.ci = 0;
        }
    }

    fn parse_basic_string(&mut self) -> PResult<Value> {
        let open = self.ci;
        let not_closed = "this text isn't closed; add a \" before the end of the line";
        self.ci += 1;
        {
            let line = &self.lines[self.li];
            if self.ci + 1 < line.len() && line[self.ci] == '"' && line[self.ci + 1] == '"' {
                self.ci = open;
                return self.fail("multi-line text (\"\"\") isn't supported in rules.toml");
            }
        }
        let mut acc = String::new();
        loop {
            if self.at_eol() {
                self.ci = open;
                return self.fail(not_closed);
            }
            let c = self.cur();
            if c == '"' {
                self.ci += 1;
                break;
            }
            if c == '\\' {
                let esc_start = self.ci;
                self.ci += 1;
                if self.at_eol() {
                    self.ci = open;
                    return self.fail(not_closed);
                }
                let e = self.cur();
                let simple = match e {
                    'b' => Some('\u{8}'),
                    't' => Some('\t'),
                    'n' => Some('\n'),
                    'f' => Some('\u{c}'),
                    'r' => Some('\r'),
                    '"' => Some('"'),
                    '\\' => Some('\\'),
                    _ => None,
                };
                if let Some(ch) = simple {
                    acc.push(ch);
                    self.ci += 1;
                    continue;
                }
                if e == 'u' || e == 'U' {
                    let digits = if e == 'u' { 4 } else { 8 };
                    let msg = if e == 'u' {
                        "\\u needs 4 hex digits"
                    } else {
                        "\\U needs 8 hex digits"
                    };
                    self.ci += 1;
                    let mut code: u32 = 0;
                    for _ in 0..digits {
                        if self.at_eol() {
                            self.ci = esc_start;
                            return self.fail(msg);
                        }
                        let Some(v) = self.cur().to_digit(16) else {
                            self.ci = esc_start;
                            return self.fail(msg);
                        };
                        code = code * 16 + v;
                        self.ci += 1;
                    }
                    match char::from_u32(code) {
                        Some(ch) => acc.push(ch),
                        None => {
                            self.ci = esc_start;
                            return self.fail("this escape isn't a valid character");
                        }
                    }
                    continue;
                }
                self.ci = esc_start;
                return self.fail(format!("\"\\{e}\" isn't a valid escape"));
            }
            if is_control(c) && c != '\t' {
                return self.fail("control characters aren't allowed in text");
            }
            acc.push(c);
            self.ci += 1;
        }
        Ok(Value::Str(acc))
    }

    fn parse_literal_string(&mut self) -> PResult<Value> {
        let open = self.ci;
        self.ci += 1;
        {
            let line = &self.lines[self.li];
            if self.ci + 1 < line.len() && line[self.ci] == '\'' && line[self.ci + 1] == '\'' {
                self.ci = open;
                return self.fail("multi-line text (''') isn't supported in rules.toml");
            }
        }
        let start = self.ci;
        loop {
            if self.at_eol() {
                self.ci = open;
                return self.fail("this text isn't closed; add a ' before the end of the line");
            }
            let c = self.cur();
            if c == '\'' {
                break;
            }
            if is_control(c) && c != '\t' {
                return self.fail("control characters aren't allowed in text");
            }
            self.ci += 1;
        }
        let s: String = self.lines[self.li][start..self.ci].iter().collect();
        self.ci += 1;
        Ok(Value::Str(s))
    }

    fn parse_list(&mut self) -> PResult<Value> {
        let open_line = self.li + 1;
        let open_col = self.ci + 1;
        self.list_open = (open_line, open_col);
        let not_closed = "this list isn't closed; add a ]";
        self.ci += 1;
        let mut items = Vec::new();
        if !self.skip_list_gap()? {
            return Self::fail_at(open_line, open_col, not_closed);
        }
        if self.cur() == ']' {
            self.ci += 1;
            return Ok(Value::Arr(items));
        }
        loop {
            items.push(self.parse_value(true)?);
            if !self.skip_list_gap()? {
                return Self::fail_at(open_line, open_col, not_closed);
            }
            if self.cur() == ',' {
                self.ci += 1;
                if !self.skip_list_gap()? {
                    return Self::fail_at(open_line, open_col, not_closed);
                }
                if self.cur() == ']' {
                    self.ci += 1;
                    return Ok(Value::Arr(items));
                }
                continue;
            }
            if self.cur() == ']' {
                self.ci += 1;
                return Ok(Value::Arr(items));
            }
            return self.fail("expected , or ] in the list");
        }
    }

    fn parse_token(&mut self, in_list: bool) -> PResult<Value> {
        let start = self.ci;
        while !self.at_eol() {
            let c = self.cur();
            if c == ' ' || c == '\t' || c == ',' || c == ']' || c == '#' {
                break;
            }
            self.ci += 1;
        }
        let end = self.ci;
        let tok: String = self.lines[self.li][start..end].iter().collect();
        self.ci = start;
        if in_list {
            // `key = ...` inside a list: the list above was never closed.
            let line = &self.lines[self.li];
            let mut k = end;
            while k < line.len() && (line[k] == ' ' || line[k] == '\t') {
                k += 1;
            }
            if k < line.len() && line[k] == '=' {
                return Self::fail_at(
                    self.list_open.0,
                    self.list_open.1,
                    "this list isn't closed; add a ]",
                );
            }
        }
        if tok.is_empty() {
            return self.fail("expected a value");
        }
        if tok == "true" || tok == "false" {
            self.ci = end;
            return Ok(Value::Bool);
        }
        let unsigned = tok
            .strip_prefix('+')
            .or_else(|| tok.strip_prefix('-'))
            .unwrap_or(&tok);
        let digits_only =
            !unsigned.is_empty() && unsigned.chars().all(|c| c.is_ascii_digit() || c == '_');
        if digits_only {
            let first = unsigned.chars().next().unwrap_or('_');
            let mut grammar =
                first.is_ascii_digit() && !unsigned.ends_with('_') && !unsigned.contains("__");
            if grammar && unsigned.len() > 1 && first == '0' {
                grammar = false;
            }
            if !grammar {
                return self.fail(format!("\"{tok}\" isn't a valid whole number"));
            }
            let negative = tok.starts_with('-');
            let limit: u64 = if negative {
                1u64 << 63
            } else {
                (1u64 << 63) - 1
            };
            let mut n: u64 = 0;
            for c in unsigned.chars() {
                if c == '_' {
                    continue;
                }
                let d = u64::from(c as u8 - b'0');
                if n > (limit - d) / 10 {
                    return self.fail("this number is too large");
                }
                n = n * 10 + d;
            }
            let v = if negative {
                if n == 1u64 << 63 {
                    i64::MIN
                } else {
                    -(n as i64)
                }
            } else {
                n as i64
            };
            self.ci = end;
            return Ok(Value::Int(v));
        }
        if unsigned.chars().next().is_some_and(|c| c.is_ascii_digit())
            || unsigned == "inf"
            || unsigned == "nan"
        {
            return self.fail("only whole numbers like 1 or 90 are supported in rules.toml");
        }
        if tok.chars().all(is_bare_key_char) {
            return self.fail(format!("text needs quotes, like \"{tok}\""));
        }
        self.fail("expected a value: text in quotes, a whole number, true, false or a [list]")
    }

    fn parse_value(&mut self, in_list: bool) -> PResult<Value> {
        if self.at_eol() {
            return self.fail("expected a value");
        }
        match self.cur() {
            '"' => self.parse_basic_string(),
            '\'' => self.parse_literal_string(),
            '[' => {
                if in_list {
                    return self.fail("lists inside lists aren't supported in rules.toml");
                }
                self.parse_list()
            }
            '{' => self.fail("inline tables ({ ... }) aren't supported in rules.toml"),
            _ => self.parse_token(in_list),
        }
    }

    fn parse_header(&mut self) -> PResult<()> {
        let line_no = self.li + 1;
        let array_table = {
            let line = &self.lines[self.li];
            self.ci + 1 < line.len() && line[self.ci + 1] == '['
        };
        let close_msg = if array_table {
            "expected \"]]\" to close the table header"
        } else {
            "expected \"]\" to close the table header"
        };
        self.ci += if array_table { 2 } else { 1 };
        let name_start = self.ci;
        while !self.at_eol() && self.cur() != ']' {
            self.ci += 1;
        }
        if self.at_eol() {
            return self.fail(close_msg);
        }
        let (mut a, mut b) = (name_start, self.ci);
        {
            let line = &self.lines[self.li];
            while a < b && (line[a] == ' ' || line[a] == '\t') {
                a += 1;
            }
            while b > a && (line[b - 1] == ' ' || line[b - 1] == '\t') {
                b -= 1;
            }
        }
        let name: String = self.lines[self.li][a..b].iter().collect();
        self.ci += 1;
        if array_table {
            if self.at_eol() || self.cur() != ']' {
                return self.fail(close_msg);
            }
            self.ci += 1;
        }
        self.skip_ws();
        if !self.at_eol() && self.cur() != '#' {
            return self.fail("expected the end of the line after the table header");
        }
        if !self.at_eol() {
            self.check_comment()?;
        }
        let name_col = name_start + 1;
        if name.is_empty() {
            return Self::fail_at(line_no, name_col, "a table name is missing");
        }
        if name.contains('"') || name.contains('\'') || name.contains('.') {
            return Self::fail_at(
                line_no,
                name_col,
                "quoted or dotted table names aren't supported in rules.toml",
            );
        }
        if !name.chars().all(is_bare_key_char) {
            return Self::fail_at(
                line_no,
                name_col,
                "table names can only use letters, digits, _ and -",
            );
        }

        self.finish_rule();
        if array_table && name == "rule" {
            self.rule_counter += 1;
            if self.rule_counter > MAX_RULES {
                if !self.limit_warned {
                    self.add_problem(
                        line_no,
                        Severity::Warning,
                        "more than 1000 rules; the rest are skipped.".to_owned(),
                    );
                    self.limit_warned = true;
                }
                self.state = State::Ignore;
                return Ok(());
            }
            self.state = State::Rule;
            self.raw = RawRule {
                line: line_no,
                index: self.rule_counter,
                ..RawRule::default()
            };
            return Ok(());
        }
        self.state = State::Ignore;
        let message = if array_table {
            format!("unknown table \"[[{name}]]\", skipped.")
        } else if name == "rule" {
            "[rule] needs two brackets: [[rule]]. Skipped.".to_owned()
        } else if name == "rules" {
            "[rules] settings belong in config.toml, not in the rules file. Skipped.".to_owned()
        } else {
            format!("unknown table \"[{name}]\", skipped.")
        };
        self.add_problem(line_no, Severity::Warning, message);
        Ok(())
    }

    fn parse_all(&mut self) -> PResult<()> {
        while self.li < self.lines.len() {
            self.ci = 0;
            self.skip_ws();
            if self.at_eol() || self.cur() == '#' {
                if !self.at_eol() {
                    self.check_comment()?;
                }
                self.li += 1;
                continue;
            }
            let line_no = self.li + 1;
            if self.cur() == '[' {
                self.parse_header()?;
                self.li += 1;
                continue;
            }
            if self.cur() == '"' || self.cur() == '\'' {
                return self.fail("quoted keys aren't supported in rules.toml");
            }
            let key_start = self.ci;
            while !self.at_eol() && is_bare_key_char(self.cur()) {
                self.ci += 1;
            }
            if self.ci == key_start {
                return self.fail("expected a key, like sleep = \"doze\"");
            }
            let key: String = self.lines[self.li][key_start..self.ci].iter().collect();
            self.skip_ws();
            if !self.at_eol() && self.cur() == '.' {
                return self.fail("dotted keys (a.b = ...) aren't supported in rules.toml");
            }
            if self.at_eol() || self.cur() != '=' {
                return self.fail("expected \"=\" after the key");
            }
            self.ci += 1;
            self.skip_ws();
            let value = self.parse_value(false)?;
            self.skip_ws();
            if !self.at_eol() && self.cur() != '#' {
                return self.fail("expected the end of the line after the value");
            }
            if !self.at_eol() {
                self.check_comment()?;
            }
            self.handle_entry(key, value, line_no);
            self.li += 1;
        }
        self.finish_rule();
        Ok(())
    }

    fn handle_entry(&mut self, key: String, value: Value, line: usize) {
        match self.state {
            State::Ignore => return,
            State::Rule => {
                if let Some(first) = self.raw.find(&key) {
                    let first_line = first.line;
                    self.raw.dupes.push(Dupe {
                        key,
                        line,
                        first_line,
                    });
                } else {
                    self.raw.by_key.insert(key.clone(), self.raw.entries.len());
                    self.raw.entries.push(Entry { key, value, line });
                }
                return;
            }
            State::Top => {}
        }
        if key == "version" {
            if self.version_line > 0 {
                let msg = format!(
                    "\"version\" is set twice; the first one (line {}) is used.",
                    self.version_line
                );
                self.add_problem(line, Severity::Warning, msg);
                return;
            }
            self.version_line = line;
            match value {
                Value::Int(v) if (1..=1000).contains(&v) => {
                    if v > KNOWN_VERSION {
                        self.version = v;
                        self.add_problem(
                            line,
                            Severity::Warning,
                            format!("this file says version {v}; this Ravel knows version {KNOWN_VERSION}. Unknown parts are skipped."),
                        );
                    }
                }
                _ => self.add_problem(
                    line,
                    Severity::Warning,
                    "version must be a whole number from 1 to 1000. Read as version 1.".to_owned(),
                ),
            }
            return;
        }
        if KNOWN_RULE_KEYS.contains(&key.as_str()) {
            self.add_problem(
                line,
                Severity::Warning,
                format!("{key} must be inside a [[rule]] table, skipped."),
            );
            return;
        }
        let msg = format!(
            "unknown setting \"{key}\", skipped.{}",
            did_you_mean(&key, &["version"])
        );
        self.add_problem(line, Severity::Warning, msg);
    }

    fn match_strings(e: &Entry, ref_cap: &str) -> Result<Vec<String>, String> {
        let type_err = || {
            format!(
                "{} must be text or a list of text. {ref_cap} skipped.",
                e.key
            )
        };
        match &e.value {
            Value::Str(s) => Ok(vec![s.clone()]),
            Value::Arr(items) => {
                if items.is_empty() {
                    return Err(format!("{} is an empty list. {ref_cap} skipped.", e.key));
                }
                items
                    .iter()
                    .map(|v| match v {
                        Value::Str(s) => Ok(s.clone()),
                        _ => Err(type_err()),
                    })
                    .collect()
            }
            _ => Err(type_err()),
        }
    }

    fn finish_rule(&mut self) {
        if self.state != State::Rule {
            return;
        }
        self.state = State::Ignore;
        let raw = std::mem::take(&mut self.raw);
        let mut rule = Rule {
            file: self.file.clone(),
            line: raw.line,
            index: raw.index,
            ..Rule::default()
        };

        if let Some(e) = raw.find("name") {
            match &e.value {
                Value::Str(s) if !s.trim().is_empty() && !has_control(s.trim(), false) => {
                    rule.name = Some(s.trim().to_owned());
                }
                _ => self.add_problem(
                    e.line,
                    Severity::Warning,
                    "name must be plain text in quotes; ignored.".to_owned(),
                ),
            }
        }
        let (rref, ref_cap) = match &rule.name {
            Some(n) => (format!("rule \"{n}\""), format!("Rule \"{n}\"")),
            None => (
                format!("rule {}", rule.index),
                format!("Rule {}", rule.index),
            ),
        };

        for e in &raw.entries {
            if !KNOWN_RULE_KEYS.contains(&e.key.as_str()) {
                let msg = format!(
                    "unknown key \"{}\" in {rref}, skipped.{}",
                    e.key,
                    did_you_mean(&e.key, KNOWN_RULE_KEYS)
                );
                self.add_problem(e.line, Severity::Warning, msg);
            }
        }
        for d in &raw.dupes {
            let msg = format!(
                "\"{}\" is set twice in {rref}; the first one (line {}) is used.",
                d.key, d.first_line
            );
            self.add_problem(d.line, Severity::Warning, msg);
        }

        // Match keys: a bad value skips the whole rule.
        let mut any_match = false;
        for key in MATCH_KEYS {
            let Some(e) = raw.find(key) else {
                continue;
            };
            any_match = true;
            let mut items = match Self::match_strings(e, &ref_cap) {
                Ok(items) => items,
                Err(msg) => {
                    self.add_problem(e.line, Severity::Error, msg);
                    return;
                }
            };
            if items.len() > MAX_PATTERNS_PER_KEY {
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    format!("{key} has more than {MAX_PATTERNS_PER_KEY} patterns; the rest are skipped."),
                );
                items.truncate(MAX_PATTERNS_PER_KEY);
            }
            let mut clean = Vec::new();
            for item in &items {
                if item.chars().count() > MAX_PATTERN_CHARS {
                    self.add_problem(
                        e.line,
                        Severity::Warning,
                        format!("a {key} pattern is longer than {MAX_PATTERN_CHARS} characters and was skipped."),
                    );
                    continue;
                }
                let checked = match *key {
                    "host" => check_host(item, &ref_cap),
                    "url" => check_url_pattern(item, &ref_cap),
                    "folder" | "space" => check_name(key, item, &ref_cap),
                    "kind" => check_kind(item, &ref_cap),
                    _ => check_download(item, &ref_cap),
                };
                match checked {
                    Ok(v) => clean.push(v),
                    Err(msg) => {
                        self.add_problem(e.line, Severity::Error, msg);
                        return;
                    }
                }
            }
            if clean.is_empty() {
                self.add_problem(
                    e.line,
                    Severity::Error,
                    format!("{key} has no usable patterns. {ref_cap} skipped."),
                );
                return;
            }
            match *key {
                "host" => rule.host = Some(clean),
                "url" => rule.url = Some(clean),
                "folder" => rule.folder = Some(clean),
                "space" => rule.space = Some(clean),
                "kind" => rule.kind = Some(clean),
                _ => rule.download = Some(clean),
            }
        }
        if !any_match {
            self.add_problem(
                rule.line,
                Severity::Error,
                format!("{ref_cap} matches every tab; add host, url, folder, space or kind, or write host = \"*\" if you mean everything. Skipped."),
            );
            return;
        }

        // Action keys: a bad value skips only that key.
        let mut sleep_st = St::Absent;
        if let Some(e) = raw.find("sleep") {
            match &e.value {
                Value::Str(s) => {
                    let t = s.trim().to_ascii_lowercase();
                    if SLEEP_LEVELS.contains(&t.as_str()) {
                        sleep_st = St::Valid;
                        rule.sleep = t;
                    } else {
                        sleep_st = St::Invalid;
                        let shown = s.trim();
                        let msg = format!(
                            "sleep = \"{shown}\" isn't a level. Use always-awake, doze, freeze or unload.{SKIPPED}{}",
                            did_you_mean(shown, SLEEP_LEVELS)
                        );
                        self.add_problem(e.line, Severity::Warning, msg);
                    }
                }
                _ => {
                    sleep_st = St::Invalid;
                    self.add_problem(
                        e.line,
                        Severity::Warning,
                        format!("sleep must be text in quotes, like \"doze\".{SKIPPED}"),
                    );
                }
            }
        }
        if let Some(e) = raw.find("unload_after") {
            let mut ms = 0i64;
            let problem: Option<String> = match &e.value {
                Value::Int(n) => Some(format!("unload_after = {n} needs a unit, like \"{n}m\".")),
                Value::Str(s) => {
                    let t = s.trim();
                    if all_ascii_digits(t) {
                        Some(format!(
                            "unload_after = \"{t}\" needs a unit, like \"{t}m\"."
                        ))
                    } else {
                        let (valid, format_ok, parsed) = parse_duration_ms(t);
                        ms = parsed;
                        if valid {
                            None
                        } else if format_ok {
                            Some(format!(
                                "unload_after = \"{t}\" is out of range. Use 1 minute to 7 days."
                            ))
                        } else {
                            Some(format!("unload_after = \"{t}\" isn't a time. Use a number and m, h or d, like \"15m\", \"2h\" or \"1d\"."))
                        }
                    }
                }
                _ => Some("unload_after must be text like \"15m\", \"2h\" or \"1d\".".to_owned()),
            };
            if let Some(p) = problem {
                self.add_problem(e.line, Severity::Warning, format!("{p}{SKIPPED}"));
            } else if sleep_st == St::Valid && rule.sleep == "unload" {
                if let Value::Str(s) = &e.value {
                    rule.unload_after = s.trim().to_owned();
                }
                rule.unload_after_ms = ms;
            } else if sleep_st == St::Valid {
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    "unload_after only works with sleep = \"unload\"; ignored.".to_owned(),
                );
            } else if sleep_st == St::Absent {
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    "unload_after only works with sleep = \"unload\" in the same rule; ignored."
                        .to_owned(),
                );
            }
        }
        if let Some(e) = raw.find("open_in_space") {
            let t = match &e.value {
                Value::Str(s) => s.trim().to_owned(),
                _ => String::new(),
            };
            if t.is_empty() || has_control(&t, false) {
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    format!("open_in_space must be a Space name in quotes.{SKIPPED}"),
                );
            } else {
                rule.open_in_space = t;
            }
        }
        if let Some(e) = raw.find("rewrite") {
            match rewrite_problem(&e.value) {
                Some(p) => self.add_problem(e.line, Severity::Warning, p),
                None => {
                    if let Value::Str(s) = &e.value {
                        rule.rewrite = s.trim().to_owned();
                    }
                }
            }
        }
        if let Some(e) = raw.find("download_to") {
            let t = match &e.value {
                Value::Str(s) => s.trim().to_owned(),
                _ => String::new(),
            };
            if !download_to_valid(&t) {
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    format!("download_to must be a folder in your home, like \"~/Documents/Papers\".{SKIPPED}"),
                );
            } else {
                match self.home_dir.as_deref() {
                    None => self.add_problem(
                        e.line,
                        Severity::Warning,
                        format!(
                            "download_to couldn't be verified because your home folder isn't set.{SKIPPED}"
                        ),
                    ),
                    Some(home) if !download_to_directory_safe(&t, home) => self.add_problem(
                        e.line,
                        Severity::Warning,
                        format!(
                            "download_to must not point through a symbolic link or non-folder.{SKIPPED}"
                        ),
                    ),
                    Some(_) => rule.download_to = t,
                }
            }
        }
        let mut on_st = St::Absent;
        let mut on_value = String::new();
        let on_entry = raw.find("on");
        if let Some(e) = on_entry {
            match &e.value {
                Value::Str(s) => {
                    let t = s.trim().to_ascii_lowercase();
                    if RUN_EVENTS.contains(&t.as_str()) {
                        on_st = St::Valid;
                        on_value = t;
                    } else {
                        on_st = St::Invalid;
                        let shown = s.trim();
                        let msg = format!(
                            "on = \"{shown}\" isn't an event. Use page-loaded, tab-opened, tab-slept, tab-woke or download-finished.{SKIPPED}{}",
                            did_you_mean(shown, RUN_EVENTS)
                        );
                        self.add_problem(e.line, Severity::Warning, msg);
                    }
                }
                _ => {
                    on_st = St::Invalid;
                    self.add_problem(
                        e.line,
                        Severity::Warning,
                        format!("on must be text in quotes, like \"download-finished\".{SKIPPED}"),
                    );
                }
            }
        }
        let mut run_st = St::Absent;
        if let Some(e) = raw.find("run") {
            let mut argv: Vec<String> = Vec::new();
            let mut ok = false;
            if let Value::Arr(items) = &e.value {
                ok = !items.is_empty() && items.len() <= MAX_PATTERNS_PER_KEY;
                if ok {
                    for v in items {
                        match v {
                            Value::Str(s)
                                if !has_control(s, false)
                                    && s.chars().count() <= MAX_PATTERN_CHARS =>
                            {
                                argv.push(s.clone());
                            }
                            _ => {
                                ok = false;
                                break;
                            }
                        }
                    }
                }
            }
            if ok {
                let program = argv[0].trim();
                ok = !program.is_empty()
                    && !program.contains('{')
                    && !matches!(
                        program.rsplit('/').next(),
                        Some(
                            "sh" | "bash" | "dash" | "zsh" | "fish" | "python" | "python3" | "env"
                        )
                    )
                    && argv.iter().all(|arg| {
                        let mut rest = arg.clone();
                        for token in [
                            "{url}", "{host}", "{title}", "{file}", "{space}", "{folder}", "{kind}",
                        ] {
                            rest = rest.replace(token, "");
                        }
                        !rest.contains(['{', '}'])
                    });
            }
            if !ok {
                run_st = St::Invalid;
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    format!("run must be a list of words, like [\"notify-send\", \"Saved\", \"{{file}}\"].{SKIPPED}"),
                );
            } else {
                run_st = St::Valid;
                argv[0] = argv[0].trim().to_owned();
                if on_st == St::Valid {
                    rule.run = argv;
                    rule.on = on_value.clone();
                } else if on_st == St::Absent {
                    self.add_problem(
                        e.line,
                        Severity::Warning,
                        format!("run needs on = \"...\" in the same rule: page-loaded, tab-opened, tab-slept, tab-woke or download-finished.{SKIPPED}"),
                    );
                }
            }
        }
        if on_st == St::Valid && run_st == St::Absent {
            if let Some(e) = on_entry {
                self.add_problem(
                    e.line,
                    Severity::Warning,
                    "on only works with run in the same rule; ignored.".to_owned(),
                );
            }
        }

        let any_action = [
            "sleep",
            "unload_after",
            "open_in_space",
            "rewrite",
            "download_to",
            "run",
            "on",
        ]
        .iter()
        .any(|k| raw.find(k).is_some());
        if !any_action {
            self.add_problem(
                rule.line,
                Severity::Warning,
                format!("{ref_cap} doesn't do anything: add sleep, open_in_space, rewrite, download_to or run."),
            );
        }
        self.rules.push(rule);
    }
}

/// Parses one file. `bytes` is the raw file content (it may be larger than [`MAX_FILE_BYTES`]).
/// Enforces `O_NOFOLLOW` directory safety for `download_to` beneath `$HOME` (fails closed with a
/// warning when `$HOME` is unset or empty).
pub fn parse_file(raw_bytes: &[u8], file_name: &str) -> FileResult {
    let home = std::env::var_os("HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from);
    parse_file_with_home(raw_bytes, file_name, home.as_deref())
}

/// Parses one file using an explicit `home_dir` for `O_NOFOLLOW` `download_to` validation.
pub fn parse_file_with_home(
    raw_bytes: &[u8],
    file_name: &str,
    home_dir: Option<&Path>,
) -> FileResult {
    let bytes = raw_bytes;
    if bytes.len() > MAX_FILE_BYTES {
        return FileResult {
            file: file_name.to_owned(),
            ok: false,
            error: SyntaxError {
                line: 0,
                column: 0,
                message: "file exceeds 256 KiB".to_owned(),
            },
            version: KNOWN_VERSION,
            rules: Vec::new(),
            problems: Vec::new(),
        };
    }
    if let Some(bad) = first_invalid_utf8(bytes) {
        let mut line = 1usize;
        let mut line_start = 0usize;
        for (k, b) in bytes[..bad].iter().enumerate() {
            if *b == b'\n' {
                line += 1;
                line_start = k + 1;
            }
        }
        let column = 1 + bytes[line_start..bad]
            .iter()
            .filter(|b| (**b & 0xC0) != 0x80)
            .count();
        return FileResult {
            file: file_name.to_owned(),
            ok: false,
            error: SyntaxError {
                line,
                column,
                message: "this file isn't UTF-8 text".to_owned(),
            },
            version: KNOWN_VERSION,
            rules: Vec::new(),
            problems: Vec::new(),
        };
    }
    let mut text = std::str::from_utf8(bytes).unwrap_or_default();
    if let Some(stripped) = text.strip_prefix('\u{feff}') {
        text = stripped;
    }
    let lines: Vec<Vec<char>> = text
        .split('\n')
        .map(|l| l.strip_suffix('\r').unwrap_or(l).chars().collect())
        .collect();
    let mut parser = Parser {
        lines,
        file: file_name.to_owned(),
        home_dir: home_dir.map(Path::to_path_buf),
        li: 0,
        ci: 0,
        list_open: (0, 0),
        state: State::Top,
        raw: RawRule::default(),
        rule_counter: 0,
        limit_warned: false,
        version: KNOWN_VERSION,
        version_line: 0,
        rules: Vec::new(),
        problems: Vec::new(),
    };
    if let Err(error) = parser.parse_all() {
        return FileResult {
            file: file_name.to_owned(),
            ok: false,
            error,
            version: KNOWN_VERSION,
            rules: Vec::new(),
            problems: Vec::new(),
        };
    }
    let mut problems = parser.problems;
    problems.sort_by_key(|p| p.line); // stable, like std::stable_sort in C++
    if problems.len() > MAX_PROBLEMS_PER_FILE {
        let more = problems.len() - MAX_PROBLEMS_PER_FILE;
        let line = problems[MAX_PROBLEMS_PER_FILE].line;
        problems.truncate(MAX_PROBLEMS_PER_FILE);
        problems.push(Problem {
            file: file_name.to_owned(),
            line,
            severity: Severity::Warning,
            message: format!("...and {more} more problems in this file."),
        });
    }
    FileResult {
        file: file_name.to_owned(),
        ok: true,
        error: SyntaxError::default(),
        version: parser.version,
        rules: parser.rules,
        problems,
    }
}

// ---- never-applies detection ----

fn key_covers(
    e: &Option<Vec<String>>,
    r: &Option<Vec<String>>,
    covers: impl Fn(&str, &str) -> bool,
) -> bool {
    let Some(e) = e else {
        return true;
    };
    let Some(r) = r else {
        return false;
    };
    r.iter().all(|rv| e.iter().any(|ev| covers(ev, rv)))
}

/// Best effort: does every target `r` matches also match `e`?
fn covers(e: &Rule, r: &Rule) -> bool {
    let host_ok = e.host.as_ref().is_some_and(|h| h.iter().any(|v| v == "*"))
        || key_covers(&e.host, &r.host, |ev, rv| {
            if rv == "*" {
                return false;
            }
            let eb = strip_star(ev);
            let rb = strip_star(rv);
            rb == eb || rb.ends_with(&format!(".{eb}"))
        });
    host_ok
        && key_covers(&e.url, &r.url, glob_match)
        && key_covers(&e.folder, &r.folder, |ev, rv| {
            ev == "*" || eq_ignore_case(ev, rv)
        })
        && key_covers(&e.space, &r.space, eq_ignore_case)
        && key_covers(&e.kind, &r.kind, |ev, rv| ev == rv)
        && key_covers(&e.download, &r.download, |ev, rv| ev == rv)
}

fn actions_of(r: &Rule) -> Vec<(&'static str, String)> {
    let mut out = Vec::new();
    if !r.sleep.is_empty() {
        out.push(("sleep", String::new()));
    }
    if !r.open_in_space.is_empty() {
        out.push(("open_in_space", String::new()));
    }
    if !r.rewrite.is_empty() {
        out.push(("rewrite", String::new()));
    }
    if !r.download_to.is_empty() {
        out.push(("download_to", String::new()));
    }
    if r.has_run() {
        out.push(("run", r.on.clone()));
    }
    out
}

fn compute_never_applies(rules: &mut [Rule]) {
    for i in 0..rules.len() {
        let mut found = Vec::new();
        for (key, event) in actions_of(&rules[i]) {
            for e in &rules[..i] {
                if e.sets_key(key, &event) && covers(e, &rules[i]) {
                    found.push(NeverApplies {
                        key: key.to_owned(),
                        event: event.clone(),
                        winner_label: e.label(),
                        winner_file: e.file.clone(),
                        winner_line: e.line,
                    });
                    break;
                }
            }
        }
        rules[i].never_applies = found;
    }
}

/// Joins files in reading order, applies the rule limit and finds rules that can never apply.
pub fn combine(files: Vec<FileResult>) -> RuleSet {
    let mut out = RuleSet::default();
    let mut capped = false;
    for f in &files {
        out.problems.extend(f.problems.iter().cloned());
    }
    for f in &files {
        for r in &f.rules {
            if out.rules.len() >= MAX_RULES {
                if !capped {
                    out.problems.push(Problem {
                        file: r.file.clone(),
                        line: r.line,
                        severity: Severity::Warning,
                        message: "more than 1000 rules in all; the rest are skipped.".to_owned(),
                    });
                    capped = true;
                }
                continue;
            }
            out.rules.push(r.clone());
        }
    }
    compute_never_applies(&mut out.rules);
    out.files = files;
    out
}

fn matches_normalized(rule: &Rule, nurl: &str, host: &str, target: &Target) -> bool {
    if let Some(download) = &rule.download {
        let ext = target.download_ext.trim().to_ascii_lowercase();
        let mime = target.download_mime.trim().to_ascii_lowercase();
        if ext.is_empty() && mime.is_empty() {
            return false;
        }
        if !download
            .iter()
            .any(|d| (!ext.is_empty() && *d == ext) || (!mime.is_empty() && *d == mime))
        {
            return false;
        }
    }
    if let Some(hosts) = &rule.host {
        if host.is_empty() || !hosts.iter().any(|p| host_matches(p, host)) {
            return false;
        }
    }
    if let Some(urls) = &rule.url {
        if nurl.is_empty() || !urls.iter().any(|p| glob_match(p, nurl)) {
            return false;
        }
    }
    if let Some(folders) = &rule.folder {
        if target.folders.is_empty() {
            return false;
        }
        let any = folders
            .iter()
            .any(|p| p == "*" || target.folders.iter().any(|f| eq_ignore_case(p, f)));
        if !any {
            return false;
        }
    }
    if let Some(spaces) = &rule.space {
        if target.space_name.is_empty() && target.space_id.is_empty() {
            return false;
        }
        let any = spaces.iter().any(|p| {
            (!target.space_name.is_empty() && eq_ignore_case(p, &target.space_name))
                || (!target.space_id.is_empty() && eq_ignore_case(p, &target.space_id))
        });
        if !any {
            return false;
        }
    }
    if let Some(kinds) = &rule.kind {
        let k = target.kind.trim().to_ascii_lowercase();
        if k.is_empty() || !kinds.contains(&k) {
            return false;
        }
    }
    true
}

fn decide(r: &Rule, key: &str, event: &str) -> Decision {
    let mut d = Decision {
        key: key.to_owned(),
        event: event.to_owned(),
        matched: true,
        later: is_later_key(key),
        rule_label: r.label(),
        rule_file: r.file.clone(),
        rule_line: r.line,
        ..Decision::default()
    };
    match key {
        "sleep" => {
            d.value = r.sleep.clone();
            d.unload_after = r.unload_after.clone();
            d.unload_after_ms = r.unload_after_ms;
        }
        "open_in_space" => d.value = r.open_in_space.clone(),
        "rewrite" => d.value = r.rewrite.clone(),
        "download_to" => d.value = r.download_to.clone(),
        "run" => d.value = r.run.first().cloned().unwrap_or_default(),
        _ => {}
    }
    d
}

/// For each action key, the first matching rule that sets it. `run` gets one decision per event
/// that has a hook (or one unmatched decision).
pub fn evaluate(rules: &[Rule], target: &Target) -> Vec<Decision> {
    let (nurl, host) = normalize_url(&target.url);
    let mut out = Vec::new();
    for key in ACTION_KEYS.iter().filter(|k| **k != "run") {
        let found = rules
            .iter()
            .find(|r| r.sets_key(key, "") && matches_normalized(r, &nurl, &host, target));
        out.push(match found {
            Some(r) => decide(r, key, ""),
            None => Decision {
                key: (*key).to_owned(),
                later: is_later_key(key),
                ..Decision::default()
            },
        });
    }
    let mut any_run = false;
    for event in RUN_EVENTS {
        if let Some(r) = rules
            .iter()
            .find(|r| r.has_run() && r.on == *event && matches_normalized(r, &nurl, &host, target))
        {
            out.push(decide(r, "run", event));
            any_run = true;
        }
    }
    if !any_run {
        out.push(Decision {
            key: "run".to_owned(),
            later: true,
            ..Decision::default()
        });
    }
    out
}

// ---- JSON (the shared fixture format) ----

pub fn rule_to_json(r: &Rule) -> Json {
    let mut m = Map::new();
    for (key, v) in [
        ("host", &r.host),
        ("url", &r.url),
        ("folder", &r.folder),
        ("space", &r.space),
        ("kind", &r.kind),
        ("download", &r.download),
    ] {
        if let Some(v) = v {
            m.insert(key.to_owned(), json!(v));
        }
    }
    let mut a = Map::new();
    if !r.sleep.is_empty() {
        a.insert("sleep".into(), json!(r.sleep));
    }
    if !r.unload_after.is_empty() {
        a.insert("unload_after".into(), json!(r.unload_after));
        a.insert("unload_after_ms".into(), json!(r.unload_after_ms));
    }
    if !r.open_in_space.is_empty() {
        a.insert("open_in_space".into(), json!(r.open_in_space));
    }
    if !r.rewrite.is_empty() {
        a.insert("rewrite".into(), json!(r.rewrite));
    }
    if !r.download_to.is_empty() {
        a.insert("download_to".into(), json!(r.download_to));
    }
    if r.has_run() {
        a.insert("run".into(), json!(r.run));
        a.insert("on".into(), json!(r.on));
    }
    let never: Vec<Json> = r
        .never_applies
        .iter()
        .map(|n| {
            let mut o = Map::new();
            o.insert("key".into(), json!(n.key));
            if !n.event.is_empty() {
                o.insert("event".into(), json!(n.event));
            }
            o.insert("winner".into(), json!(n.winner_label));
            o.insert("winner_file".into(), json!(n.winner_file));
            o.insert("winner_line".into(), json!(n.winner_line));
            Json::Object(o)
        })
        .collect();
    json!({
        "file": r.file,
        "line": r.line,
        "index": r.index,
        "name": r.name,
        "label": r.label(),
        "match": Json::Object(m),
        "actions": Json::Object(a),
        "later": r.later_actions(),
        "never_applies": never,
    })
}

pub fn rule_set_to_json(set: &RuleSet) -> Json {
    let files: Vec<Json> = set
        .files
        .iter()
        .map(|f| {
            json!({
                "file": f.file,
                "ok": f.ok,
                "version": f.version,
                "rules": f.rules.len(),
                "error": if f.ok { Json::Null } else {
                    json!({ "line": f.error.line, "column": f.error.column, "message": f.error.message })
                },
            })
        })
        .collect();
    let problems: Vec<Json> = set
        .problems
        .iter()
        .map(|p| {
            json!({
                "file": p.file,
                "line": p.line,
                "severity": p.severity.as_str(),
                "message": p.message,
            })
        })
        .collect();
    json!({
        "files": files,
        "rules": set.rules.iter().map(rule_to_json).collect::<Vec<_>>(),
        "problems": problems,
    })
}

pub fn evaluation_to_json(decisions: &[Decision]) -> Json {
    let list: Vec<Json> = decisions
        .iter()
        .map(|d| {
            let mut o = Map::new();
            o.insert("key".into(), json!(d.key));
            if !d.event.is_empty() {
                o.insert("event".into(), json!(d.event));
            }
            o.insert("matched".into(), json!(d.matched));
            o.insert("later".into(), json!(d.later));
            if d.matched {
                o.insert("value".into(), json!(d.value));
                if !d.unload_after.is_empty() {
                    o.insert("unload_after".into(), json!(d.unload_after));
                    o.insert("unload_after_ms".into(), json!(d.unload_after_ms));
                }
                o.insert("rule".into(), json!(d.rule_label));
                o.insert("file".into(), json!(d.rule_file));
                o.insert("line".into(), json!(d.rule_line));
            }
            Json::Object(o)
        })
        .collect();
    json!({ "decisions": list })
}

// ---- reading the files from disk (CLI) ----

/// One rules file found on disk: its path and the name shown in messages.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RulesSource {
    pub path: PathBuf,
    pub display: String,
}

/// `<dir>/rules.toml` (when it exists), then `<dir>/rules.d/*.toml` in file-name order.
pub fn rules_sources(config_dir: &Path) -> Vec<RulesSource> {
    let mut out = Vec::new();
    let main = config_dir.join("rules.toml");
    if !matches!(fs::symlink_metadata(&main), Err(e) if e.kind() == io::ErrorKind::NotFound) {
        out.push(RulesSource {
            path: main,
            display: "rules.toml".to_owned(),
        });
    }
    let drop_in = config_dir.join("rules.d");
    if fs::symlink_metadata(&drop_in).is_ok_and(|m| m.is_symlink()) {
        out.push(RulesSource {
            path: drop_in,
            display: "rules.d".into(),
        });
    } else if let Ok(entries) = fs::read_dir(&drop_in) {
        let mut names: Vec<String> = entries
            .filter_map(Result::ok)
            .filter(|e| !e.file_type().is_ok_and(|t| t.is_dir()))
            .filter_map(|e| e.file_name().into_string().ok())
            .filter(|n| n.ends_with(".toml") && !n.starts_with('.'))
            .collect();
        names.sort(); // byte order, like the shell
        for n in names {
            out.push(RulesSource {
                path: drop_in.join(&n),
                display: format!("rules.d/{n}"),
            });
        }
    }
    out
}

/// Opens `path` for reading without blocking (a FIFO would block a plain open) and checks
/// that what was opened is a regular file. `Ok(None)` when it isn't one.
fn open_regular_file(path: &Path) -> io::Result<Option<fs::File>> {
    use std::os::unix::fs::OpenOptionsExt;
    if !fs::symlink_metadata(path)?.is_file() {
        return Ok(None);
    }
    let file = fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW)
        .open(path)?;
    // The path may have been swapped between the two checks.
    Ok(file.metadata()?.is_file().then_some(file))
}

/// Reads and parses one file. An unreadable file becomes a file-level error; so does a
/// directory, a FIFO or a device, with the same message the shell shows.
pub fn load_source(source: &RulesSource) -> FileResult {
    let home = std::env::var_os("HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from);
    load_source_with_home(source, home.as_deref())
}

/// Reads and parses one file using an explicit `home_dir` for `O_NOFOLLOW` `download_to` checks.
pub fn load_source_with_home(source: &RulesSource, home_dir: Option<&Path>) -> FileResult {
    let unreadable = |message: String| FileResult {
        file: source.display.clone(),
        ok: false,
        error: SyntaxError {
            line: 0,
            column: 0,
            message,
        },
        version: KNOWN_VERSION,
        rules: Vec::new(),
        problems: Vec::new(),
    };
    let read = open_regular_file(&source.path).and_then(|f| {
        use std::io::Read;
        let Some(f) = f else { return Ok(None) };
        let mut buf = Vec::new();
        f.take(MAX_FILE_BYTES as u64 + 1).read_to_end(&mut buf)?;
        Ok(Some(buf))
    });
    match read {
        Ok(Some(bytes)) => parse_file_with_home(&bytes, &source.display, home_dir),
        Ok(None) => unreadable("this isn't a regular file".to_owned()),
        Err(err) if err.kind() == io::ErrorKind::PermissionDenied => {
            unreadable("Ravel isn't allowed to read this file".to_owned())
        }
        Err(err) => unreadable(format!("this file can't be read ({err})")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixtures_dir() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/rules")
    }

    fn fixture_names() -> Vec<String> {
        let mut names: Vec<String> = fs::read_dir(fixtures_dir())
            .expect("tests/fixtures/rules exists")
            .filter_map(Result::ok)
            .filter_map(|e| e.file_name().into_string().ok())
            .filter(|n| n.ends_with(".toml"))
            .collect();
        names.sort();
        names
    }

    /// Every fixture parses to exactly its `.expected.json` (shared with the C++ CTest).
    /// `RAVEL_UPDATE_RULE_FIXTURES=1 cargo test -p ravel-ipc rules` rewrites them; review the diff.
    #[test]
    fn rules_fixtures_match_expected_json() {
        let update = std::env::var_os("RAVEL_UPDATE_RULE_FIXTURES").is_some();
        let names = fixture_names();
        assert!(
            names.len() >= 10,
            "expected the shared fixtures, found {names:?}"
        );
        for name in names {
            let path = fixtures_dir().join(&name);
            let bytes = fs::read(&path).expect("fixture readable");
            let got = rule_set_to_json(&combine(vec![parse_file(&bytes, &name)]));
            let expected_path = fixtures_dir().join(name.replace(".toml", ".expected.json"));
            if update {
                let mut text = serde_json::to_string_pretty(&got).expect("json");
                text.push('\n');
                fs::write(&expected_path, text).expect("write expected");
                continue;
            }
            let expected: Json = serde_json::from_str(
                &fs::read_to_string(&expected_path)
                    .unwrap_or_else(|_| panic!("missing {}", expected_path.display())),
            )
            .expect("expected json parses");
            assert_eq!(
                got, expected,
                "fixture {name} differs from its .expected.json"
            );
        }
    }

    /// The shared evaluation cases (`evaluate.json`): the winner per action key.
    #[test]
    fn rules_evaluation_cases_match() {
        let update = std::env::var_os("RAVEL_UPDATE_RULE_FIXTURES").is_some();
        let mut cases: Json = serde_json::from_str(
            &fs::read_to_string(fixtures_dir().join("evaluate.json")).expect("evaluate.json"),
        )
        .expect("evaluate.json parses");
        let default_file = cases["rules_file"].as_str().expect("rules_file").to_owned();
        let load = |file: &str| {
            let bytes = fs::read(fixtures_dir().join(file)).expect("rules file");
            combine(vec![parse_file(&bytes, file)])
        };
        let default_set = load(&default_file);
        let list = cases["cases"].as_array().expect("cases").clone();
        assert!(list.len() >= 8);
        for (n, case) in list.iter().enumerate() {
            // A case may name its own rules file.
            let own = case["rules_file"].as_str().map(load);
            let set = own.as_ref().unwrap_or(&default_set);
            let t = &case["target"];
            let s = |k: &str| t[k].as_str().unwrap_or("").to_owned();
            let target = Target {
                url: s("url"),
                space_name: s("space_name"),
                space_id: s("space_id"),
                folders: t["folders"]
                    .as_array()
                    .map(|a| {
                        a.iter()
                            .filter_map(|v| v.as_str().map(str::to_owned))
                            .collect()
                    })
                    .unwrap_or_default(),
                kind: s("kind"),
                download_ext: s("download_ext"),
                download_mime: s("download_mime"),
            };
            let got = evaluation_to_json(&evaluate(&set.rules, &target));
            if update {
                cases["cases"][n]["expect"] = got;
                continue;
            }
            assert_eq!(got, case["expect"], "case {}", case["name"]);
        }
        if update {
            let mut text = serde_json::to_string_pretty(&cases).expect("json");
            text.push('\n');
            fs::write(fixtures_dir().join("evaluate.json"), text).expect("write evaluate.json");
        }
    }

    #[test]
    fn rules_helpers() {
        assert_eq!(
            normalize_url("HTTPS://User@WWW.YouTube.com:443/watch?v=1#t=3"),
            (
                "https://www.youtube.com/watch?v=1".to_owned(),
                "www.youtube.com".to_owned()
            )
        );
        assert_eq!(normalize_url("https://reddit.com").0, "https://reddit.com/");
        assert_eq!(
            normalize_url("http://x.org:8080?q").0,
            "http://x.org:8080/?q"
        );
        assert_eq!(normalize_url("about:blank").0, "about:blank");
        assert!(glob_match(
            "https://*.reddit.com/*",
            "https://old.reddit.com/r/x"
        ));
        assert!(!glob_match(
            "https://reddit.com/*",
            "https://old.reddit.com/"
        ));
        assert!(glob_match("*", ""));
        assert!(host_matches("slack.com", "app.slack.com"));
        assert!(host_matches("*.slack.com", "slack.com"));
        assert!(!host_matches("slack.com", "notslack.com"));
        assert_eq!(suggest("sleeep", KNOWN_RULE_KEYS), "sleep");
        assert_eq!(suggest("hots", KNOWN_RULE_KEYS), "host");
        assert_eq!(suggest("x", KNOWN_RULE_KEYS), "");
        assert_eq!(suggest("Sleep", KNOWN_RULE_KEYS), "sleep");
    }

    #[test]
    fn rules_limits_are_enforced() {
        let mut big = String::from("[[rule]]\nhost = [");
        for i in 0..70 {
            big.push_str(&format!("\"h{i}.example\", "));
        }
        big.push_str("]\nsleep = \"doze\"\n");
        let r = parse_file(big.as_bytes(), "big.toml");
        assert!(r.ok);
        assert_eq!(r.rules[0].host.as_ref().map(Vec::len), Some(64));
        assert!(r.problems[0].message.contains("more than 64 patterns"));

        let mut many = String::new();
        for i in 0..1005 {
            many.push_str(&format!(
                "[[rule]]\nhost = \"h{i}.example\"\nsleep = \"doze\"\n"
            ));
        }
        let r = parse_file(many.as_bytes(), "many.toml");
        assert_eq!(r.rules.len(), MAX_RULES);
        assert_eq!(r.problems.len(), 1);

        let mut huge = vec![b'#'; MAX_FILE_BYTES + 10];
        huge[100] = b'\n';
        let r = parse_file(&huge, "huge.toml");
        assert!(!r.ok && r.rules.is_empty());
    }

    #[test]
    fn linked_and_oversized_rules_are_errors() {
        assert_eq!(
            escape_controls("a\u{2028}\u{2029}\u{202e}".into()),
            "a\\u2028\\u2029\\u202e"
        );
        let dir = tempfile::tempdir().unwrap();
        fs::create_dir(dir.path().join("rules.d")).unwrap();
        for file in ["rules.toml", "rules.d/bad.toml"] {
            std::os::unix::fs::symlink("rules.toml", dir.path().join(file)).unwrap();
        }
        fs::write(
            dir.path().join("rules.d/huge.toml"),
            vec![b' '; MAX_FILE_BYTES + 1],
        )
        .unwrap();
        let sources = rules_sources(dir.path());
        assert_eq!(sources.len(), 3);
        for src in sources {
            assert!(!load_source(&src).ok);
        }
    }

    #[test]
    fn rules_sources_read_rules_d_in_name_order() {
        let dir = tempfile::tempdir().expect("tempdir");
        fs::write(dir.path().join("rules.toml"), "").expect("write");
        fs::create_dir(dir.path().join("rules.d")).expect("mkdir");
        // The shell lists rules.d case-sensitively too, so 30-c.TOML is not read.
        for n in [
            "20-b.toml",
            "10-a.toml",
            "notes.txt",
            ".hidden.toml",
            "30-c.TOML",
        ] {
            fs::write(dir.path().join("rules.d").join(n), "").expect("write");
        }
        let names: Vec<String> = rules_sources(dir.path())
            .into_iter()
            .map(|s| s.display)
            .collect();
        assert_eq!(
            names,
            vec!["rules.toml", "rules.d/10-a.toml", "rules.d/20-b.toml"]
        );
    }

    #[test]
    fn fix04_glob_boundary_backslash_and_download_to_confinement() {
        // DIFF-01: WHATWG special-scheme backslash normalization & leading-zero default port
        let (norm, host) = normalize_url("https://evil.com\\@bank.com/");
        assert_eq!(norm, "https://evil.com/@bank.com/");
        assert_eq!(host, "evil.com");
        let (norm2, host2) = normalize_url("ht\ttps://bank.com...:0443/app");
        assert_eq!(norm2, "https://bank.com/app");
        assert_eq!(host2, "bank.com");

        // PREFIX-03: Host-vs-path glob boundaries
        assert!(glob_match(
            "https://*.bank.test/*",
            "https://sub.bank.test/app"
        ));
        assert!(!glob_match(
            "https://*.bank.test/*",
            "https://evil.test/.bank.test/"
        ));
        assert!(!glob_match(
            "https://*.bank.test/*",
            "https://evil.test/?bank.test/"
        ));
        assert!(!glob_match(
            "https://*.bank.test/*",
            "https://bank.test.evil.test/"
        ));
        assert!(!glob_match(
            "https://*.bank.test/*",
            "https://bank.test@evil.test/"
        ));
        assert!(!glob_match(
            "https://bank.test*",
            "https://bank.test.evil.test/"
        ));
        assert!(glob_match("https://bank.test*", "https://bank.test/login"));

        // Structured host+port wildcard positive & negative fixtures (mirroring C++ `test_rules.cpp`):
        assert!(glob_match(
            "https://*.bank.test:8443/*",
            "https://sub.bank.test:8443/app"
        ));
        assert!(!glob_match(
            "https://*.bank.test:8443/*",
            "https://sub.bank.test:9443/app"
        ));
        assert!(!glob_match(
            "https://*.bank.test:8443/*",
            "https://sub.bank.test/app"
        ));
        assert!(!glob_match(
            "https://*.bank.test:8443/*",
            "https://bank.test.evil.test:8443/app"
        ));
        assert!(glob_match(
            "https://*.bank.test:*/*",
            "https://sub.bank.test:8443/app"
        ));
        assert!(glob_match(
            "https://*.bank.test:*/*",
            "https://sub.bank.test/app"
        ));
        assert!(!glob_match(
            "https://*.bank.test:*/*",
            "https://evil.test/.bank.test:8443/app"
        ));
        assert!(glob_match(
            "https://bank.test:80*/*",
            "https://bank.test:8080/app"
        ));
        assert!(!glob_match(
            "https://bank.test:80*/*",
            "https://bank.test:9080/app"
        ));
        assert!(!glob_match(
            "https://bank.test:80*/*",
            "https://bank.test/app"
        ));
        assert!(glob_match("https://[::1]:8443/*", "https://[::1]:8443/api"));
        assert!(!glob_match(
            "https://[::1]:8443/*",
            "https://[::1]:9443/api"
        ));
        assert!(glob_match(
            "https://www.youtube.com/watch*",
            "https://www.youtube.com/watch?v=123"
        ));
        assert!(!glob_match(
            "https://www.youtube.com/watch*",
            "https://www.youtube.com:8443/watch?v=123"
        ));

        // PREFIX-06: download_to strictly confined to ~/Downloads and ~/Documents
        let toml = "\
[[rule]]\nhost = \"a.example\"\ndownload_to = \"/etc/cron.d\"\n\
[[rule]]\nhost = \"b.example\"\ndownload_to = \"/tmp\"\n\
[[rule]]\nhost = \"c.example\"\ndownload_to = \"~/bin\"\n\
[[rule]]\nhost = \"d.example\"\ndownload_to = \"~\"\n\
[[rule]]\nhost = \"e.example\"\ndownload_to = \"~/Downloads/../.ssh\"\n\
[[rule]]\nhost = \"f.example\"\ndownload_to = \"~/Downloads/Invoices\"\n\
[[rule]]\nhost = \"g.example\"\ndownload_to = \"~/Documents/Papers\"\n";
        let res = parse_file(toml.as_bytes(), "dl.toml");
        assert!(res.ok);
        assert_eq!(res.rules.len(), 7);
        for (i, rule) in res.rules.iter().enumerate().take(5) {
            assert!(
                rule.download_to.is_empty(),
                "rule {i} must reject unsafe download_to"
            );
        }
        assert_eq!(res.rules[5].download_to, "~/Downloads/Invoices");
        assert_eq!(res.rules[6].download_to, "~/Documents/Papers");

        // PREFIX-06 O_NOFOLLOW existing-directory component checks (disposable root & nested symlinks)
        let tmp = tempfile::tempdir().expect("tempdir");
        let fake_home = tmp.path().join("home");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(fake_home.join("Downloads/Invoices")).expect("mkdir downloads");
        fs::create_dir_all(&outside).expect("mkdir outside");
        assert!(download_to_directory_safe(
            "~/Downloads/Invoices",
            &fake_home
        ));
        assert!(download_to_directory_safe(
            "~/Downloads/FutureSub",
            &fake_home
        ));
        std::os::unix::fs::symlink(&outside, fake_home.join("Downloads/Escape"))
            .expect("nested symlink");
        assert!(!download_to_directory_safe(
            "~/Downloads/Escape",
            &fake_home
        ));
        assert!(!download_to_directory_safe(
            "~/Downloads/Escape/Sub",
            &fake_home
        ));
        std::os::unix::fs::symlink(&outside, fake_home.join("Documents")).expect("root symlink");
        assert!(!download_to_directory_safe("~/Documents", &fake_home));
        assert!(!download_to_directory_safe(
            "~/Documents/Papers",
            &fake_home
        ));
        fs::write(fake_home.join("Downloads/NotADir"), b"x").expect("write file");
        assert!(!download_to_directory_safe(
            "~/Downloads/NotADir/Sub",
            &fake_home
        ));

        // LOC-07 end-to-end production reader checks (`parse_file_with_home` + `load_source_with_home`):
        // symlinked & non-directory download_to targets are dropped with a Warning while legitimate ones survive.
        let prod_toml = "\
[[rule]]\nhost = \"ok.example\"\ndownload_to = \"~/Downloads/Invoices\"\n\
[[rule]]\nhost = \"root-sym.example\"\ndownload_to = \"~/Documents/Papers\"\n\
[[rule]]\nhost = \"nested-sym.example\"\ndownload_to = \"~/Downloads/Escape/Sub\"\n\
[[rule]]\nhost = \"nondir.example\"\ndownload_to = \"~/Downloads/NotADir/Sub\"\n";
        let rules_path = tmp.path().join("rules.toml");
        fs::write(&rules_path, prod_toml).expect("write rules.toml");
        let src = RulesSource {
            path: rules_path,
            display: "rules.toml".to_owned(),
        };
        let loaded = load_source_with_home(&src, Some(&fake_home));
        assert!(loaded.ok);
        assert_eq!(loaded.rules.len(), 4);
        assert_eq!(loaded.rules[0].download_to, "~/Downloads/Invoices");
        assert!(loaded.rules[1].download_to.is_empty());
        assert!(loaded.rules[2].download_to.is_empty());
        assert!(loaded.rules[3].download_to.is_empty());
        let sym_warnings = loaded
            .problems
            .iter()
            .filter(|p| p.severity == Severity::Warning && p.message.contains("symbolic link"))
            .count();
        assert_eq!(sym_warnings, 3);
    }

    #[test]
    fn fix04_unset_home_child_probe() {
        if std::env::var_os("RAVEL_TEST_UNSET_HOME_CHILD").is_none() {
            return;
        }
        assert!(std::env::var_os("HOME").is_none());
        let toml = "[[rule]]\nhost = \"ok.example\"\ndownload_to = \"~/Downloads/Invoices\"\n";
        let parsed = parse_file(toml.as_bytes(), "rules.toml");
        assert!(parsed.ok);
        assert_eq!(parsed.rules.len(), 1);
        assert!(
            parsed.rules[0].download_to.is_empty(),
            "public parse_file must fail closed on download_to when HOME is unset"
        );
        assert!(parsed
            .problems
            .iter()
            .any(|p| p.severity == Severity::Warning && p.message.contains("home folder")));

        let tmp = tempfile::tempdir().expect("tempdir");
        let path = tmp.path().join("rules.toml");
        fs::write(&path, toml).expect("write rules.toml");
        let loaded = load_source(&RulesSource {
            path,
            display: "rules.toml".to_owned(),
        });
        assert!(loaded.ok);
        assert_eq!(loaded.rules.len(), 1);
        assert!(
            loaded.rules[0].download_to.is_empty(),
            "public load_source must fail closed on download_to when HOME is unset"
        );
        assert!(loaded
            .problems
            .iter()
            .any(|p| p.severity == Severity::Warning && p.message.contains("home folder")));
    }

    #[test]
    fn fix04_unset_home_fails_closed_in_isolated_process() {
        let exe = std::env::current_exe().expect("current_exe");
        let out = std::process::Command::new(exe)
            .env_remove("HOME")
            .env("RAVEL_TEST_UNSET_HOME_CHILD", "1")
            .args([
                "--exact",
                "rules::tests::fix04_unset_home_child_probe",
                "--nocapture",
            ])
            .output()
            .expect("spawn unset-HOME child test");
        assert!(
            out.status.success(),
            "unset-HOME child probe failed:\nstdout: {}\nstderr: {}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
    }
}
