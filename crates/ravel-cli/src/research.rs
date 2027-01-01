use crate::CliError;
use clap::{ArgMatches, Args, FromArgMatches};
use ravel_ipc::{
    config::AgentMode,
    research::{Item, Research},
    Command,
};

pub fn mode(s: &str) -> Result<AgentMode, String> {
    serde_json::from_value(serde_json::json!(s))
        .map_err(|_| "Choose smart, lightweight, interactive or visual.".to_string())
}
pub fn command(r: Research) -> Result<Command, CliError> {
    if !r.valid() {
        return Err(CliError::InvalidArgument(
            "Invalid agent mode request. Check the target, login choice and limits.".into(),
        ));
    }
    Ok(Command::AgentModeV1(r))
}

#[derive(Args)]
struct Flags {
    #[arg(long)]
    space: String,
    #[arg(long)]
    tab: Vec<String>,
    #[arg(long)]
    url: Vec<String>,
    #[arg(long, value_name = "READ_ID:INDEX")]
    link: Vec<String>,
    #[arg(long, requires = "url", conflicts_with = "signed_out")]
    auth: bool,
    #[arg(long, requires = "url")]
    signed_out: bool,
    #[arg(long)]
    max_chars: Option<usize>,
    #[arg(long,value_parser=mode)]
    mode: Option<AgentMode>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Batch(pub Research);
impl Args for Batch {
    fn augment_args(c: clap::Command) -> clap::Command {
        Flags::augment_args(c)
    }
    fn augment_args_for_update(c: clap::Command) -> clap::Command {
        Flags::augment_args_for_update(c)
    }
}
impl FromArgMatches for Batch {
    fn from_arg_matches(m: &ArgMatches) -> Result<Self, clap::Error> {
        let f = Flags::from_arg_matches(m)?;
        let mut ordered = Vec::new();
        for (flag, values) in [("tab", f.tab), ("url", f.url), ("link", f.link)] {
            for (pos, value) in m.indices_of(flag).into_iter().flatten().zip(values) {
                let mut item = Item {
                    max_chars: f.max_chars,
                    mode: f.mode,
                    ..Default::default()
                };
                match flag {
                    "url" => {
                        item.url = Some(value);
                        item.auth = (f.auth || f.signed_out).then_some(f.auth);
                    }
                    "tab" => item.tab_id = Some(value),
                    _ => {
                        if let Some((id, n)) = value.split_once(':') {
                            item.read_id = Some(id.into());
                            item.index = n.parse().ok();
                        }
                    }
                }
                ordered.push((pos, item));
            }
        }
        ordered.sort_by_key(|(i, _)| *i);
        Ok(Self(Research::ReadBatch {
            space: f.space,
            items: ordered.into_iter().map(|(_, v)| v).collect(),
        }))
    }
    fn update_from_arg_matches(&mut self, m: &ArgMatches) -> Result<(), clap::Error> {
        *self = Self::from_arg_matches(m)?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use clap::Parser;
    fn parse(line: &str) -> Result<Command, CliError> {
        let args = crate::CliArgs::try_parse_from(line.split_whitespace()).unwrap();
        Ok(crate::build_request_envelope(&args.command)?.command)
    }
    #[test]
    fn ordered_batch_and_follow_alias() {
        let id = "a".repeat(32);
        let Command::AgentModeV1(Research::ReadBatch{items,..})=parse(&format!("ravel read-batch --space automation --url https://a.com --link {id}:2 --url https://b.com --signed-out")).unwrap() else {panic!()};
        assert_eq!(items[1].index, Some(2));
        assert_eq!(items[2].auth, Some(false));
        assert!(parse("ravel read-batch --space automation --url https://a.com").is_err());
        let args = format!("--tab 42 --read-id {id} --index 2");
        assert_eq!(
            parse(&format!("ravel follow {args}")).unwrap(),
            parse(&format!("ravel navigate {args}")).unwrap()
        );
        assert!(parse("ravel present --tab 2 --tab 2").is_err());
        assert!(parse("ravel read --tab 3 --indexed --mode interactive").is_ok());
    }
}
