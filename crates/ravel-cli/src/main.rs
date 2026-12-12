use clap::Parser;
use ravel_cli::{run, CliArgs};
use std::process::ExitCode;

fn main() -> ExitCode {
    let args = CliArgs::parse();
    match run(args) {
        Ok(output) => {
            println!("{output}");
            ExitCode::SUCCESS
        }
        Err(err) => {
            eprintln!("ravel error: {err}");
            ExitCode::FAILURE
        }
    }
}
