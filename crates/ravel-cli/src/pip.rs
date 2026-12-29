//! Picture-in-Picture uses the single-instance shell socket, independently of raveld.
use super::CliError;
use clap::{Args, Subcommand};
use ravel_ipc::{read_bounded_line, write_ndjson_frame, FrameError, MAX_FRAME_BYTES};
use serde::Serialize;
use serde_json::{json, Value};
use std::io::{BufReader, ErrorKind};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::time::Duration;

#[derive(Debug, Clone, Subcommand, PartialEq, Eq, Serialize)]
#[serde(tag = "action")]
pub enum PipCommand {
    /// Check whether Picture-in-Picture is open and a video is available.
    #[serde(rename = "pip_status")]
    Status,
    /// Open Picture-in-Picture or update its placement.
    #[serde(rename = "pip_enter")]
    Enter(DockOptions),
    /// Return the video to its tab.
    #[serde(rename = "pip_exit")]
    Exit,
    /// Close Picture-in-Picture if open, otherwise open it.
    #[serde(rename = "pip_toggle")]
    Toggle(DockOptions),
}

#[derive(Debug, Clone, Args, PartialEq, Eq, Serialize)]
pub struct DockOptions {
    /// Detach the window and let the desktop place it. Implies --no-focus.
    #[arg(long)]
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    external_dock: bool,
    /// Keep keyboard focus in the current application.
    #[arg(long)]
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    no_focus: bool,
    /// Request an external dock at this position and size. Implies --external-dock.
    #[arg(long, value_name = "X,Y,W,H", allow_hyphen_values = true, value_parser = parse_rect)]
    #[serde(rename = "rect", skip_serializing_if = "Option::is_none")]
    dock_rect: Option<Rect>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
struct Rect {
    x: i32,
    y: i32,
    w: i32,
    h: i32,
}

fn parse_rect(value: &str) -> Result<Rect, &'static str> {
    let mut parts = value.split(',').map(str::parse::<i32>);
    let [Some(Ok(x)), Some(Ok(y)), Some(Ok(w)), Some(Ok(h)), None] =
        std::array::from_fn(|_| parts.next())
    else {
        return Err("give four comma-separated integers X,Y,W,H");
    };
    if !(-32768..=32768).contains(&x) || !(-32768..=32768).contains(&y) {
        return Err("X and Y must each be between -32768 and 32768");
    }
    if !(280..=7680).contains(&w) || !(158..=4320).contains(&h) {
        return Err("width must be 280 to 7680 and height must be 158 to 4320");
    }
    Ok(Rect { x, y, w, h })
}

fn default_socket() -> Option<PathBuf> {
    if let Some(path) = std::env::var_os("RAVEL_HANDOFF_SOCKET").filter(|p| !p.is_empty()) {
        return Some(path.into());
    }
    let dir = PathBuf::from(std::env::var("XDG_RUNTIME_DIR").ok()?.trim());
    dir.is_absolute()
        .then(|| dir.join("ravel/shell-handoff.sock"))
}

