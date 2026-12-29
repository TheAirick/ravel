//! RAV-57 M2: shell (C++) and CLI/raveld (Rust) read `config.toml` the same way.
//!
//! Every `tests/fixtures/config-parity/*.toml` has a `.expected.json`: whether the file is accepted
//! and the automation settings that come out of it (kill switch, trust, logins, web, domains).
//! `fuzz.expected.json` holds 1000 deterministic mutations of those files with their results. This
//! test writes nothing unless asked; the C++ test (`ravel-config-parity-tests`) reads the same
//! files and must reach the same results, so the two parsers can't drift apart again.
//!
//! `RAVEL_UPDATE_CONFIG_FIXTURES=1 cargo test -p ravel-ipc --test config_parity` rewrites the
//! expected files from the Rust loader; review the diff.

use std::fs;
use std::path::{Path, PathBuf};

use ravel_ipc::config::{known_config_sections, RavelConfig};
use serde_json::{json, Map, Value};

const FUZZ_CASES: usize = 1000;

fn fixtures_dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/config-parity")
}

fn fixture_names() -> Vec<String> {
    let mut names: Vec<String> = fs::read_dir(fixtures_dir())
        .expect("tests/fixtures/config-parity exists")
        .filter_map(|e| e.ok())
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| n.ends_with(".toml"))
        .collect();
    names.sort();
    names
}

/// What both sides must agree on for one file (the same shape the C++ test builds).
fn summary(bytes: &[u8]) -> Value {
    let Ok((cfg, _warnings)) = RavelConfig::from_toml_bytes_compat(bytes) else {
        return json!({ "ok": false });
    };
    let a = &cfg.automation;
    let mut spaces = Map::new();
    for (key, policy) in &a.spaces {
        spaces.insert(
            key.clone(),
            json!({
                "trust": policy.trust.map(|t| t.as_str()),
                "logins": policy.logins.map(|l| l.as_str()),
                "web": policy.web.map(|w| w.as_str()),
                "allow_agent_auth": policy.allow_agent_auth,
                "allowed_domains": policy.allowed_domains,
            }),
        );
    }
    json!({
        "ok": true,
        "scrolling": {
            "smooth": cfg.scrolling.smooth,
        },
        "privacy": {
            "block_ads_and_trackers": cfg.privacy.block_ads_and_trackers,
            "hide_cookie_popups": cfg.privacy.hide_cookie_popups,
            "update_lists_daily": cfg.privacy.update_lists_daily,
            "allowed_sites": cfg.privacy.allowed_sites,
        },
        "automation": {
            "enabled": a.enabled,
            "automation_space_enabled": a.automation_space_enabled,
            "default_trust": a.default_trust.as_str(),
            "allow_agent_auth": a.allow_agent_auth,
            "spaces": spaces,
        },
        // [rules] enabled = false is a kill switch for rules.toml, like automation's.
        "rules": {
            "enabled": cfg.rules.enabled,
            "allow_run": cfg.rules.allow_run,
        }
    })
}

fn updating() -> bool {
    std::env::var_os("RAVEL_UPDATE_CONFIG_FIXTURES").is_some()
}

/// The shell walks only the sections it knows; a section Rust knows and the shell doesn't would be
/// skipped as "unknown" there (RAV-57 review: main's `[rules]`). The C++ test compares its own
/// list with this file.
#[test]
fn config_parity_known_sections_match_fixture() {
    let path = fixtures_dir().join("known-sections.json");
    let got = json!(known_config_sections());
    if updating() {
        let text = serde_json::to_string_pretty(&got).expect("json") + "\n";
        fs::write(&path, text).expect("write known-sections.json");
        return;
    }
    let expected: Value =
        serde_json::from_str(&fs::read_to_string(&path).expect("known-sections.json exists"))
            .expect("known-sections.json parses");
    assert_eq!(
        got, expected,
        "known-sections.json is stale; rerun with RAVEL_UPDATE_CONFIG_FIXTURES=1"
    );
}

#[test]
fn config_parity_fixtures_match_expected_json() {
    let names = fixture_names();
    assert!(
        names.len() >= 80,
        "expected the shared fixtures, found {}",
        names.len()
    );
    for name in names {
        let path = fixtures_dir().join(&name);
        let bytes = fs::read(&path).expect("fixture readable");
        let got = summary(&bytes);
        let expected_path = fixtures_dir().join(name.replace(".toml", ".expected.json"));
        if updating() {
            let text = serde_json::to_string_pretty(&got).expect("json") + "\n";
            fs::write(&expected_path, text).expect("write expected json");
            continue;
        }
        let expected: Value = serde_json::from_str(
            &fs::read_to_string(&expected_path)
                .unwrap_or_else(|_| panic!("{} has no .expected.json", name)),
        )
        .expect("expected json parses");
        assert_eq!(
            got, expected,
            "fixture {name} differs from its .expected.json"
        );
    }
}

