//! Internal data boundary. No negotiated socket command in Slice 1.
use crate::UntrustedContent;
use serde::{Deserialize, Serialize};

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct NumberedLink {
    pub index: u16,
    pub label: String,
    pub site: String,
}

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct Page {
    pub mode: crate::config::AgentMode,
    pub title: String,
    pub language: String,
    pub description: String,
    pub markdown: String,
    pub links: Vec<NumberedLink>,
    pub truncated: bool,
    pub links_truncated: bool,
    pub untrusted_content: UntrustedContent,
}

/// Never include network, parser or redirect diagnostics in a client error.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum Refusal {
    LightweightUnavailable,
    Denied,
    LoginRequired,
    Captcha,
    CaptchaCheckFailed,
    VisibilityUnknown,
    PageEmpty,
    InteractiveRequired,
    RateLimited,
    BudgetExceeded,
    Cancelled,
    NetworkError,
    DnsFailed,
    Unavailable,
}
