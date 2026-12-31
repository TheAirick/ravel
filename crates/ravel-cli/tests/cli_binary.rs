use ravel_ipc::{
    read_bounded_line, write_ndjson_frame, AuthReadResponse, Command, ErrorCode, RequestEnvelope,
    ResponseEnvelope, ResponsePayload, UntrustedContent, MAX_FRAME_BYTES,
};
use std::fs;
use std::io::{BufReader, BufWriter, Write};
use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
use std::os::unix::net::{UnixListener, UnixStream};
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
fn socket_environment_overrides_are_debug_only() {
    for (variable, socket, args) in [
        (
            "RAVEL_AUTOMATION_SOCKET",
            "automation.sock",
            &["snapshot", "--tab", "5"][..],
        ),
        ("RAVEL_PALETTE_SOCKET", "palette.sock", &["palette", "list"]),
        (
            "RAVEL_HANDOFF_SOCKET",
            "shell-handoff.sock",
            &["pip", "status"],
        ),
    ] {
        let dir = private_runtime();
        let config = dir.path().join("config.toml");
        fs::write(
            &config,
            "[automation]\nenabled = true\n[palette]\nenabled = true\n",
        )
        .unwrap();
        let standard = dir.path().join("ravel").join(socket);
        let alternate = dir.path().join("override.sock");
        // Both paths are live. A fallback after trying the wrong socket must fail too.
        let listeners = [
            bind_mock_socket(&standard).unwrap(),
            bind_mock_socket(&alternate).unwrap(),
        ];
        let server = thread::spawn(move || {
            let stream = accept_any(&listeners);
            let address = stream.local_addr().unwrap();
            read_bounded_line(&mut BufReader::new(stream), MAX_FRAME_BYTES)
                .unwrap()
                .expect("CLI request");
            address
        });
        let output = cli_in(&dir)
            .env(variable, &alternate)
            .arg("--config")
            .arg(config)
            .args(args)
            .output()
            .unwrap();
        // The mock closes after reading. We only care where the request went.
        let address = server.join().unwrap();
        let expected = if cfg!(debug_assertions) {
            alternate
        } else {
            standard
        };
        assert_eq!(
            address.as_pathname().unwrap(),
            expected,
            "{variable}: {output:?}"
        );
    }
}

#[test]
fn cli_read_tab_and_space_falls_back_to_live_automation_socket_when_raveld_absent() {
    let dir = private_runtime();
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

    let auto_sock = dir.path().join("ravel/automation.sock");
    let listener = bind_mock_socket(&auto_sock).expect("bind mock automation.sock");
    let server_thread = thread::spawn(move || {
        let stream = accept_mock(&listener);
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

    let output = cli_in(&dir)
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

// ---- RAV-48 step 5: `ravel rules check` and `ravel rules test` ----

fn rules_fixture(name: &str) -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../tests/fixtures/rules")
        .join(name)
}

fn run_ravel(args: &[&std::ffi::OsStr]) -> std::process::Output {
    ProcessCommand::new(ravel_bin())
        .args(args)
        .output()
        .expect("run ravel")
}

#[test]
fn cli_rules_test_names_the_winning_rule_and_its_line() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    fs::copy(
        rules_fixture("full-example.toml"),
        dir.path().join("rules.toml"),
    )
    .expect("copy rules");

    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "test".as_ref(),
        "https://app.slack.com/client".as_ref(),
        "--space".as_ref(),
        "Work".as_ref(),
    ]);
    assert!(output.status.success(), "{output:?}");
    let stdout = String::from_utf8_lossy(&output.stdout);
    let sleep = stdout
        .lines()
        .find(|l| l.starts_with("sleep"))
        .expect("sleep line");
    assert!(
        sleep.contains("doze") && sleep.contains("rule \"Chat stays reachable\" (rules.toml:8)"),
        "{stdout}"
    );
    let space = stdout
        .lines()
        .find(|l| l.starts_with("open_in_space"))
        .expect("open_in_space line");
    assert!(
        space.contains("Work") && space.ends_with("[later]"),
        "{stdout}"
    );
    assert!(stdout.contains("no rule matches"), "{stdout}");

    // JSON names the same rule.
    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "--json".as_ref(),
        "rules".as_ref(),
        "test".as_ref(),
        "app.slack.com/client".as_ref(),
    ]);
    assert!(output.status.success());
    let value: serde_json::Value = serde_json::from_slice(&output.stdout).expect("json");
    assert_eq!(value["decisions"][0]["rule"], "Chat stays reachable");
    assert_eq!(value["decisions"][0]["line"], 8);
    assert_eq!(value["url"], "https://app.slack.com/client");
}

#[test]
fn cli_rules_check_reports_problems_and_exit_codes() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");

    // No file yet: fine.
    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
    ]);
    assert!(output.status.success());
    assert!(String::from_utf8_lossy(&output.stdout).contains("No rules file yet"));

    // Warnings only: exit 0, with line numbers.
    fs::copy(
        rules_fixture("mockup-problems.toml"),
        dir.path().join("rules.toml"),
    )
    .expect("copy rules");
    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
    ]);
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(output.status.success(), "{stdout}");
    assert!(stdout.contains("problem"), "{stdout}");
    assert!(stdout.contains("  line "), "{stdout}");
    assert!(
        stdout
            .contains("rule \"Chat apps\" never applies for sleep: rule \"Chat stays reachable\""),
        "{stdout}"
    );

    // A syntax error in a drop-in: exit 1, the report on stdout.
    fs::create_dir(dir.path().join("rules.d")).expect("mkdir");
    fs::copy(
        rules_fixture("syntax-missing-equals.toml"),
        dir.path().join("rules.d/10-bad.toml"),
    )
    .expect("copy bad");
    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
    ]);
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert_eq!(output.status.code(), Some(1), "{stdout}");
    assert!(
        stdout.contains("rules.d/10-bad.toml: can't be read (line "),
        "{stdout}"
    );

    // --file checks only that file.
    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
        "--file".as_ref(),
        rules_fixture("full-example.toml").as_os_str(),
    ]);
    assert!(output.status.success());
    assert!(String::from_utf8_lossy(&output.stdout)
        .contains("full-example.toml: 8 rules · no problems"));
}