/// The files the security cases in the RAV-57 report are about must come out as the report says.
#[test]
fn config_parity_security_cases() {
    let read = |name: &str| summary(&fs::read(fixtures_dir().join(name)).expect("fixture"));
    // `spaces.offspace.trust` followed by `[automation.spaces.offspace]` defines that table twice:
    // invalid TOML, so the whole file is refused and automation is off.
    assert_eq!(read("trust-off-dotted-key.toml")["ok"], false);
    for form in [
        "quoted-key",
        "dotted-in-table",
        "inline-table",
        "literal-string",
    ] {
        let s = read(&format!("trust-off-{form}.toml"));
        assert_eq!(s["ok"], true, "{form}");
        assert_eq!(
            s["automation"]["spaces"]["offspace"]["trust"], "off",
            "{form}: trust = off is read"
        );
    }
    let s = read("logins-sandboxed-quoted.toml");
    assert_eq!(s["automation"]["spaces"]["sandbox"]["logins"], "sandboxed");
    for dup in [
        "chaos-duplicate-key-on-last.toml",
        "chaos-duplicate-table.toml",
    ] {
        assert_eq!(read(dup)["ok"], false, "{dup}: duplicates are refused");
    }
    assert_eq!(read("invalid-utf8-comment.toml")["ok"], false);
}

/// A small deterministic PRNG (xorshift64*), so the corpus is the same on every machine.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }
    fn below(&mut self, n: usize) -> usize {
        if n == 0 {
            0
        } else {
            (self.next() % n as u64) as usize
        }
    }
}

const TOKENS: &[&str] = &[
    "[",
    "]",
    "\"",
    "'",
    "=",
    ".",
    ",",
    "{",
    "}",
    "#",
    "\n",
    " ",
    "\t",
    "true",
    "false",
    "1",
    "\"off\"",
    "\"full-control\"",
    "\"sandboxed\"",
    "automation",
    "spaces",
    "enabled",
    "trust",
    "logins",
    "x",
    "\\u0065",
    "\\",
    "[automation]\n",
    "enabled = true\n",
    "\"enabled\" = true\n",
    "automation.enabled = true\n",
    "trust = \"off\"\n",
    "\"\"\"",
    "'''",
    "[[",
    "]]",
    "\u{0}",
    "\u{feff}",
    "\u{202e}",
    "é",
];

fn mutate(rng: &mut Rng, text: &str) -> String {
    let mut chars: Vec<char> = text.chars().collect();
    let ops = 1 + rng.below(3);
    for _ in 0..ops {
        match rng.below(5) {
            0 if !chars.is_empty() => {
                let i = rng.below(chars.len());
                chars.remove(i);
            }
            1 | 0 => {
                let i = rng.below(chars.len() + 1);
                let tok: Vec<char> = TOKENS[rng.below(TOKENS.len())].chars().collect();
                chars.splice(i..i, tok);
            }
            op => {
                let s: String = chars.iter().collect();
                let mut lines: Vec<String> = s.split('\n').map(str::to_owned).collect();
                let n = lines.len();
                match op {
                    2 => {
                        let i = rng.below(n);
                        let l = lines[i].clone();
                        lines.insert(rng.below(n + 1), l);
                    }
                    3 if n > 1 => {
                        lines.remove(rng.below(n));
                    }
                    _ => {
                        let (i, j) = (rng.below(n), rng.below(n));
                        lines.swap(i, j);
                    }
                }
                chars = lines.join("\n").chars().collect();
            }
        }
    }
    chars.into_iter().collect()
}

fn fuzz_corpus() -> Vec<Value> {
    let mut bases: Vec<String> = Vec::new();
    for name in fixture_names() {
        if let Ok(text) = String::from_utf8(fs::read(fixtures_dir().join(&name)).expect("fixture"))
        {
            bases.push(text);
        }
    }
    let mut rng = Rng(0x5241_565f_3537); // "RAV_57"
    (0..FUZZ_CASES)
        .map(|_| {
            let base = &bases[rng.below(bases.len())];
            let text = mutate(&mut rng, base);
            json!({ "text": text, "summary": summary(text.as_bytes()) })
        })
        .collect()
}

/// Serialize a JSON array with one compact object per line (`[\n  {...},\n  ...\n]\n`).
/// Keeps `fuzz.expected.json` valid JSON for both Rust and Qt while keeping diffs one line per case.
fn format_compact_array(items: &[Value]) -> String {
    let mut out = String::from("[\n");
    for (idx, item) in items.iter().enumerate() {
        out.push_str("  ");
        out.push_str(&serde_json::to_string(item).expect("json"));
        if idx + 1 < items.len() {
            out.push(',');
        }
        out.push('\n');
    }
    out.push_str("]\n");
    out
}