pub(super) fn run(
    command: PipCommand,
    socket: Option<PathBuf>,
    json: bool,
) -> Result<String, CliError> {
    let missing = || CliError::NotDone {
        report: if json {
            json!({"ok": false, "error": "shell_not_running"}).to_string()
        } else {
            "Ravel is not running. Open the browser first (shell_not_running).".into()
        },
        json,
    };
    let path = socket.or_else(default_socket).ok_or_else(missing)?;
    let mut stream = UnixStream::connect(&path).map_err(|source| match source.kind() {
        ErrorKind::NotFound | ErrorKind::ConnectionRefused => missing(),
        _ => CliError::SocketConnect {
            socket_path: path,
            source,
        },
    })?;
    let timeout = Some(Duration::from_secs(3));
    stream.set_write_timeout(timeout).map_err(FrameError::Io)?;
    stream.set_read_timeout(timeout).map_err(FrameError::Io)?;
    write_ndjson_frame(&mut stream, &command, MAX_FRAME_BYTES)?;
    let invalid_reply = || CliError::NotDone {
        report: if json {
            json!({"ok": false, "error": "invalid_shell_reply"}).to_string()
        } else {
            "Ravel did not send a valid Picture-in-Picture reply.".into()
        },
        json,
    };
    let line = read_bounded_line(&mut BufReader::new(stream), MAX_FRAME_BYTES)?
        .ok_or_else(invalid_reply)?;
    let reply: Value = serde_json::from_str(&line).map_err(|_| invalid_reply())?;
    if !reply["ok"].as_bool().ok_or_else(invalid_reply)? {
        let report = if json {
            line
        } else {
            match reply["error"].as_str() {
                Some("no_video_candidate") => {
                    "No video is available for Picture-in-Picture.".into()
                }
                Some(reason) => reason.into(),
                None => "Ravel declined the Picture-in-Picture request.".into(),
            }
        };
        return Err(CliError::NotDone { report, json });
    }
    let active = reply["active"].as_bool().ok_or_else(invalid_reply)?;
    if json {
        return Ok(line);
    }
    if !active {
        return Ok(if reply["has_video_candidate"] == true {
            "Picture-in-Picture is off. A video is available."
        } else {
            "Picture-in-Picture is off. No video is available."
        }
        .into());
    }
    let mut text = String::from("Picture-in-Picture is on");
    if reply["externally_docked"] == true {
        text.push_str(" and externally docked");
    }
    if let Some(title) = reply["title"].as_str().filter(|s| !s.is_empty()) {
        text.push_str(" — ");
        text.extend(title.chars().filter(|ch| !ch.is_control()));
    }
    Ok(text)
}

#[cfg(test)]
mod tests {
    use crate::{CliArgs, CliCommand};
    use clap::Parser;
    use serde_json::json;

    #[test]
    fn parses_pip_actions_and_signed_rectangles() {
        for action in ["status", "exit", "toggle", "enter"] {
            let args = CliArgs::try_parse_from([
                "ravel",
                "pip",
                action,
                "--json",
                "--socket",
                "/tmp/test.sock",
            ])
            .unwrap();
            assert!(args.json);
            assert_eq!(args.socket.unwrap().to_str(), Some("/tmp/test.sock"));
            let CliCommand::Pip { command } = args.command else {
                panic!()
            };
            assert_eq!(
                serde_json::to_value(command).unwrap(),
                json!({"action": format!("pip_{action}")})
            );
        }
        for action in ["toggle", "enter"] {
            let args = CliArgs::try_parse_from([
                "ravel",
                "pip",
                action,
                "--no-focus",
                "--external-dock",
                "--dock-rect",
                "-32768,32768,7680,4320",
            ])
            .unwrap();
            let CliCommand::Pip { command } = args.command else {
                panic!()
            };
            assert_eq!(
                serde_json::to_value(command).unwrap(),
                json!({
                    "action":format!("pip_{action}"), "external_dock":true, "no_focus":true,
                    "rect":{"x":-32768,"y":32768,"w":7680,"h":4320}
                })
            );
        }
    }

    #[test]
    fn rejects_invalid_rectangles_and_misplaced_flags() {
        for rect in [
            "1,2,3",
            "0,0,280,158,1",
            "0,0,279,158",
            "0,0,280,157",
            "0,0,7681,158",
            "0,0,280,4321",
            "-32769,0,280,158",
            "0,32769,280,158",
            "1.5,0,280,158",
            "0,NaN,280,158",
            "0,0,280,",
            "0, 0,280,158",
            "0,0,4294967296,158",
        ] {
            assert!(
                CliArgs::try_parse_from(["ravel", "pip", "enter", "--dock-rect", rect]).is_err(),
                "{rect}"
            );
        }
        for action in ["status", "exit"] {
            assert!(CliArgs::try_parse_from(["ravel", "pip", action, "--external-dock"]).is_err());
            assert!(CliArgs::try_parse_from(["ravel", "pip", action, "--no-focus"]).is_err());
        }
    }
}
