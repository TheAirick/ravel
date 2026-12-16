use clap::Parser;
use ravel_cli::{run, CliArgs, CliError};
use std::process::ExitCode;

fn main() -> ExitCode {
    let args = CliArgs::parse();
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
