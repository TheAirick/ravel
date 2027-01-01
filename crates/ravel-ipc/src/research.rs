//! The versioned verb is deliberate. Old peers must never ignore a mode
//! or an index and execute a different operation.
use crate::config::AgentMode;
use serde::{Deserialize, Serialize};
use std::collections::HashSet;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "operation", rename_all = "snake_case", deny_unknown_fields)]
pub enum Research {
    Capabilities,
    Open {
        folder_id: String,
        url: String,
        mode: AgentMode,
        #[serde(
            default,
            skip_serializing_if = "Option::is_none",
            deserialize_with = "present"
        )]
        space: Option<String>,
    },
    Read {
        #[serde(
            default,
            skip_serializing_if = "Option::is_none",
            deserialize_with = "present"
        )]
        space: Option<String>,
        item: Item,
    },
    ReadBatch {
        space: String,
        items: Vec<Item>,
    },
    Follow {
        tab_id: String,
        read_id: String,
        index: u16,
        #[serde(
            default,
            skip_serializing_if = "Option::is_none",
            deserialize_with = "present"
        )]
        space: Option<String>,
    },
    Present {
        tab_ids: Vec<String>,
    },
}

#[derive(Debug, Default, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Item {
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub tab_id: Option<String>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub url: Option<String>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub auth: Option<bool>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub read_id: Option<String>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub index: Option<u16>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub since: Option<String>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub max_chars: Option<usize>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub mode: Option<AgentMode>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub timeout_ms: Option<u32>,
    #[serde(
        default,
        skip_serializing_if = "Option::is_none",
        deserialize_with = "present"
    )]
    pub indexed: Option<bool>,
}

// In particular null is never a way of omitting auth or an index.
fn present<'de, T: Deserialize<'de>, D: serde::Deserializer<'de>>(
    d: D,
) -> Result<Option<T>, D::Error> {
    T::deserialize(d).map(Some)
}

fn tab(s: &str) -> bool {
    s.parse::<i32>().is_ok_and(|n| n > 0 && n.to_string() == s)
}
fn token(s: &str) -> bool {
    s.len() == 32
        && s.bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}
fn link(s: &str, n: u16) -> bool {
    token(s) && (1..=256).contains(&n)
}
fn web(url: &str) -> bool {
    url.len() <= 8192
        && (crate::validate_auth_http_url(url).is_ok() || crate::check_public_web_url(url).is_ok())
}
impl Item {
    fn key(&self, batch: bool) -> Option<(u8, String)> {
        if self.since.as_deref().is_some_and(|s| !token(s))
            || self.indexed == Some(false)
            || self
                .max_chars
                .is_some_and(|n| !(1..=if batch { 64000 } else { 524288 }).contains(&n))
            || self.timeout_ms.is_some_and(|n| !(1..=15000).contains(&n))
        {
            return None;
        }
        match (
            &self.tab_id,
            &self.url,
            self.auth,
            &self.read_id,
            self.index,
        ) {
            (Some(id), None, None, None, None) if tab(id) => Some((0, id.clone())),
            (None, Some(url), Some(auth), None, None)
                if web(url)
                    && (auth
                        || (url.starts_with("https://")
                            && crate::check_public_web_url(url).is_ok())) =>
            {
                Some((if auth { 1 } else { 2 }, url.clone()))
            }
            (None, None, None, Some(id), Some(n)) if batch && link(id, n) => {
                Some((3, format!("{id}:{n}")))
            }
            _ => None,
        }
    }
}

impl Research {
    pub fn valid(&self) -> bool {
        let space_ok = |s: &str| !s.trim().is_empty() && s.trim() == s && s.len() <= 256;
        match self {
            Self::Capabilities => true,
            Self::Open {
                folder_id,
                url,
                space,
                ..
            } => token(folder_id) && web(url) && space.as_deref().is_none_or(space_ok),
            Self::Follow {
                tab_id,
                read_id,
                index,
                space,
            } => tab(tab_id) && link(read_id, *index) && space.as_deref().is_none_or(space_ok),
            Self::Read { space, item } => {
                space.as_deref().is_none_or(space_ok)
                    && (item.url.is_none() || space.is_some())
                    && item.key(false).is_some()
            }
            Self::Present { tab_ids } => {
                (1..=3).contains(&tab_ids.len())
                    && tab_ids.iter().all(|s| tab(s))
                    && tab_ids.iter().collect::<HashSet<_>>().len() == tab_ids.len()
            }
            Self::ReadBatch { space, items } => {
                let mut keys = HashSet::new();
                let mut scope = None;
                space_ok(space)
                    && (1..=4).contains(&items.len())
                    && items.iter().all(|i| {
                        let Some((kind, key)) = i.key(true) else {
                            return false;
                        };
                        (kind == 3 || *scope.get_or_insert(kind) == kind)
                            && keys.insert((kind, key))
                    })
            }
        }
    }
}

