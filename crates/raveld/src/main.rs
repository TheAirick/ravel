use clap::{CommandFactory, FromArgMatches};
use raveld::{run, DaemonArgs};
use std::process::ExitCode;

fn main() -> ExitCode {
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
