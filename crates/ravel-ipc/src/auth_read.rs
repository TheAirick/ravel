//! Shared limits for page reads and local checks before forwarding signed-in reads.

use crate::{
    host_matches_automation_allowlist, AuthReadResponse, AutomationTrust, EffectiveSpaceAutomation,
    RavelConfig, ResponseEnvelope, ResponsePayload, ResponseResult,
};

/// Truncate at a Unicode scalar boundary and report whether any characters were removed.
pub fn truncate_chars(text: &mut String, max_chars: usize) -> bool {
    let Some((end, _)) = text.char_indices().nth(max_chars) else {
        return false;
    };
    text.truncate(end);
    true
}

/// Limit each representation independently. Preserve the shell's truncation flag
/// (including an absent field) when nothing else was cut.
pub fn apply_max_chars_to_auth_read(resp: &mut ResponseEnvelope, max_chars: Option<usize>) {
    if let (
        Some(limit),
        ResponseResult::Ok {
            payload: ResponsePayload::AuthRead(auth),
        },
    ) = (max_chars, &mut resp.result)
    {
        let mut cut = false;
        for text in [&mut auth.markdown, &mut auth.text].into_iter().flatten() {
            cut |= truncate_chars(text, limit);
        }
        if cut {
            auth.truncated = Some(true);
        }
    }
}

/// Hint appended to allowlist denials when the Space does not have public web turned on.
pub const PUBLIC_WEB_HINT: &str = "to let agents read public sites signed-out, turn on Settings > Automation > \"Let agents browse public websites\" for this Space (web = \"public\")";

pub fn plain_space_off_msg(space_name: &str) -> String {
    format!(
        "Access is turned off for {space_name}. To let agents use it, change {space_name} > Access from Off to Read-only or Full in Settings > Automation."
    )
}

pub fn allows_logins(policy: &EffectiveSpaceAutomation) -> bool {
    policy.logins.is_separate() || policy.configured_allow_agent_auth
}

/// Only the wording of existing denial responses differs between these callers.
#[derive(Clone, Copy)]
pub enum ReadPolicyMessages {
    Cli,
    Daemon,
}