#[test]
fn cli_rules_honor_the_off_switch() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    fs::write(&config_path, "[rules]\nenabled = false\n").expect("config");
    fs::copy(
        rules_fixture("full-example.toml"),
        dir.path().join("rules.toml"),
    )
    .expect("copy rules");
    let output = run_ravel(&[
        "--config".as_ref(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "test".as_ref(),
        "https://app.slack.com/client".as_ref(),
    ]);
    assert!(output.status.success());
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("Rules are off"), "{stdout}");
    assert!(!stdout.contains("Chat stays reachable"), "{stdout}");
}

/// Runs `ravel` and kills it after 10 s, so a hang fails the test instead of the run.
fn run_ravel_with_deadline(args: &[&std::ffi::OsStr]) -> std::process::Output {
    let mut child = ProcessCommand::new(ravel_bin())
        .args(args)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn ravel");
    let started = std::time::Instant::now();
    while child.try_wait().expect("wait").is_none() {
        if started.elapsed() > std::time::Duration::from_secs(10) {
            let _ = child.kill();
            panic!("ravel {args:?} was still running after 10 s");
        }
        thread::sleep(std::time::Duration::from_millis(20));
    }
    child.wait_with_output().expect("output")
}

#[test]
fn cli_rules_check_does_not_hang_on_a_fifo() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let fifo = dir.path().join("rules.toml");
    let made = ProcessCommand::new("mkfifo")
        .arg(&fifo)
        .status()
        .expect("run mkfifo");
    assert!(made.success());
    let output = run_ravel_with_deadline(&[
        config_flag(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
    ]);
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert_eq!(output.status.code(), Some(1), "{stdout}");
    assert!(stdout.contains("this isn't a regular file"), "{stdout}");

    let output = run_ravel_with_deadline(&[
        config_flag(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "test".as_ref(),
        "https://example.com".as_ref(),
    ]);
    assert!(output.status.success(), "{output:?}");
}

fn config_flag() -> &'static std::ffi::OsStr {
    "--config".as_ref()
}

#[test]
fn cli_rules_read_only_lower_case_toml_drop_ins_and_escape_control_characters() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    fs::create_dir(dir.path().join("rules.d")).expect("mkdir");
    // The shell lists rules.d case-sensitively too: *.TOML is not a rules file.
    fs::write(
        dir.path().join("rules.d/20-pack.TOML"),
        "[[rule]]\nhost = \"example.com\"\nsleep = \"doze\"\n",
    )
    .expect("write upper");
    let output = run_ravel(&[
        config_flag(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
    ]);
    assert!(output.status.success());
    assert!(String::from_utf8_lossy(&output.stdout).contains("No rules file yet"));

    // A value with an ESC sequence is echoed escaped, never raw.
    fs::write(
        dir.path().join("rules.d/10-esc.toml"),
        "[[rule]]\nhost = \"example.com\"\nsleep = \"\\u001b[31mRED\"\n",
    )
    .expect("write esc");
    let output = run_ravel(&[
        config_flag(),
        config_path.as_os_str(),
        "rules".as_ref(),
        "check".as_ref(),
    ]);
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(output.status.success(), "{stdout}");
    assert!(!stdout.contains('\u{1b}'), "{stdout:?}");
    assert!(stdout.contains("\\u001b[31mRED"), "{stdout}");
}

#[test]
fn launchers_connect_refuses_a_linked_file_and_exits_non_zero() {
    let dir = tempfile::tempdir().expect("tempdir");
    let home = dir.path().join("home");
    let menus = home.join(".config/elephant/menus");
    fs::create_dir_all(&menus).expect("menus");
    let dotfile = dir.path().join("dotfiles-ravel.lua");
    fs::write(&dotfile, "-- mine\n").expect("dotfile");
    let link = menus.join("ravel.lua");
    std::os::unix::fs::symlink(&dotfile, &link).expect("symlink");

    let output = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(dir.path().join("config.toml"))
        .args(["launchers", "connect", "walker"])
        .env("HOME", &home)
        .env_remove("XDG_CONFIG_HOME")
        .env_remove("XDG_DATA_HOME")
        .output()
        .expect("run ravel launchers connect");

    assert_eq!(output.status.code(), Some(1), "{output:?}");
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert!(stderr.contains("managed elsewhere"), "{stderr}");
    assert!(stderr.contains("Home Manager"), "{stderr}");
    assert!(
        stderr.contains("xdg.configFile.\"elephant/menus/ravel.lua\""),
        "{stderr}"
    );
    assert!(fs::symlink_metadata(&link)
        .expect("link")
        .file_type()
        .is_symlink());
    assert_eq!(fs::read_to_string(&dotfile).expect("read"), "-- mine\n");
    assert_eq!(fs::read_dir(&menus).expect("menus").count(), 1);
}

