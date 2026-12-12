use clap::Parser;
use raveld::{run, DaemonArgs};
use std::process::ExitCode;

fn main() -> ExitCode {
    let args = DaemonArgs::parse();
    match run(args) {
        Ok(output) => {
            println!("{output}");
            ExitCode::SUCCESS
        }
        Err(err) => {
            eprintln!("raveld error: {err}");
            ExitCode::FAILURE
        }
    }
}
