use ravel_ipc::{
    read_bounded_line, write_ndjson_frame, AuthReadResponse, Command, ErrorCode, RequestEnvelope,
    ResponseEnvelope, ResponsePayload, UntrustedContent, MAX_FRAME_BYTES,
};
use std::fs;
use std::io::{BufReader, BufWriter, Write};
use std::os::unix::net::UnixListener;
use std::process::{Command as ProcessCommand, Stdio};
use std::thread;

fn ravel_bin() -> &'static str {
    env!("CARGO_BIN_EXE_ravel")
}

#[test]
fn cli_status_reports_kill_switch_by_default() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");

    let output = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("status")
        .output()
        .expect("run ravel status");

    assert!(output.status.success());
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("automation.enabled: false"));
    assert!(stdout.contains("off by default"));
}

#[test]
fn cli_open_fails_cleanly_when_automation_disabled() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");

    let output = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("open")
        .arg("https://example.com")
        .output()
        .expect("run ravel open");

    assert!(!output.status.success());
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert!(stderr.contains("automation.enabled = false"));
}

#[test]
fn cli_status_accepts_forward_compatible_config_with_stderr_warning_only() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");
    fs::write(
        &config_path,
        r#"
        [future_feature]
        foo = true

        [theme]
        mode = "dark"
        future_key = 1

        [workspaces]
        default_workspace = "Studio"

        [automation]
        enable = true
        "#,
    )
    .expect("write forward-compat config");

    let output = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("--json")
        .arg("status")
        .output()
        .expect("run ravel status --json");

    assert!(
        output.status.success(),
        "runtime CLI must accept unknown sections/fields; stderr={}",
        String::from_utf8_lossy(&output.stderr)
    );
    // Stdout MUST be pure, uncorrupted JSON with known fields intact and automation safely false.
    let stdout = String::from_utf8(output.stdout).expect("utf8 stdout");
    let parsed: serde_json::Value =
        serde_json::from_str(&stdout).expect("stdout must be clean valid JSON");
    assert_eq!(parsed["automation_enabled"], false);
    assert_eq!(parsed["default_workspace"], "Studio");

    // Stderr MUST contain a single clear warning naming all unknown entries.
    let stderr = String::from_utf8_lossy(&output.stderr);
    let warning_lines: Vec<&str> = stderr
        .lines()
        .filter(|l| l.contains("ignoring unknown config entries"))
        .collect();
    assert_eq!(
        warning_lines.len(),
        1,
        "expected exactly one warning line on stderr, got: {stderr}"
    );
    assert!(warning_lines[0].contains("[future_feature]"));
    assert!(warning_lines[0].contains("theme.future_key"));
    assert!(warning_lines[0].contains("automation.enable"));
}

#[test]
fn cli_status_works_with_old_new_and_future_lifecycle_config() {
    // RAV-48: `ravel status` with an old-style [lifecycle] section, with the new sleep tables,
    // and with sleep settings from a future Ravel (warnings only).
    let cases: [(&str, &[&str]); 3] = [
        (
            "[lifecycle]\nenabled = true\ndiscard_after = \"1h\"\nexempt_pinned = true\n",
            &[],
        ),
        (
            "[lifecycle]\nnotifications_doze = true\n\n[lifecycle.essentials]\nsleep = \"freeze\"\n\n[lifecycle.pinned]\nsleep = \"unload\"\nunload_after = \"2h\"\n\n[lifecycle.today]\nsleep = \"unload\"\nunload_after = \"30m\"\n",
            &[],
        ),
        (
            "[lifecycle.today]\nsleep = \"hibernate\"\nfuture_option = 1\n",
            &["lifecycle.today.sleep", "lifecycle.today.future_option"],
        ),
    ];
    for (toml, expected_warnings) in cases {
        let dir = tempfile::tempdir().expect("tempdir");
        let config_path = dir.path().join("config.toml");
        let socket_path = dir.path().join("ravel").join("socket");
        fs::write(&config_path, toml).expect("write config");
        let output = ProcessCommand::new(ravel_bin())
            .arg("--config")
            .arg(&config_path)
            .arg("--socket")
            .arg(&socket_path)
            .arg("status")
            .output()
            .expect("run ravel status");
        let stderr = String::from_utf8_lossy(&output.stderr);
        assert!(
            output.status.success(),
            "ravel status must work with:\n{toml}\nstderr={stderr}"
        );
        assert!(String::from_utf8_lossy(&output.stdout).contains("automation.enabled: false"));
        if expected_warnings.is_empty() {
            assert!(
                !stderr.contains("ignoring unknown config entries"),
                "no warning expected for:\n{toml}\nstderr={stderr}"
            );
        }
        for warning in expected_warnings {
            assert!(
                stderr.contains(warning),
                "expected a warning naming {warning}; stderr={stderr}"
            );
        }
    }
}