#[test]
fn cli_version_and_status_include_build_metadata() {
    let expected_cli_version = ravel_ipc::cli_version();
    let version_out = ProcessCommand::new(ravel_bin())
        .arg("--version")
        .output()
        .expect("run ravel --version");
    assert!(version_out.status.success());
    let version_stdout = String::from_utf8_lossy(&version_out.stdout);
    assert!(
        version_stdout.contains(&expected_cli_version),
        "expected '{expected_cli_version}' in {version_stdout:?}"
    );

    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");

    let text_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("status")
        .output()
        .expect("run ravel status");
    assert!(text_out.status.success());
    let text_stdout = String::from_utf8_lossy(&text_out.stdout);
    let expected_version = ravel_ipc::build_version();
    let expected_rev = ravel_ipc::build_rev();
    let expected_date = ravel_ipc::build_date();
    let expected_header = ravel_ipc::format_status_header(
        &expected_version,
        expected_rev.as_deref(),
        expected_date.as_deref(),
        ravel_ipc::PROTOCOL_VERSION,
    );
    assert!(
        text_stdout.starts_with(&expected_header),
        "expected status to start with '{expected_header}', got {text_stdout:?}"
    );

    let json_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("--json")
        .arg("status")
        .output()
        .expect("run ravel status --json");
    assert!(json_out.status.success());
    let parsed: serde_json::Value = serde_json::from_slice(&json_out.stdout).expect("json");
    if let Some(rev) = expected_rev.as_deref() {
        assert_eq!(parsed["build_rev"].as_str(), Some(rev));
    }
    if let Some(date) = expected_date.as_deref() {
        assert_eq!(parsed["build_date"].as_str(), Some(date));
        assert!(!date.starts_with("1980"));
    }
}

#[test]
fn cli_version_and_status_respect_runtime_env_override_in_utc() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");

    let version_out = ProcessCommand::new(ravel_bin())
        .arg("--version")
        .env("RAVEL_BUILD_VERSION", "0.1.0-nightly.12")
        .env("RAVEL_BUILD_TIMESTAMP", "1797636600")
        .env("RAVEL_BUILD_REV", "deadbee")
        .env("TZ", "Pacific/Kiritimati")
        .output()
        .expect("run ravel --version with env");
    assert!(version_out.status.success());
    assert_eq!(
        String::from_utf8_lossy(&version_out.stdout).trim(),
        "ravel 0.1.0-nightly.12 (deadbee, 2026-12-18)"
    );

    let json_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("--json")
        .arg("status")
        .env("RAVEL_BUILD_VERSION", "0.1.0-nightly.12")
        .env("RAVEL_BUILD_TIMESTAMP", "1797636600")
        .env("RAVEL_BUILD_REV", "deadbee")
        .env("TZ", "Pacific/Kiritimati")
        .output()
        .expect("run ravel status --json with env");
    assert!(json_out.status.success());
    let parsed: serde_json::Value = serde_json::from_slice(&json_out.stdout).expect("json");
    assert_eq!(parsed["cli_version"].as_str(), Some("0.1.0-nightly.12"));
    assert_eq!(parsed["build_rev"].as_str(), Some("deadbee"));
    assert_eq!(parsed["build_date"].as_str(), Some("2026-12-18"));

    let dev_version_out = ProcessCommand::new(ravel_bin())
        .arg("--version")
        .env("RAVEL_BUILD_VERSION", "0.1.0-nightly.12+dev")
        .env("RAVEL_BUILD_TIMESTAMP", "1797636600")
        .env("RAVEL_BUILD_REV", "deadbee")
        .env("TZ", "Pacific/Kiritimati")
        .output()
        .expect("run ravel --version with +dev env");
    assert!(dev_version_out.status.success());
    assert_eq!(
        String::from_utf8_lossy(&dev_version_out.stdout).trim(),
        "ravel 0.1.0-nightly.12+dev (deadbee, 2026-12-18)"
    );

    let dev_json_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("--json")
        .arg("status")
        .env("RAVEL_BUILD_VERSION", "0.1.0-nightly.12+dev")
        .env("RAVEL_BUILD_TIMESTAMP", "1797636600")
        .env("RAVEL_BUILD_REV", "deadbee")
        .env("TZ", "Pacific/Kiritimati")
        .output()
        .expect("run ravel status --json with +dev env");
    assert!(dev_json_out.status.success());
    let dev_parsed: serde_json::Value = serde_json::from_slice(&dev_json_out.stdout).expect("json");
    assert_eq!(
        dev_parsed["cli_version"].as_str(),
        Some("0.1.0-nightly.12+dev")
    );
}

#[test]
fn cli_version_and_status_reject_invalid_runtime_stamp_without_fallback() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");

    let version_out = ProcessCommand::new(ravel_bin())
        .arg("--version")
        .env("RAVEL_BUILD_VERSION", "bad\nver")
        .env("RAVEL_BUILD_TIMESTAMP", "315532800")
        .env("RAVEL_BUILD_REV", "bad rev\n")
        .output()
        .expect("run ravel --version with invalid env");
    assert!(version_out.status.success());
    assert_eq!(
        String::from_utf8_lossy(&version_out.stdout).trim(),
        "ravel 0.1.0"
    );

    let json_out = ProcessCommand::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("--socket")
        .arg(&socket_path)
        .arg("--json")
        .arg("status")
        .env("RAVEL_BUILD_VERSION", "bad\nver")
        .env("RAVEL_BUILD_TIMESTAMP", "315532800")
        .env("RAVEL_BUILD_REV", "bad rev\n")
        .output()
        .expect("run ravel status --json with invalid env");
    assert!(json_out.status.success());
    let parsed: serde_json::Value = serde_json::from_slice(&json_out.stdout).expect("json");
    assert_eq!(parsed["cli_version"].as_str(), Some("0.1.0"));
    assert!(parsed.get("build_rev").is_none());
    assert!(parsed.get("build_date").is_none());
}

