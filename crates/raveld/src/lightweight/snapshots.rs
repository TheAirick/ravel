use super::{Document, Page, Refusal, Result, Url};
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::collections::VecDeque;

const MIB: usize = 1 << 20;

/// Issued by the trusted broker, never deserialized from a peer. Public
/// snapshots have one immutable login context (signed out).
#[derive(Clone, PartialEq, Eq)]
pub struct Binding {
    pub profile: u128,
    pub job: u128,
    pub space: u128,
    pub source: u128,
    pub grant: u64,
    pub policy: u64,
    pub document: u64,
    pub limit: usize,
}

#[derive(Clone, Serialize)]
pub struct Receipt {
    pub read_id: String,
    pub cursor: String,
    pub page: Page,
}

struct Entry {
    binding: Binding,
    created: u64,
    size: usize,
    digest: [u8; 32],
    receipt: Receipt,
    targets: Vec<String>,
    current: bool,
}

#[derive(Default)]
pub struct Snapshots(VecDeque<Entry>);

fn token() -> Result<String> {
    let mut bytes = [0; 16];
    getrandom::fill(&mut bytes).map_err(|_| Refusal::Unavailable)?;
    Ok(format!("{:032x}", u128::from_ne_bytes(bytes)))
}

fn now() -> u64 {
    // CLOCK_BOOTTIME includes suspend. Failure must not extend a lease.
    let mut ts = libc::timespec {
        tv_sec: 0,
        tv_nsec: 0,
    };
    // SAFETY: ts is valid writable storage.
    if unsafe { libc::clock_gettime(libc::CLOCK_BOOTTIME, &mut ts) } != 0 {
        return u64::MAX;
    }
    ts.tv_sec as u64
}

impl Snapshots {
    #[cfg(test)]
    pub(super) fn usage(&self, job: u128) -> (usize, usize, usize) {
        let entries = self.0.iter().filter(|e| e.binding.job == job);
        (
            entries.clone().count(),
            entries.map(|e| e.size).sum(),
            self.0.iter().map(|e| e.size).sum(),
        )
    }

    pub fn revoke(&mut self, job: u128) {
        self.0.retain(|e| e.binding.job != job);
    }

    fn expire(&mut self) {
        let time = now();
        self.0
            .retain(|e| time != u64::MAX && time.saturating_sub(e.created) < 300);
    }

    /// Returns only the private target to the navigation broker. Admission
    /// including DNS must run again before a follow.
    pub fn target(&mut self, binding: &Binding, read_id: &str, index: usize) -> Option<Url> {
        self.expire();
        let i = self
            .0
            .iter()
            .position(|e| e.current && e.binding == *binding && e.receipt.read_id == read_id)?;
        let url = Url::parse(self.0[i].targets.get(index.checked_sub(1)?)?).ok()?;
        let entry = self.0.remove(i)?;
        self.0.push_back(entry);
        Some(url)
    }

    pub(super) fn insert(&mut self, binding: Binding, url: Url, doc: Document) -> Result<Receipt> {
        self.expire();
        let bytes = serde_json::to_vec(&("lightweight-v1", url.as_str(), &doc))
            .map_err(|_| Refusal::Unavailable)?;
        let digest = Sha256::digest(&bytes).into();
        let size = bytes.len() + std::mem::size_of::<Entry>() + doc.targets.len() * 128 + 256;
        if size > 4 * MIB {
            return Err(Refusal::BudgetExceeded);
        }
        if let Some(i) = self
            .0
            .iter()
            .position(|e| e.current && e.binding == binding && e.digest == digest)
        {
            let entry = self.0.remove(i).ok_or(Refusal::Unavailable)?;
            let receipt = entry.receipt.clone();
            self.0.push_back(entry);
            return Ok(receipt);
        }
        let receipt = Receipt {
            read_id: token()?,
            cursor: token()?,
            page: doc.page,
        };
        let job = binding.job;
        let same = |e: &Entry| e.binding.job == job && e.binding.source == binding.source;
        for e in self.0.iter_mut().filter(|e| same(e)) {
            e.current = false;
        }
        if self.0.iter().filter(|e| same(e)).count() >= 2 {
            if let Some(i) = self.0.iter().position(same) {
                self.0.remove(i);
            }
        }
        let mine = |e: &&Entry| e.binding.job == job;
        while self.0.iter().filter(mine).count() >= 32
            || self.0.iter().filter(mine).map(|e| e.size).sum::<usize>() + size > 4 * MIB
        {
            let i = self
                .0
                .iter()
                .position(|e| e.binding.job == job)
                .ok_or(Refusal::Unavailable)?;
            self.0.remove(i);
        }
        while self.0.iter().map(|e| e.size).sum::<usize>() + size > 16 * MIB {
            self.0.pop_front();
        }
        self.0.push_back(Entry {
            binding,
            size,
            digest,
            receipt: receipt.clone(),
            targets: doc.targets,
            created: now(),
            current: true,
        });
        Ok(receipt)
    }
}