/// Check explicit Space rules only. The live shell still authorizes the read.
#[must_use]
pub fn enforce_space_read_policy(
    config: &RavelConfig,
    space_name: &str,
    normalized_url: &str,
    host: &str,
    messages: ReadPolicyMessages,
) -> Option<AuthReadResponse> {
    let policy = config.effective_space_automation(space_name);
    if !policy.has_explicit_policy {
        return None;
    }
    let (reason, message) = if policy.trust == AutomationTrust::Off {
        ("auth_not_allowed", plain_space_off_msg(space_name))
    } else if !allows_logins(&policy) {
        let message = match messages {
            ReadPolicyMessages::Cli => format!("Signed-in reads are off for {space_name}. Set {space_name} > Logins to Share saved logins in Settings > Automation (or turn on \"Let agents browse public websites\" to read public sites signed-out)."),
            ReadPolicyMessages::Daemon => format!("Signed-in reads are off for {space_name}. Set {space_name} > Logins to Share saved logins in Settings > Automation, or turn on \"Let agents browse public websites\" to read public sites signed-out."),
        };
        ("auth_not_allowed", message)
    } else if !host_matches_automation_allowlist(host, &policy.allowed_domains) {
        let hint = match (messages, policy.public_web) {
            (ReadPolicyMessages::Cli, true) => "signed-in reads only work on Allowed websites in Settings > Automation; omit auth (or pass auth=false) to read this public site signed-out",
            (ReadPolicyMessages::Cli, false) => PUBLIC_WEB_HINT,
            (ReadPolicyMessages::Daemon, true) => "signed-in reads only work on Allowed websites in Settings > Automation — omit auth (or pass auth=false) to read public sites signed-out",
            (ReadPolicyMessages::Daemon, false) => "add it to Allowed websites in Settings > Automation for signed-in reads, or turn on \"Let agents browse public websites\" to read public sites signed-out",
        };
        (
            "domain_not_allowed",
            format!("host '{host}' is not in Space '{space_name}' allowed_domains; {hint}"),
        )
    } else {
        return None;
    };
    Some(AuthReadResponse::denied(
        reason,
        message,
        Some(space_name.to_owned()),
        Some(normalized_url.to_owned()),
    ))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ErrorCode;

    fn read(markdown: &str, text: &str, truncated: Option<bool>) -> ResponseEnvelope {
        ResponseEnvelope::ok(
            7,
            ResponsePayload::AuthRead(Box::new(AuthReadResponse {
                markdown: Some(markdown.into()),
                text: Some(text.into()),
                truncated,
                ..Default::default()
            })),
        )
    }

    #[test]
    fn limits_both_fields_by_character_even_when_the_first_was_cut() {
        let mut resp = read("é🦀x", "文字列", Some(false));
        apply_max_chars_to_auth_read(&mut resp, Some(2));
        assert_eq!(resp, read("é🦀", "文字", Some(true)));
        apply_max_chars_to_auth_read(&mut resp, Some(0));
        assert_eq!(resp, read("", "", Some(true)));
    }

    #[test]
    fn no_cut_preserves_the_original_flag_and_non_auth_responses() {
        for flag in [None, Some(false), Some(true)] {
            let original = read("é", "", flag);
            let mut resp = original.clone();
            apply_max_chars_to_auth_read(&mut resp, None);
            assert_eq!(resp, original);
            apply_max_chars_to_auth_read(&mut resp, Some(1));
            assert_eq!(resp, original);
        }
        for original in [
            ResponseEnvelope::error(7, ErrorCode::InvalidRequest, "bad request"),
            ResponseEnvelope::ok(
                7,
                ResponsePayload::Read {
                    tab_id: None,
                    url: "https://example.com/".into(),
                    title: "Page".into(),
                    markdown: "anonymous".into(),
                    truncated: false,
                },
            ),
        ] {
            let mut resp = original.clone();
            apply_max_chars_to_auth_read(&mut resp, Some(0));
            assert_eq!(resp, original);
        }
    }

    #[test]
    fn both_callers_check_access_then_logins_then_domains_only_for_explicit_spaces() {
        let cfg = RavelConfig::from_toml_str(
            r#"
            [automation]
            enabled = true
            [automation.spaces.off]
            trust = "off"
            [automation.spaces.private]
            trust = "read-only"
            [automation.spaces.empty]
            trust = "read-only"
            allow_agent_auth = true
            [automation.spaces.work]
            trust = "read-only"
            logins = "sandboxed"
            allowed_domains = ["example.com"]
            web = "public"
            [automation.spaces.shared]
            trust = "read-only"
            allow_agent_auth = true
            allowed_domains = ["example.com"]
        "#,
        )
        .unwrap();
        for messages in [ReadPolicyMessages::Cli, ReadPolicyMessages::Daemon] {
            let check = |space, host| {
                enforce_space_read_policy(&cfg, space, &format!("https://{host}/"), host, messages)
            };
            assert!(check("unconfigured", "other.com").is_none());
            assert!(check("work", "sub.example.com").is_none());
            assert!(check("shared", "example.com").is_none());
            for (space, reason, hint) in [
                ("off", "auth_not_allowed", "Access is turned off"),
                ("private", "auth_not_allowed", "Signed-in reads are off"),
                ("empty", "domain_not_allowed", "allowed_domains"),
                ("work", "domain_not_allowed", "omit auth"),
            ] {
                let denied = check(space, "notexample.com").unwrap();
                assert_eq!(denied.status, "denied");
                assert_eq!(denied.reason.as_deref(), Some(reason));
                assert!(denied.message.unwrap().contains(hint));
                assert_eq!(denied.space.as_deref(), Some(space));
                assert_eq!(denied.url.as_deref(), Some("https://notexample.com/"));
            }
        }
    }
}
