use clap::{CommandFactory, FromArgMatches};
use ravel_cli::{run, CliArgs, CliError};
use std::process::ExitCode;

fn main() -> ExitCode {
    let version: &'static str = Box::leak(ravel_ipc::cli_version().into_boxed_str());
    let matches = CliArgs::command().version(version).get_matches();
    let args = CliArgs::from_arg_matches(&matches).unwrap_or_else(|e| e.exit());
    match run(args) {
        Ok(output) => {
            if !output.is_empty() {
                println!("{output}");
            }
            ExitCode::SUCCESS
        }
        Err(CliError::RulesUnreadable { report }) => {
            println!("{report}");
            ExitCode::FAILURE
        }
        Err(err) => {
            eprintln!("ravel error: {err}");
            // Launcher recipes (integrations/launchers) turn these into friendly messages.
            match err {
                CliError::PaletteNotRunning { .. } => ExitCode::from(3),
                CliError::PaletteDisabled { .. } => ExitCode::from(4),
                CliError::PaletteNoAnswer { .. } => ExitCode::from(5),
                _ => ExitCode::FAILURE,
            }
        }
    }
}