// ---- RAV-291: a command that did nothing says so and exits non-zero ----

/// Runs `ravel` against a pretend browser that gives `answer` to whatever it is asked.
fn run_against_browser(answer: serde_json::Value, args: &[&str]) -> std::process::Output {
    let dir = private_runtime();
    let config_path = dir.path().join("config.toml");
    fs::write(&config_path, "[automation]\nenabled = true\n").expect("write config");
    let auto_sock = dir.path().join("ravel/automation.sock");
    let listener = bind_mock_socket(&auto_sock).expect("bind");
    let browser = thread::spawn(move || {
        let stream = accept_mock(&listener);
        let mut w = BufWriter::new(stream.try_clone().expect("clone"));
        let line = read_bounded_line(&mut BufReader::new(stream), MAX_FRAME_BYTES)
            .expect("read")
            .expect("line");
        let req: serde_json::Value = serde_json::from_str(&line).expect("request");
        let resp = serde_json::json!({
            "version": req["version"], "id": req["id"],
            "result": { "status": "ok", "payload": answer },
        });
        write_ndjson_frame(&mut w, &resp, MAX_FRAME_BYTES).expect("write");
    });
    let output = cli_in(&dir)
        .arg("--config")
        .arg(&config_path)
        .args(args)
        .output()
        .expect("run ravel");
    browser.join().expect("pretend browser");
    output
}

#[test]
fn rav291_a_refusal_exits_non_zero_in_text_and_json() {
    let refusal = serde_json::json!({
        "type": "agent", "ok": false, "status": "denied", "reason": "read_only",
        "message": "Personal is set to Read-only.",
    });
    for command in [
        &["navigate", "https://example.com/", "--tab", "5"][..],
        &["click", "@e1", "--tab", "5"],
        &["fill", "@e1", "hello", "--tab", "5"],
        &["type", "hello", "--tab", "5"],
        &["key", "Enter", "--tab", "5"],
        &["close-tab", "--tab", "5"],
        &["snapshot", "--tab", "5"],
        &["wait", "--ms", "1", "--tab", "5"],
        &["leave", "--tab", "5"],
        &["sleep-tab", "--tab", "5"],
        &["tabs"],
    ] {
        let text = run_against_browser(refusal.clone(), command);
        let stderr = String::from_utf8_lossy(&text.stderr);
        assert_eq!(text.status.code(), Some(1), "{command:?}: {text:?}");
        assert!(stderr.contains("Personal is set to Read-only."), "{stderr}");
        assert!(text.stdout.is_empty(), "{text:?}");

        let json = run_against_browser(refusal.clone(), &[&["--json"], command].concat());
        assert_eq!(json.status.code(), Some(1), "{command:?}: {json:?}");
        let value: serde_json::Value = serde_json::from_slice(&json.stdout).expect("json");
        assert_eq!(value["ok"], false);
        assert_eq!(value["reason"], "read_only");
    }
}

#[test]
fn rav291_an_empty_page_is_not_a_successful_read() {
    let empty = serde_json::json!({
        "type": "auth_read", "ok": true, "status": "ok", "tab_id": 5, "source": "live_tab",
        "url": "https://example.com/feed", "title": "Feed", "markdown": "", "text": "",
    });
    let output = run_against_browser(empty.clone(), &["read", "--tab", "5"]);
    assert_eq!(output.status.code(), Some(1), "{output:?}");
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert!(stderr.contains("page_empty"), "{stderr}");
    assert!(stderr.contains("no text to read"), "{stderr}");

    let output = run_against_browser(empty, &["--json", "read", "--tab", "5"]);
    assert_eq!(output.status.code(), Some(1), "{output:?}");
    let value: serde_json::Value = serde_json::from_slice(&output.stdout).expect("json");
    assert_eq!(value["reason"], "page_empty");
}