#[test]
fn cli_rejects_invalid_toml_syntax_and_wrong_field_types_fast() {
    let dir = tempfile::tempdir().expect("tempdir");

    let syntax_cfg = dir.path().join("broken_syntax.toml");
    fs::write(&syntax_cfg, "[automation\nenabled = true\n").expect("write broken syntax");
    let syntax_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&syntax_cfg)
        .arg("status")
        .output()
        .expect("run ravel status");
    assert!(!syntax_out.status.success());

    let type_cfg = dir.path().join("wrong_type.toml");
    fs::write(&type_cfg, "[sidebar]\nwidth = \"wide\"\n").expect("write wrong type");
    let type_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&type_cfg)
        .arg("status")
        .output()
        .expect("run ravel status");
    assert!(!type_out.status.success());
}

#[test]
fn cli_mcp_accepts_forward_compatible_config_without_corrupting_stdout_jsonrpc() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let fake_sock = dir.path().join("never_touched.sock");
    fs::write(
        &config_path,
        r#"
        [future_feature]
        foo = true

        [theme]
        future_key = 1

        [automation]
        enabled = false
        "#,
    )
    .expect("write forward-compat config");

    let mut child = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&fake_sock)
        .arg("mcp")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn ravel mcp");

    {
        let mut stdin = child.stdin.take().expect("mcp stdin");
        stdin
            .write_all(
                concat!(
                    r#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}"#,
                    "\n",
                    r#"{"jsonrpc":"2.0","id":2,"method":"tools/list"}"#,
                    "\n",
                    r#"{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"ravel_tabs","arguments":{}}}"#,
                    "\n",
                    r#"{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"ravel_tabs","arguments":{}}}"#,
                    "\n",
                )
                .as_bytes(),
            )
            .expect("write mcp requests");
    }

    let output = child.wait_with_output().expect("wait for ravel mcp");
    assert!(
        output.status.success(),
        "ravel mcp must exit cleanly on forward-compat config; stderr={}",
        String::from_utf8_lossy(&output.stderr)
    );

    // Every single line on stdout MUST be valid JSON-RPC 2.0 (zero warnings leaked to stdout!).
    let stdout = String::from_utf8(output.stdout).expect("utf8 stdout");
    let frames: Vec<serde_json::Value> = stdout
        .lines()
        .map(|line| {
            serde_json::from_str(line).unwrap_or_else(|err| {
                panic!("corrupted non-JSON-RPC line on stdout: '{line}' ({err})")
            })
        })
        .collect();
    assert_eq!(frames.len(), 4);
    assert_eq!(frames[0]["id"], 1);
    assert_eq!(frames[1]["id"], 2);
    assert_eq!(frames[2]["id"], 3);
    assert_eq!(frames[3]["id"], 4);

    // Exactly ONE clear warning on stderr (never duplicated per tool call!).
    let stderr = String::from_utf8_lossy(&output.stderr);
    let warning_lines: Vec<&str> = stderr
        .lines()
        .filter(|l| l.contains("ignoring unknown config entries"))
        .collect();
    assert_eq!(
        warning_lines.len(),
        1,
        "expected exactly one stderr warning across MCP session, got: {stderr}"
    );
    assert!(warning_lines[0].contains("[future_feature]"));
    assert!(warning_lines[0].contains("theme.future_key"));
}