#[test]
fn config_parity_fuzz_corpus_matches() {
    let corpus = fuzz_corpus();
    let path = fixtures_dir().join("fuzz.expected.json");
    if updating() {
        let text = format_compact_array(&corpus);
        fs::write(&path, text).expect("write fuzz corpus");
        return;
    }
    let ok = corpus.iter().filter(|c| c["summary"]["ok"] == true).count();
    assert!(
        ok > 100 && ok < FUZZ_CASES - 100,
        "the mutations reach both outcomes ({ok} of {FUZZ_CASES} accepted)"
    );
    let expected: Value =
        serde_json::from_str(&fs::read_to_string(&path).expect("fuzz.expected.json"))
            .expect("fuzz corpus parses");
    assert_eq!(
        Value::Array(corpus),
        expected,
        "fuzz.expected.json is stale; rerun with RAVEL_UPDATE_CONFIG_FIXTURES=1"
    );
}

#[test]
fn config_parity_media_left_paused() {
    use ravel_ipc::config::MediaLeftPaused;
    let load = |name: &str| {
        let bytes = fs::read(fixtures_dir().join("media").join(name)).expect("fixture readable");
        RavelConfig::from_toml_bytes_compat(&bytes)
    };
    let (show_cfg, show_warn) = load("media-left-paused-show.toml").expect("show parses");
    assert_eq!(show_cfg.media.left_paused, MediaLeftPaused::Show);
    assert!(show_warn.is_empty());

    let (hide_cfg, hide_warn) = load("media-left-paused-hide.toml").expect("hide parses");
    assert_eq!(hide_cfg.media.left_paused, MediaLeftPaused::Hide);
    assert!(hide_warn.is_empty());

    let (future_cfg, future_warn) =
        load("media-left-paused-future-value.toml").expect("future value compat parses");
    assert_eq!(future_cfg.media.left_paused, MediaLeftPaused::Show);
    assert!(future_warn.contains(&"media.left_paused".to_string()));

    assert!(load("media-left-paused-invalid-type.toml").is_err());
}

#[test]
fn config_parity_peek_links() {
    use ravel_ipc::config::PeekLinkTarget;
    let load = |name: &str| {
        let bytes = fs::read(fixtures_dir().join("peek").join(name)).expect("fixture readable");
        RavelConfig::from_toml_bytes_compat(&bytes)
    };
    let (cfg, warn) = load("peek-links-valid.toml").expect("valid peek links parses");
    assert!(warn.is_empty());
    assert!(!cfg.peek.new_tab_links);
    assert_eq!(cfg.peek.pinned_links, PeekLinkTarget::Normal);
    assert_eq!(cfg.peek.tab_links, PeekLinkTarget::Peek);
    assert_eq!(
        cfg.peek.sites.get("example.com"),
        Some(&PeekLinkTarget::Normal)
    );
    assert_eq!(
        cfg.peek.sites.get("sub.example.org"),
        Some(&PeekLinkTarget::Peek)
    );
    assert_eq!(cfg.peek.sites.get("localhost"), Some(&PeekLinkTarget::Peek));
    assert_eq!(
        cfg.peek.sites.get("127.0.0.1"),
        Some(&PeekLinkTarget::Normal)
    );

    for bad in [
        "peek-links-invalid-value.toml",
        "peek-links-invalid-type.toml",
        "peek-links-invalid-site.toml",
        "peek-links-uppercase-site.toml",
    ] {
        assert!(load(bad).is_err(), "{bad} must be rejected");
    }
}

#[test]
fn config_parity_upload_folders() {
    let parse = |toml: &str| RavelConfig::from_toml_bytes_compat(toml.as_bytes());

    let (def_cfg, def_warn) = parse("[automation]\nenabled = false\n").expect("defaults");
    assert!(def_warn.is_empty());
    assert_eq!(
        def_cfg.automation.upload_folders,
        vec!["~/Pictures".to_owned(), "~/Downloads".to_owned()]
    );

    let (custom_cfg, custom_warn) = parse(
        "[automation]\nupload_folders = [\"~/Pictures/\", \"/home/user/shared//assets\", \"~/Pictures\"]\n",
    )
    .expect("custom");
    assert!(custom_warn.is_empty());
    assert_eq!(
        custom_cfg.automation.upload_folders,
        vec![
            "~/Pictures".to_owned(),
            "/home/user/shared/assets".to_owned()
        ]
    );

    let (empty_cfg, _) = parse("[automation]\nupload_folders = []\n").expect("empty");
    assert!(empty_cfg.automation.upload_folders.is_empty());

    for bad in [
        "[automation]\nupload_folders = [\"/\"]\n",
        "[automation]\nupload_folders = [\"~\"]\n",
        "[automation]\nupload_folders = [\"~/.ssh\"]\n",
        "[automation]\nupload_folders = [\"~/Pictures/../Secrets\"]\n",
        "[automation]\nupload_folders = [\"/etc\"]\n",
        "[automation]\nupload_folders = \"~/Pictures\"\n",
    ] {
        assert!(parse(bad).is_err(), "must reject {bad:?}");
    }
}