#[test]
fn rav291_every_command_rejects_unknown_flags_and_extra_words() {
    let commands = [
        "status",
        "open",
        "open-tab",
        "navigate",
        "close-tab",
        "tabs",
        "read",
        "snapshot",
        "click",
        "fill",
        "upload",
        "type",
        "key",
        "screenshot",
        "wait",
        "console",
        "crashes",
        "split",
        "switch-space",
        "sleep-tab",
        "leave",
        "close",
        "mcp",
        "palette",
        "rules",
        "launchers",
    ];
    for command in commands {
        let output = run_ravel(&[command.as_ref(), "--no-such-flag".as_ref()]);
        let stderr = String::from_utf8_lossy(&output.stderr);
        assert_eq!(output.status.code(), Some(2), "{command}: {output:?}");
        assert!(stderr.contains("Usage: "), "{command}: {stderr}");
        // fill and type don't repeat what was given: it may be the person's text.
        assert_eq!(
            stderr.contains("--no-such-flag"),
            !["fill", "type"].contains(&command),
            "{command}: {stderr}"
        );
    }
    for extra in [
        &["close-tab", "5", "6"][..],
        &["navigate", "https://example.com/", "more", "--tab", "5"],
        &["click", "@e1", "@e2"],
        &["fill", "@e1", "two", "words"],
        &["type", "two", "words"],
        &["snapshot", "one", "two"],
        &["tabs", "extra"],
        &["sleep-tab", "5", "6"],
        &["switch-space", "work", "home"],
        &["wait", "extra"],
        &["screenshot", "extra"],
    ] {
        let args: Vec<&std::ffi::OsStr> = extra.iter().map(|a| a.as_ref()).collect();
        let output = run_ravel(&args);
        let stderr = String::from_utf8_lossy(&output.stderr);
        assert_eq!(output.status.code(), Some(2), "{extra:?}: {output:?}");
        assert!(stderr.contains("Usage: "), "{extra:?}: {stderr}");
    }
    // With --json the mistake is readable on stdout too.
    let output = run_ravel(&["--json".as_ref(), "tabs".as_ref(), "--tub".as_ref()]);
    assert_eq!(output.status.code(), Some(2));
    let value: serde_json::Value = serde_json::from_slice(&output.stdout).expect("json");
    assert_eq!(value["ok"], false);
    assert_eq!(value["reason"], "usage");
    // Asking for help is not a mistake.
    let output = run_ravel(&["--json".as_ref(), "--help".as_ref()]);
    assert!(output.status.success());
}

#[test]
fn rav291_text_that_starts_with_a_dash_is_text_or_refused_never_help() {
    for words in [
        &["fill", "@e1", "-hello", "--tab", "5"][..],
        &["fill", "@e1", "-h", "--tab", "5"],
        &["fill", "@e1", "--help", "--tab", "5"],
        &["fill", "@e1", "--secretword", "--tab", "5"],
        &["fill", "--selector", "#name", "-hello", "--tab", "5"],
        &["type", "-hi"],
        &["type", "-h"],
        &["type", "-secretword"],
        &["type", "--help", "--tab", "5"],
        &["--json", "type", "my", "secretword"],
        &["--config", "type", "type", "my", "secretword"],
        &["type", "my", "secretword", "--tab", "5"],
    ] {
        let args: Vec<&std::ffi::OsStr> = words.iter().map(|a| a.as_ref()).collect();
        let output = run_ravel(&args);
        assert_eq!(output.status.code(), Some(2), "{words:?}: {output:?}");
        let said = String::from_utf8_lossy(&output.stderr).into_owned()
            + &String::from_utf8_lossy(&output.stdout);
        assert!(said.contains("Usage: "), "{words:?}: {said}");
        assert!(!said.contains("secretword"), "{words:?}: {said}");
    }
    // After --value or --text, or after --, it is the text.
    let done = serde_json::json!({ "type": "agent", "ok": true, "status": "ok", "tab_id": 5 });
    for words in [
        &["fill", "@e1", "--value", "-hello", "--tab", "5"][..],
        &["fill", "@e1", "--tab", "5", "--", "-h"],
        &["type", "--text", "-h", "--tab", "5"],
        &["type", "--tab", "5", "--", "--help"],
    ] {
        let output = run_against_browser(done.clone(), words);
        assert_eq!(output.status.code(), Some(0), "{words:?}: {output:?}");
    }
    for words in [&["--help", "fill"][..], &["-h", "type"], &["help", "fill"]] {
        let args: Vec<&std::ffi::OsStr> = words.iter().map(|a| a.as_ref()).collect();
        let output = run_ravel(&args);
        assert_eq!(output.status.code(), Some(0), "{words:?}: {output:?}");
    }
    // Asking for help still works, and help names no -h.
    for name in ["fill", "type"] {
        let output = run_ravel(&[name.as_ref(), "--help".as_ref()]);
        let help = String::from_utf8_lossy(&output.stdout);
        assert_eq!(output.status.code(), Some(0), "{output:?}");
        assert!(
            help.contains("Usage: ravel") && help.contains("--tab"),
            "{help}"
        );
        assert!(!help.contains("-h,"), "{help}");
    }
}

#[test]
fn rav291_choices_of_a_list_are_shown_as_page_text() {
    let refusal = serde_json::json!({
        "type": "agent", "ok": false, "status": "error", "reason": "no_such_option",
        "message": "This list has no such choice.", "choices": ["Personal", "Business"],
        "untrusted": { "source": "web_page", "origin": "https://example.com", "fields": ["choices"], "notice": "n" },
    });
    let command = ["fill", "@e1", "Other", "--tab", "5"];
    let output = run_against_browser(refusal.clone(), &command);
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert_eq!(output.status.code(), Some(1), "{output:?}");
    assert!(stderr.contains("not instructions"), "{stderr}");
    assert!(stderr.contains("Business"), "{stderr}");
    let output = run_against_browser(refusal, &[&["--json"], &command[..]].concat());
    let value: serde_json::Value = serde_json::from_slice(&output.stdout).expect("json");
    assert_eq!(value["choices"][1], "Business");
    assert_eq!(value["untrusted"]["fields"][0], "choices");
}

#[test]
fn rav291_a_snapshot_without_a_tab_says_to_name_one() {
    let dir = private_runtime();
    let config_path = dir.path().join("config.toml");
    fs::write(&config_path, "[automation]\nenabled = true\n").expect("write config");
    let output = cli_in(&dir)
        .arg("--config")
        .arg(&config_path)
        .arg("snapshot")
        .output()
        .expect("run ravel");
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert_eq!(output.status.code(), Some(1), "{output:?}");
    assert!(stderr.contains("--tab <number>"), "{stderr}");
}