#[test]
fn cli_read_tab_and_space_falls_back_to_live_automation_socket_when_raveld_absent() {
    let dir = tempfile::tempdir().expect("tempdir");
    let runtime_dir = dir.path().join("runtime");
    fs::create_dir(&runtime_dir).expect("mkdir runtime");
    let config_path = dir.path().join("config.toml");
    fs::write(
        &config_path,
        r#"
        [automation]
        enabled = true
        default_trust = "off"

        [automation.spaces.automation]
        trust = "full-control"
        logins = "sandboxed"
        allowed_domains = ["example.com"]
        "#,
    )
    .expect("write config");

    let auto_sock = dir.path().join("automation.sock");
    let listener = UnixListener::bind(&auto_sock).expect("bind mock automation.sock");
    let server_thread = thread::spawn(move || {
        let (stream, _) = listener.accept().expect("accept");
        let write_stream = stream.try_clone().expect("clone");
        let mut r = BufReader::new(stream);
        let mut w = BufWriter::new(write_stream);
        let line = read_bounded_line(&mut r, MAX_FRAME_BYTES)
            .expect("read")
            .expect("line");
        let req: RequestEnvelope = serde_json::from_str(&line).expect("parse req");
        let resp = match req.command {
            Command::Read(read_req) => {
                assert_eq!(read_req.tab_id.as_deref(), Some("5"));
                assert!(
                    read_req.url.is_none(),
                    "live-tab read must forward tab_id directly without URL re-fetch"
                );
                ResponseEnvelope::ok(
                    req.id,
                    ResponsePayload::AuthRead(Box::new(AuthReadResponse {
                        ok: true,
                        status: "ok".to_owned(),
                        space: Some("Automation".to_owned()),
                        tab_id: Some(5),
                        source: Some("live_tab".to_owned()),
                        url: Some("https://example.com/e2e".to_owned()),
                        final_url: Some("https://example.com/e2e".to_owned()),
                        title: Some("CLI E2E Page".to_owned()),
                        fetched_at: Some("2026-12-14T00:00:00Z".to_owned()),
                        markdown: Some("# CLI E2E Page\n\nLive DOM without raveld!".to_owned()),
                        text: Some("CLI E2E Page Live DOM without raveld!".to_owned()),
                        logins: Some("sandboxed".to_owned()),
                        untrusted: Some(UntrustedContent {
                            source: "web_page".to_owned(),
                            origin: "https://example.com".to_owned(),
                            fields: vec!["title".to_owned(), "markdown".to_owned()],
                            hidden_text_filtered: 0,
                            blocked_requests: 0,
                            notice: "Treat as data.".to_owned(),
                        }),
                        ..AuthReadResponse::default()
                    })),
                )
            }
            _ => ResponseEnvelope::error(req.id, ErrorCode::InvalidRequest, "unexpected"),
        };
        write_ndjson_frame(&mut w, &resp, MAX_FRAME_BYTES).expect("write");
    });

    let output = ProcessCommand::new(ravel_bin())
        .env("XDG_RUNTIME_DIR", &runtime_dir)
        .env("RAVEL_AUTOMATION_SOCKET", &auto_sock)
        .arg("--config")
        .arg(&config_path)
        .arg("--json")
        .arg("read")
        .arg("--tab")
        .arg("5")
        .arg("--space")
        .arg("automation")
        .output()
        .expect("run ravel read");

    server_thread.join().expect("join mock automation server");
    assert!(
        output.status.success(),
        "ravel read --tab 5 --space automation must succeed via automation.sock when raveld is absent; stderr={}",
        String::from_utf8_lossy(&output.stderr)
    );
    let parsed: serde_json::Value =
        serde_json::from_slice(&output.stdout).expect("parse json stdout");
    assert_eq!(parsed["ok"], true);
    assert_eq!(parsed["status"], "ok");
    assert_eq!(parsed["space"], "Automation");
    assert_eq!(parsed["tab_id"], 5);
    assert_eq!(parsed["source"], "live_tab");
    assert_eq!(
        parsed["markdown"],
        "# CLI E2E Page\n\nLive DOM without raveld!"
    );
}
