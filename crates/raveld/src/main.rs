use clap::{CommandFactory, FromArgMatches};
use raveld::{run, DaemonArgs};
use std::process::ExitCode;

fn main() -> ExitCode {
    let limit = libc::rlimit {
        rlim_cur: 0,
        rlim_max: 0,
    };
    // SAFETY: the limit is initialized and PR_SET_DUMPABLE takes an integer.
    if unsafe {
        libc::setrlimit(libc::RLIMIT_CORE, &limit) != 0
            || libc::prctl(libc::PR_SET_DUMPABLE, 0, 0, 0, 0) != 0
    } {
        eprintln!("Could not disable daemon core dumps");
        return ExitCode::FAILURE;
    }
    if std::env::var_os("RAVEL_DOCUMENT_PIPE").is_some() {
        return if raveld::lightweight::parser_child() {
            ExitCode::SUCCESS
        } else {
            ExitCode::FAILURE
        };
    }
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--signed-out-worker")) {
        return if raveld::lightweight::run_worker() {
            ExitCode::SUCCESS
        } else {
            ExitCode::FAILURE
        };
    }
    let version: &'static str = Box::leak(ravel_ipc::cli_version().into_boxed_str());
    let matches = DaemonArgs::command().version(version).get_matches();
    let args = DaemonArgs::from_arg_matches(&matches).unwrap_or_else(|e| e.exit());
    match run(args) {
        Ok(output) => {
            if !output.is_empty() {
                println!("{output}");
            }
            ExitCode::SUCCESS
        }
        Err(err) => {
            eprintln!("raveld error: {err}");
            ExitCode::FAILURE
        }
    }
}