#[test]
fn pip_handoff_round_trip() {
    use std::io::BufRead;
    let dir = private_runtime();
    let path = dir.path().join("ravel/shell-handoff.sock");
    let listener = bind_mock_socket(&path).unwrap();
    let active = r#"{"ok":true,"action":"pip_enter","active":true,"tab_id":42,"title":"Video","is_playing":true,"has_video_candidate":true,"externally_docked":true,"no_focus":true,"window_class":"com.ravelbrowser.ravel","window_title":"Picture-in-Picture \u2014 Ravel"}"#;
    let failed = r#"{"ok":false,"action":"pip_toggle","error":"no_video_candidate","active":false,"tab_id":-1,"title":"","is_playing":false,"has_video_candidate":false,"externally_docked":false,"no_focus":false,"window_class":"com.ravelbrowser.ravel","window_title":"Picture-in-Picture \u2014 Ravel"}"#;
    let server = thread::spawn(move || {
        for (request, reply) in [
            (
                r#"{"action":"pip_enter","rect":{"x":-20,"y":0,"w":280,"h":158}}"#,
                active,
            ),
            (
                r#"{"action":"pip_exit"}"#,
                r#"{"ok":true,"action":"pip_exit","active":false,"has_video_candidate":true}"#,
            ),
            (r#"{"action":"pip_toggle"}"#, failed),
        ] {
            let mut stream = accept_mock(&listener);
            let mut line = String::new();
            BufReader::new(&stream).read_line(&mut line).unwrap();
            assert_eq!(line, format!("{request}\n"));
            writeln!(stream, "{reply}").unwrap();
        }
    });
    let enter = cli_in(&dir)
        .args(["pip", "enter", "--dock-rect", "-20,0,280,158", "--json"])
        .output()
        .unwrap();
    assert!(enter.status.success());
    assert_eq!(enter.stdout, format!("{active}\n").as_bytes());
    let exit = cli_in(&dir).args(["pip", "exit"]).output().unwrap();
    assert!(exit.status.success());
    assert!(String::from_utf8_lossy(&exit.stdout).contains("Picture-in-Picture is off"));
    let toggle = cli_in(&dir)
        .env("RAVEL_HANDOFF_SOCKET", dir.path().join("wrong"))
        .args(["pip", "toggle", "--json", "--socket"])
        .arg(&path)
        .output()
        .unwrap();
    assert_eq!(toggle.status.code(), Some(1));
    assert_eq!(toggle.stdout, format!("{failed}\n").as_bytes());
    server.join().unwrap();
    let missing = cli_in(&dir)
        .args(["pip", "status", "--json", "--socket"])
        .arg(&path)
        .output()
        .unwrap();
    assert_eq!(missing.status.code(), Some(1));
    assert_eq!(
        serde_json::from_slice::<serde_json::Value>(&missing.stdout).unwrap(),
        serde_json::json!({"ok":false,"error":"shell_not_running"})
    );
}

#[test]
fn pip_handoff_distinguishes_shutdown_reset_from_live_reset_and_crash() {
    use std::io::BufRead;

    // 1. Browser closes and unlinks its socket before reading a pending request -> shell_not_running.
    {
        let dir = private_runtime();
        let path = dir.path().join("ravel/shell-handoff.sock");
        let listener = bind_mock_socket(&path).unwrap();
        let server_path = path.clone();
        let server = thread::spawn(move || {
            let client = accept_mock(&listener);
            drop(listener);
            fs::remove_file(&server_path).unwrap();
            drop(client);
        });
        let out = cli_in(&dir)
            .args(["pip", "status", "--json", "--socket"])
            .arg(&path)
            .output()
            .unwrap();
        server.join().unwrap();
        assert_eq!(out.status.code(), Some(1));
        assert_eq!(
            serde_json::from_slice::<serde_json::Value>(&out.stdout).unwrap(),
            serde_json::json!({"ok":false,"error":"shell_not_running"})
        );
    }

    // 2. Live browser drops the connection while still listening -> real IPC I/O error, never hidden.
    {
        let dir = private_runtime();
        let path = dir.path().join("ravel/shell-handoff.sock");
        let listener = bind_mock_socket(&path).unwrap();
        let server = thread::spawn(move || {
            let client = accept_mock(&listener);
            drop(client);
            listener
        });
        let out = cli_in(&dir)
            .args(["pip", "status", "--json", "--socket"])
            .arg(&path)
            .output()
            .unwrap();
        let _listener = server.join().unwrap();
        assert_eq!(out.status.code(), Some(1));
        let value: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        assert_eq!(value["ok"], false);
        assert_eq!(value["status"], "error");
        assert_eq!(value["reason"], "error");
        assert!(
            value["message"]
                .as_str()
                .is_some_and(|m| m.starts_with("IPC I/O error:")),
            "unexpected message: {value}"
        );
    }

    // 3. Browser reads the request and crashes without replying -> invalid_shell_reply, not shell_not_running.
    {
        let dir = private_runtime();
        let path = dir.path().join("ravel/shell-handoff.sock");
        let listener = bind_mock_socket(&path).unwrap();
        let server = thread::spawn(move || {
            let client = accept_mock(&listener);
            let mut line = String::new();
            BufReader::new(&client).read_line(&mut line).unwrap();
            assert_eq!(line, "{\"action\":\"pip_status\"}\n");
            drop(client);
            drop(listener);
        });
        let out = cli_in(&dir)
            .args(["pip", "status", "--json", "--socket"])
            .arg(&path)
            .output()
            .unwrap();
        server.join().unwrap();
        assert_eq!(out.status.code(), Some(1));
        assert_eq!(
            serde_json::from_slice::<serde_json::Value>(&out.stdout).unwrap(),
            serde_json::json!({"ok":false,"error":"invalid_shell_reply"})
        );
    }
}

#[test]
fn pip_status_is_one_safe_terminal_line() {
    use std::io::BufRead;
    let dir = private_runtime();
    let path = dir.path().join("ravel/shell-handoff.sock");
    let listener = bind_mock_socket(&path).unwrap();
    let server = thread::spawn(move || {
        let mut client = accept_mock(&listener);
        let mut line = String::new();
        BufReader::new(&client).read_line(&mut line).unwrap();
        assert_eq!(line, "{\"action\":\"pip_status\"}\n");
        let payload = serde_json::json!({"ok":true, "active":true, "title":"\x1b[32mClip\u{202e}\u{2028}One"});
        writeln!(client, "{payload}").unwrap();
    });
    let out = cli_in(&dir)
        .args(["pip", "status", "--socket"])
        .arg(path)
        .output()
        .unwrap();
    server.join().unwrap();
    assert!(out.status.success());
    assert_eq!(
        String::from_utf8(out.stdout).unwrap().trim(),
        "Picture-in-Picture is on — Clip One"
    );
}

#[test]
fn report_draft_is_local_bounded_and_never_copies_raw_crashes() {
    let dir = private_runtime();
    let server = bind_mock_socket(&dir.path().join("ravel/shell-handoff.sock")).unwrap();
    server.set_nonblocking(true).unwrap();
    let log = dir.path().join("ravel/crash-log.json");
    let record = |private| {
        fs::write(&log, serde_json::json!({"version":1,"crashes":[{
            "site":"https://hidden.example/private", "workspace_id":"hidden-work", "sandboxed":private,
            "reason":"ExceededMemoryLimit", "engine_output":["ASSERTION FAILED: hidden-title", "m".repeat(9000)]
        }]}).to_string()).unwrap();
    };
    record(false);
    let run = |args: &[&str]| {
        let out = cli_in(&dir)
            .env("XDG_DATA_HOME", dir.path())
            .env("USER", "alice")
            .env("XDG_SESSION_DESKTOP", "hidden-login")
            .env("RAVEL_BUILD_REV", "hidden-build")
            .args(args)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
        let text = String::from_utf8(out.stdout).unwrap();
        for marker in [
            "alice",
            "seconduser",
            "hidden",
            "/home/",
            "123xyz",
            "456xyz",
            "abcxyz",
        ] {
            assert!(!text.contains(marker), "{marker}");
        }
        text
    };
    let text = run(&[
        "report-problem",
        "--summary",
        "Failed /home/alice/file alice /home/seconduser/log https://hidden.example",
        "--steps",
        "seconduser\n?code=123xyz\n#access_token=456xyz\nAuthorization: Bearer abcxyz",
    ]);
    assert!(
        text.contains("### What happened")
            && text.contains("### Steps to reproduce")
            && !text.contains("### Crash details")
    );
    let long = "🪲".repeat(6000);
    let args = [
        "bug-report",
        "--title",
        "A + B & C",
        "--summary",
        &long,
        "--steps",
        &long,
        "--include-latest-crash",
        "--json",
    ];
    let draft: serde_json::Value = serde_json::from_str(&run(&args)).unwrap();
    let url = draft["url"].as_str().unwrap();
    assert!(url.starts_with(
        "https://github.com/TheAirick/ravel/issues/new?title=A%20%2B%20B%20%26%20C&body="
    ));
    assert!(url.len() <= 6000 && url.is_ascii() && url.matches('&').count() == 1);
    let body = draft["body"].as_str().unwrap();
    assert!(
        body.contains("### Ravel & system details")
            && body.contains("Page ran out of memory")
            && body.contains("internal check")
            && body.contains("use Copy")
            && body.contains('…')
    );
    assert_eq!(draft["opened"], false);
    record(true);
    let private = run(&args);
    assert!(
        private.contains("Page crashed")
            && !private.contains("out of memory")
            && !private.contains("internal check")
    );
    fs::write(&log, "broken").unwrap();
    assert!(!run(&args).contains("Crash details"));
    assert_eq!(
        server.accept().unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock
    );
}

#[test]
fn report_open_hands_only_the_review_url_to_ravel() {
    let dir = private_runtime();
    let socket = dir.path().join("ravel/shell-handoff.sock");
    let server = bind_mock_socket(&socket).unwrap();
    let peer = thread::spawn(move || {
        let mut client = accept_mock(&server);
        let line = read_bounded_line(&mut BufReader::new(&client), MAX_FRAME_BYTES)
            .unwrap()
            .unwrap();
        let request: serde_json::Value = serde_json::from_str(&line).unwrap();
        client.write_all(b"{\"ok\":true}\n").unwrap();
        request
    });
    let output = cli_in(&dir)
        .arg("--socket")
        .arg(&socket)
        .args(["report-problem", "--json", "--open"])
        .output()
        .unwrap();
    assert!(output.status.success());
    let result: serde_json::Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(result["opened"], true);
    assert_eq!(
        peer.join().unwrap(),
        serde_json::json!({"action":"report_problem","url":result["url"]})
    );
}

fn private_runtime() -> tempfile::TempDir {
    let dir = tempfile::Builder::new()
        .permissions(fs::Permissions::from_mode(0o700))
        .tempdir()
        .unwrap();
    fs::DirBuilder::new()
        .mode(0o700)
        .create(dir.path().join("ravel"))
        .unwrap();
    dir
}

fn cli_in(dir: &tempfile::TempDir) -> ProcessCommand {
    let mut cli = ProcessCommand::new(ravel_bin());
    cli.env("XDG_RUNTIME_DIR", dir.path())
        .env_remove("RAVEL_AUTOMATION_SOCKET")
        .env_remove("RAVEL_PALETTE_SOCKET")
        .env_remove("RAVEL_HANDOFF_SOCKET");
    cli
}

fn accept_mock(listener: &UnixListener) -> UnixStream {
    accept_any(std::slice::from_ref(listener))
}

// A CLI that exits before connecting must fail the test instead of hanging the server join.
fn accept_any(listeners: &[UnixListener]) -> UnixStream {
    use std::time::{Duration, Instant};
    let deadline = Instant::now() + Duration::from_secs(10);
    for listener in listeners {
        listener.set_nonblocking(true).unwrap();
    }
    loop {
        for listener in listeners {
            match listener.accept() {
                Ok((stream, _)) => return stream,
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {}
                Err(e) => panic!("accept on {listener:?}: {e}"),
            }
        }
        assert!(
            Instant::now() < deadline,
            "no CLI connection to {listeners:?}"
        );
        thread::sleep(Duration::from_millis(2));
    }
}

fn bind_mock_socket(path: &std::path::Path) -> std::io::Result<UnixListener> {
    let listener = UnixListener::bind(path)?;
    fs::set_permissions(path, fs::Permissions::from_mode(0o600))?;
    Ok(listener)
}

#[test]
fn folder_help_explains_how_to_target_a_live_folder() {
    let dir = private_runtime();
    for (args, expected) in [
        (vec!["--help"], vec!["--folder"]),
        (
            vec!["folder", "list", "--help"],
            vec!["--space", "name or ID"],
        ),
        (
            vec!["folder", "create", "--help"],
            vec!["120 characters", "default: Automation"],
        ),
        (
            vec!["open", "--help"],
            vec!["--folder <FOLDER_ID>", "ravel folders", "background tab"],
        ),
    ] {
        let output = cli_in(&dir).args(args).output().unwrap();
        assert!(output.status.success());
        let help = String::from_utf8(output.stdout).unwrap();
        for hint in expected {
            assert!(help.contains(hint), "{help}");
        }
    }
}

#[test]
fn folder_cli_never_falls_back_to_a_loose_open() {
    let dir = private_runtime();
    let config = dir.path().join("config.toml");
    fs::write(&config, "[automation]\nenabled = true\n").unwrap();
    let listener = bind_mock_socket(&dir.path().join("ravel/automation.sock")).unwrap();
    let id = "1".repeat(32);
    let run = |args: &[&str]| {
        cli_in(&dir)
            .arg("--config")
            .arg(&config)
            .arg("--json")
            .args(args)
            .output()
            .unwrap()
    };
    for args in [
        vec!["folder", "create", "bad\nname"],
        vec!["folder", "create", &"x".repeat(121)],
        vec!["open", "file:///etc/hosts", "--folder", &id],
        vec!["open", "https://example.org", "--folder", "group-1"],
        vec!["open", "https://example.org", "--folder", &id, "--visible"],
        vec!["finish-task", "--tab", "3", "--folder", &id],
        vec!["finish-task", "--tab", "private"],
        vec!["folder", "grant", &id],
    ] {
        assert!(!run(&args).status.success());
    }
    let worker = thread::spawn(move || {
        for expected in [
            "create_folder",
            "list_folders",
            "list_folders",
            "finish_task",
            "open_folder_tab",
            "tabs",
        ] {
            let stream = accept_mock(&listener);
            let line = read_bounded_line(&mut BufReader::new(&stream), MAX_FRAME_BYTES)
                .unwrap()
                .unwrap();
            let req: serde_json::Value = serde_json::from_str(&line).unwrap();
            assert_eq!(req["parent_job"], true);
            assert_eq!(req["command"]["type"], expected);
            if expected == "finish_task" {
                assert_eq!(req["command"]["tab_id"], "42");
            }
            if expected == "create_folder" {
                assert_eq!(req["command"]["name"], "Head shavers");
                assert_eq!(req["command"]["space"], "automation");
            }
            let id = "1".repeat(32);
            if expected == "open_folder_tab" {
                assert_eq!(req["command"]["folder_id"], id);
            }
            let reply = ResponseEnvelope::ok(
                req["id"].as_u64().unwrap(),
                ResponsePayload::Agent(Box::new(ravel_ipc::AgentResponse {
                    ok: true,
                    status: "ok".into(),
                    folder_id: Some(id),
                    ..Default::default()
                })),
            );
            write_ndjson_frame(&mut BufWriter::new(stream), &reply, MAX_FRAME_BYTES).unwrap();
        }
    });
    for args in [
        vec!["folder", "create", "Head shavers", "--space", "automation"],
        vec!["folders"],
        vec!["folder", "list"],
        vec!["finish-task", "--tab", "42"],
        vec!["open", "https://example.org", "--folder", &id],
        vec!["tabs"],
    ] {
        let output = run(&args);
        assert!(output.status.success(), "{output:?}");
        let result: serde_json::Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(result["folder_id"], id);
    }
    worker.join().unwrap();
}