// Legacy requests retain the original typed parser. Direct clients may
// use the flat verbs. Forward only the versioned form to the next hop.
pub(crate) fn wire_command<'de, D: serde::Deserializer<'de>>(
    d: D,
) -> Result<crate::Command, D::Error> {
    #[derive(Deserialize)]
    #[serde(untagged)]
    enum Wire {
        Typed(crate::Command),
        Flat(serde_json::Value),
    }
    use serde::de::Error;
    let mut value = match Wire::deserialize(d)? {
        Wire::Typed(c) => return Ok(c),
        Wire::Flat(v) => v,
    };
    let bad = || D::Error::custom("Invalid automation request");
    let obj = value.as_object_mut().ok_or_else(bad)?;
    if obj.contains_key("operation") || obj.values().any(serde_json::Value::is_null) {
        return Err(bad());
    }
    let kind = obj.remove("type").ok_or_else(bad)?;
    let op = match kind.as_str() {
        Some("read")
            if ["indexed", "since", "mode"]
                .iter()
                .any(|k| obj.contains_key(*k)) =>
        {
            let space = obj.remove("space");
            let item = std::mem::take(obj);
            obj.insert("item".into(), serde_json::Value::Object(item));
            if let Some(s) = space {
                obj.insert("space".into(), s);
            }
            "read"
        }
        Some("open_folder_tab") if obj.contains_key("mode") => "open",
        Some("navigate" | "follow") => "follow",
        Some("read_batch") => "read_batch",
        Some("present") => "present",
        _ => return Err(bad()),
    };
    obj.insert("operation".into(), op.into());
    let r: Research = serde_json::from_value(value).map_err(|_| bad())?;
    if !r.valid() {
        return Err(bad());
    }
    Ok(crate::Command::AgentModeV1(r))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn direct_and_versioned_wire_forms_agree() {
        for command in [
            json!({"type":"read","tab_id":"2","indexed":true}),
            json!({"type":"navigate","tab_id":"3","read_id":"b".repeat(32),"index":1}),
            json!({"type":"present","tab_ids":["5"]}),
            json!({"type":"read_batch","space":"automation","items":[{"url":"https://example.com","auth":false}]}),
        ] {
            let req: crate::RequestEnvelope = serde_json::from_value(
                json!({"id":3,"version":1,"parent_job":true,"command":command}),
            )
            .unwrap();
            let wire = serde_json::to_value(&req).unwrap();
            assert_eq!(wire["command"]["type"], "agent_mode_v1");
            assert_eq!(req, serde_json::from_value(wire).unwrap());
        }
    }
    #[test]
    fn shapes_and_scopes() {
        let good = json!({"tab_id":"9"});
        for items in [
            json!([]),
            json!([good, good]),
            json!([good,{"url":"https://example.org","auth":false}]),
            json!([{"items":[good]}]),
            json!([{"tab_id":"1","auth":null}]),
            json!([{"url":"https://example.org"}]),
            json!([{"read_id":"a".repeat(32),"index":1.1}]),
            json!([{"tab_id":"9","max_chars":64001}]),
        ] {
            assert!(!serde_json::from_value::<Research>(
                json!({"operation":"read_batch","items":items,"space":"automation"})
            )
            .is_ok_and(|r| r.valid()));
        }
        assert!(serde_json::from_value::<Research>(
            json!({"operation":"read_batch","space":"automation","items":[good]})
        )
        .unwrap()
        .valid());
        for ids in [
            vec![],
            vec!["1", "1"],
            vec!["01"],
            vec!["https://example.org"],
            vec!["1", "2", "3", "4"],
        ] {
            assert!(!Research::Present {
                tab_ids: ids.into_iter().map(String::from).collect()
            }
            .valid());
        }
    }
}
