use clap::{CommandFactory, FromArgMatches};
use ravel_cli::{asks_for_text_command_help, run, text_command_usage_error, CliArgs, CliError};
use std::process::ExitCode;

fn main() -> ExitCode {
    let version: &'static str = Box::leak(ravel_ipc::cli_version().into_boxed_str());
    let words: Vec<String> = std::env::args_os()
        .map(|word| word.to_string_lossy().into_owned())
        .collect();
    if let Some(name) = asks_for_text_command_help(&words) {
        let mut command = CliArgs::command();
        command.build();
        if let Some(sub) = command.find_subcommand_mut(name) {
            println!("{}", sub.render_long_help());
            return ExitCode::SUCCESS;
        }
    }
    let parsed = CliArgs::command()
        .version(version)
        .try_get_matches()
        .and_then(|matches| CliArgs::from_arg_matches(&matches));
    let args = match parsed {
        Ok(args) => args,
        Err(err) => {
            if let Some(message) =
                text_command_usage_error(&words, &err).filter(|_| err.use_stderr())
            {
                if words.iter().any(|word| word == "--json") {
                    print_json_error("usage", &message);
                }
                eprintln!("error: {message}");
                return ExitCode::from(2);
            }
            // `--help` and `--version` come through here too, and aren't failures.
            if err.use_stderr() && std::env::args_os().any(|arg| arg == "--json") {
                print_json_error("usage", &err.to_string());
            }
            err.exit()
        }
    };
    let json = args.json;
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
        Err(CliError::NotDone { report, json }) => {
            if json {
                println!("{report}");
            } else {
                eprintln!("ravel: {report}");
            }
            ExitCode::FAILURE
        }
        Err(err) => {
            if json {
                print_json_error("error", &err.to_string());
            }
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

/// With `--json` a program reads stdout, so a failure must be readable there too.
fn print_json_error(reason: &str, message: &str) {
    println!(
        "{}",
        serde_json::json!({
            "ok": false,
            "status": "error",
            "reason": reason,
            "message": message.trim(),
        })
    );
}
