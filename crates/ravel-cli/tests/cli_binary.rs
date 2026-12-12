use std::fs;
use std::process::Command;

fn ravel_bin() -> &'static str {
    env!("CARGO_BIN_EXE_ravel")
}

#[test]
fn cli_status_reports_kill_switch_by_default() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    let socket_path = dir.path().join("ravel").join("socket");

    let output = Command::new(ravel_bin())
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

    let output = Command::new(ravel_bin())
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
fn cli_rejects_unknown_config_field_fast() {
    let dir = tempfile::tempdir().expect("tempdir");
    let config_path = dir.path().join("config.toml");
    fs::write(&config_path, "[automation]\nenable = true\n").expect("write typo config");

    let output = Command::new(ravel_bin())
        .arg("--config")
        .arg(&config_path)
        .arg("status")
        .output()
        .expect("run ravel status");

    assert!(!output.status.success());
    let stderr = String::from_utf8_lossy(&output.stderr);
    assert!(stderr.contains("unknown field"));
}
