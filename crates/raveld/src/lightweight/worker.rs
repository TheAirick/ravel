//! One signed-out item per process. A private two-way pipe lets the owner
//! revoke a pending operation before each send. No browser profile or jar.
use super::*;
use serde_json::json;
use std::io::{self, BufRead, Write};

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Request {
    url: String,
    limit: usize,
    mode: AgentMode,
}

fn send(value: &serde_json::Value) -> bool {
    let mut out = io::stdout().lock();
    serde_json::to_writer(&mut out, value).is_ok()
        && out.write_all(b"\n").is_ok()
        && out.flush().is_ok()
}
fn ask(value: serde_json::Value) -> bool {
    let mut answer = String::new();
    send(&value) && io::stdin().read_line(&mut answer).is_ok() && answer == "yes\n"
}
fn run() -> Result<(Url, Document)> {
    let line = io::stdin()
        .lock()
        .lines()
        .next()
        .ok_or(DENY)?
        .map_err(|_| DENY)?;
    let request: Request = serde_json::from_str(&line).map_err(|_| DENY)?;
    if request.mode == AgentMode::Visual {
        return Err(UNAVAILABLE);
    }
    let runtime = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
        .map_err(|_| UNAVAILABLE)?;
    let (_stop, cancelled) = watch::channel(false);
    // The long-lived binding belongs to the shell. This process has no cache.
    let binding = Binding {
        profile: 0,
        space: 0,
        source: 0,
        grant: 0,
        document: 0,
        job: 0,
        policy: 0,
        limit: request.limit,
    };
    let permits = |url: &Url| ask(json!({"check":url.as_str()}));
    runtime.block_on(Engine::new()?.document(
        Read {
            binding,
            url: &request.url,
            authenticated: false,
            permits: &permits,
            cancelled,
        },
        request.mode,
        &|| ask(json!({"escalate":true})),
    ))
}

pub fn run_worker() -> bool {
    match run() {
        Ok((url, doc)) => {
            send(&json!({"ok":true,"final":url.as_str(),"page":doc.page,"targets":doc.targets}))
        }
        Err(reason) => send(&json!({"ok":false,"reason":reason})),
    }
}
