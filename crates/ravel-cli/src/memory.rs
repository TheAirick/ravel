//! RAV-48 step 4: `ravel status` memory, the same numbers as Settings → Performance.
//!
//! Memory is private memory (`Private_Clean + Private_Dirty` from `/proc/<pid>/smaps_rollup`),
//! counted once, never RSS. Compressed memory is `SwapPss`. The CLI has no tab → process map (only
//! the shell knows which tab lives in which renderer), so it reports per process kind: page
//! processes (every tab plus the spare one), shared helpers and Ravel itself. Their sum is the same
//! Total the Performance page shows.
//!
//! Everything here only reads `/proc` and `/sys`; nothing is written.

use serde::Serialize;
use std::collections::{HashMap, HashSet};
use std::fs;
use std::path::Path;

/// Memory of one process, in bytes.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct ProcMemory {
    pub private_clean: u64,
    pub private_dirty: u64,
    pub swap_pss: u64,
}

impl ProcMemory {
    pub fn private_bytes(&self) -> u64 {
        self.private_clean + self.private_dirty
    }
}

/// Parses `/proc/<pid>/smaps_rollup`. `None` when it has no private lines.
pub fn parse_smaps_rollup(text: &str) -> Option<ProcMemory> {
    let mut out = ProcMemory::default();
    let mut saw_private = false;
    for line in text.lines() {
        let Some((key, rest)) = line.split_once(':') else {
            continue;
        };
        let Some(kb) = rest
            .split_whitespace()
            .next()
            .and_then(|n| n.parse::<u64>().ok())
        else {
            continue;
        };
        let bytes = kb * 1024;
        match key.trim() {
            "Private_Clean" => {
                out.private_clean = bytes;
                saw_private = true;
            }
            "Private_Dirty" => {
                out.private_dirty = bytes;
                saw_private = true;
            }
            "SwapPss" => out.swap_pss = bytes,
            _ => {}
        }
    }
    saw_private.then_some(out)
}

/// Parses `/proc/<pid>/stat` into (parent pid, command name). The name may hold spaces and ')'.
pub fn parse_stat(text: &str) -> Option<(u32, String)> {
    let open = text.find('(')?;
    let close = text.rfind(')')?;
    if close <= open {
        return None;
    }
    let comm = text[open + 1..close].to_owned();
    let mut fields = text.get(close + 2..)?.split_whitespace();
    let _state = fields.next()?;
    let ppid = fields.next()?.parse::<u32>().ok()?;
    Some((ppid, comm))
}

/// Ladybird's page process (one per site; Ravel calls these renderers).
pub fn is_page_process(comm: &str) -> bool {
    let c = comm.trim();
    c == "WebContent"
        || c.starts_with("ladybird-render")
        || c.starts_with(".ladybird-rende")
        || c.starts_with("ladybird-webcon")
        || c.starts_with(".ladybird-webco")
}

/// The shell's direct-placement placeholders (`CgroupFreezer::kPlaceholderComm`). They share the
/// shell's address space, so `/proc` shows each with the shell's whole private memory: they are
/// never counted.
pub const PLACEHOLDER_COMM: &str = "ravel-scopehold";

/// Whether two processes share one address space (`kcmp(KCMP_VM)`): the shell and a placeholder,
/// including those of a shell older than the placeholder name. `false` when the kernel can't say.
fn shares_memory(a: u32, b: u32) -> bool {
    const KCMP_VM: libc::c_long = 1;
    // SAFETY: kcmp only reads the two pids' task state; no memory is passed in.
    unsafe {
        libc::syscall(
            libc::SYS_kcmp,
            a as libc::c_long,
            b as libc::c_long,
            KCMP_VM,
            0 as libc::c_long,
            0 as libc::c_long,
        ) == 0
    }
}

/// Matches plain and Nix-wrapped shell names, accounting for the 15-byte limit on `comm`.
pub fn is_shell_process(comm: &str) -> bool {
    let c = comm.trim();
    c == "ravel-shell" || c.starts_with(".ravel-shell-wr") || c == ".ravel-shell"
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct ProcessLine {
    pub pid: u32,
    pub name: String,
    pub kind: &'static str,
    pub private_bytes: u64,
    pub compressed_bytes: u64,
}

/// One running Ravel window process and what it and its children use.
#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct ShellMemory {
    pub pid: u32,
    /// Page processes: every tab's renderers plus the spare one.
    pub pages_bytes: u64,
    pub page_processes: usize,
    /// GPU, network, image, audio and other helpers.
    pub helpers_bytes: u64,
    /// The shell itself.
    pub shell_bytes: u64,
    pub total_bytes: u64,
    pub compressed_bytes: u64,
    /// Processes whose memory this user may not read (another user's, or ones that turned off
    /// reading by other programs). They are left out of the totals and said so.
    pub unreadable: usize,
    pub processes: Vec<ProcessLine>,
}

/// The cgroup scopes of tab renderers (one per renderer process, `ravel-tab-process-<shell>-<n>.scope`;
/// older shells used one per tab), for the `--verbose` cross-check.
#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct ScopeLine {
    pub scope: String,
    pub memory_current: u64,
}

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct MemoryReport {
    pub shells: Vec<ShellMemory>,
    /// zram compressed / original size; `None` when there is no zram.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub zram_ratio: Option<f64>,
    pub swap_on_disk: bool,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub tab_scopes: Vec<ScopeLine>,
}

fn read_small(path: &Path) -> Option<String> {
    fs::read_to_string(path).ok()
}

/// Reads every running `ravel-shell` under `proc_root`. `sys_root` is `/sys` (for zram and the
/// tab scopes, the latter only when `with_scopes`).
pub fn sample(proc_root: &Path, sys_root: &Path, with_scopes: bool) -> MemoryReport {
    let mut stats: HashMap<u32, (u32, String)> = HashMap::new();
    if let Ok(entries) = fs::read_dir(proc_root) {
        for entry in entries.flatten() {
            let Some(pid) = entry
                .file_name()
                .to_str()
                .and_then(|n| n.parse::<u32>().ok())
            else {
                continue;
            };
            if let Some(stat) = read_small(&entry.path().join("stat")).and_then(|t| parse_stat(&t))
            {
                stats.insert(pid, stat);
            }
        }
    }
    let mut children: HashMap<u32, Vec<u32>> = HashMap::new();
    for (pid, (ppid, _)) in &stats {
        children.entry(*ppid).or_default().push(*pid);
    }
    let mut shell_pids: Vec<u32> = stats
        .iter()
        .filter(|(_, (_, comm))| is_shell_process(comm))
        .map(|(pid, _)| *pid)
        .collect();
    // A shell started by another shell (a verify child) is reported under its parent.
    shell_pids.retain(|pid| {
        let mut cur = stats.get(pid).map(|s| s.0).unwrap_or(0);
        let mut hops = 0;
        while cur > 1 && hops < 64 {
            if stats.get(&cur).is_some_and(|s| is_shell_process(&s.1)) {
                return false;
            }
            cur = stats.get(&cur).map(|s| s.0).unwrap_or(0);
            hops += 1;
        }
        true
    });
    shell_pids.sort_unstable();

    let mut shells = Vec::new();
    for shell in shell_pids {
        let mut seen: HashSet<u32> = HashSet::new();
        let mut queue = vec![shell];
        let mut order = vec![shell];
        seen.insert(shell);
        let real_proc = proc_root == Path::new("/proc");
        let is_placeholder = |pid: u32| {
            stats
                .get(&pid)
                .is_some_and(|s| s.1.trim() == PLACEHOLDER_COMM)
                || (real_proc && shares_memory(shell, pid))
        };
        while let Some(p) = queue.pop() {
            for c in children.get(&p).into_iter().flatten() {
                if is_placeholder(*c) {
                    continue;
                }
                if seen.len() < 4096 && seen.insert(*c) {
                    queue.push(*c);
                    order.push(*c);
                }
            }
        }
        let mut sm = ShellMemory {
            pid: shell,
            pages_bytes: 0,
            page_processes: 0,
            helpers_bytes: 0,
            shell_bytes: 0,
            total_bytes: 0,
            compressed_bytes: 0,
            unreadable: 0,
            processes: Vec::new(),
        };
        order.sort_unstable();
        for pid in order {
            let Some(mem) = read_small(&proc_root.join(pid.to_string()).join("smaps_rollup"))
                .and_then(|t| parse_smaps_rollup(&t))
            else {
                // Gone since the scan, or not readable. Only count the ones still there.
                if proc_root.join(pid.to_string()).exists() {
                    sm.unreadable += 1;
                }
                continue;
            };
            let comm = stats.get(&pid).map(|s| s.1.clone()).unwrap_or_default();
            let kind = if pid == shell {
                sm.shell_bytes += mem.private_bytes();
                "ravel"
            } else if is_page_process(&comm) {
                sm.pages_bytes += mem.private_bytes();
                sm.page_processes += 1;
                "pages"
            } else {
                sm.helpers_bytes += mem.private_bytes();
                "helper"
            };
            sm.compressed_bytes += mem.swap_pss;
            sm.processes.push(ProcessLine {
                pid,
                name: comm,
                kind,
                private_bytes: mem.private_bytes(),
                compressed_bytes: mem.swap_pss,
            });
        }
        sm.total_bytes = sm.pages_bytes + sm.helpers_bytes + sm.shell_bytes;
        shells.push(sm);
    }

    // zram: mm_stat is "orig_data_size compr_data_size ...".
    let (mut orig, mut compr) = (0u64, 0u64);
    if let Ok(entries) = fs::read_dir(sys_root.join("block")) {
        for entry in entries.flatten() {
            if !entry.file_name().to_string_lossy().starts_with("zram") {
                continue;
            }
            if let Some(text) = read_small(&entry.path().join("mm_stat")) {
                let mut f = text.split_whitespace();
                orig += f.next().and_then(|v| v.parse::<u64>().ok()).unwrap_or(0);
                compr += f.next().and_then(|v| v.parse::<u64>().ok()).unwrap_or(0);
            }
        }
    }
    let zram_ratio = (orig > 0).then(|| compr as f64 / orig as f64);
    let swap_on_disk = read_small(&proc_root.join("swaps"))
        .map(|t| {
            t.lines()
                .skip(1)
                .filter_map(|l| l.split_whitespace().next())
                .any(|dev| !dev.contains("zram"))
        })
        .unwrap_or(false);

    let mut tab_scopes = Vec::new();
    if with_scopes {
        collect_tab_scopes(&sys_root.join("fs/cgroup"), 0, &mut tab_scopes);
        tab_scopes.sort_by(|a, b| a.scope.cmp(&b.scope));
    }

    MemoryReport {
        shells,
        zram_ratio,
        swap_on_disk,
        tab_scopes,
    }
}

// Finds `ravel-tab-*.scope` directories (read-only) and their memory.current.
fn collect_tab_scopes(dir: &Path, depth: usize, out: &mut Vec<ScopeLine>) {
    if depth > 8 || out.len() > 512 {
        return;
    }
    let Ok(entries) = fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let Ok(ft) = entry.file_type() else {
            continue;
        };
        if !ft.is_dir() || ft.is_symlink() {
            continue;
        }
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with("ravel-tab-") && name.ends_with(".scope") {
            if let Some(cur) = read_small(&entry.path().join("memory.current"))
                .and_then(|t| t.trim().parse::<u64>().ok())
            {
                out.push(ScopeLine {
                    scope: name,
                    memory_current: cur,
                });
            }
        } else {
            collect_tab_scopes(&entry.path(), depth + 1, out);
        }
    }
}

/// "142 MB" / "1.4 GB", the same rounding as the shell.
pub fn format_bytes(bytes: u64) -> String {
    let mb = bytes as f64 / (1024.0 * 1024.0);
    if mb >= 1024.0 {
        let gb = mb / 1024.0;
        if mb >= 10240.0 {
            format!("{gb:.0} GB")
        } else {
            format!("{gb:.1} GB")
        }
    } else {
        format!("{} MB", mb.round() as u64)
    }
}

/// The text block `ravel status` prints.
pub fn render(report: &MemoryReport, verbose: bool) -> String {
    let mut out = String::new();
    if report.shells.is_empty() {
        out.push_str("memory: Ravel isn't running");
        return out;
    }
    for (i, s) in report.shells.iter().enumerate() {
        if i > 0 {
            out.push('\n');
        }
        if s.processes.is_empty() && s.unreadable > 0 {
            out.push_str(&format!(
                "memory (pid {}): can't read it from here (that window doesn't let other programs read its memory); Settings → Performance shows it",
                s.pid
            ));
            continue;
        }
        out.push_str(&format!(
            "memory (pid {}): {} total, private memory counted once (never RSS)\n  page processes: {} in {} (all tabs plus the spare one)\n  shared helpers: {}\n  Ravel itself: {}",
            s.pid,
            format_bytes(s.total_bytes),
            format_bytes(s.pages_bytes),
            s.page_processes,
            format_bytes(s.helpers_bytes),
            format_bytes(s.shell_bytes),
        ));
        if s.compressed_bytes > 0 {
            if report.swap_on_disk && report.zram_ratio.is_none() {
                out.push_str(&format!(
                    "\n  swapped to disk: {}",
                    format_bytes(s.compressed_bytes)
                ));
            } else {
                let ratio = report.zram_ratio.unwrap_or(0.33);
                out.push_str(&format!(
                    "\n  compressed: {} (≈ {} of RAM)",
                    format_bytes(s.compressed_bytes),
                    format_bytes((s.compressed_bytes as f64 * ratio) as u64)
                ));
            }
        }
        if s.unreadable > 0 {
            out.push_str(&format!(
                "\n  not counted: {} process{} this user can't read",
                s.unreadable,
                if s.unreadable == 1 { "" } else { "es" }
            ));
        }
        if verbose {
            for p in &s.processes {
                out.push_str(&format!(
                    "\n    {:>7}  {:<16} {:<7} {:>8}",
                    p.pid,
                    crate::sanitize_terminal_single_line(&p.name),
                    p.kind,
                    format_bytes(p.private_bytes)
                ));
            }
        }
    }
    if verbose && !report.tab_scopes.is_empty() {
        out.push_str("\n  renderer scopes (memory.current, includes page cache):");
        for sc in &report.tab_scopes {
            out.push_str(&format!(
                "\n    {:<40} {:>8}",
                crate::sanitize_terminal_single_line(&sc.scope),
                format_bytes(sc.memory_current)
            ));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn write(path: &Path, text: &str) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, text).unwrap();
    }

    fn rollup(clean_kb: u64, dirty_kb: u64, swap_kb: u64) -> String {
        format!(
            "00400000-7fff ---p 00000000 00:00 0  [rollup]\nRss:  {} kB\nPss:  {} kB\nPrivate_Clean:  {clean_kb} kB\nPrivate_Dirty:  {dirty_kb} kB\nSwap: {swap_kb} kB\nSwapPss:  {swap_kb} kB\n",
            clean_kb + dirty_kb + 40000,
            clean_kb + dirty_kb + 5000
        )
    }

    fn add(proc: &Path, pid: u32, comm: &str, ppid: u32, clean: u64, dirty: u64, swap: u64) {
        let dir = proc.join(pid.to_string());
        write(
            &dir.join("stat"),
            &format!("{pid} ({comm}) S {ppid} 1 1 0 -1 0 0 0 0 0 5 5 0 0 20 0 1 0\n"),
        );
        write(&dir.join("smaps_rollup"), &rollup(clean, dirty, swap));
    }

    #[test]
    fn parses_rollup_and_stat() {
        let m = parse_smaps_rollup(&rollup(100, 200, 7)).expect("rollup");
        assert_eq!(m.private_bytes(), 300 * 1024);
        assert_eq!(m.swap_pss, 7 * 1024);
        assert_eq!(
            parse_smaps_rollup("Private_Clean: 100 kB\nPrivate_Dirty: 200 kB\nSwapPss: 7 kB\n"),
            Some(m)
        );
        assert!(parse_smaps_rollup("Rss: 5 kB\n").is_none());
        assert_eq!(
            parse_stat("9 (Web (Content) x) S 4 1 1"),
            Some((4, "Web (Content) x".to_owned()))
        );
        assert_eq!(format_bytes(142 * 1024 * 1024), "142 MB");
        assert_eq!(format_bytes(1536 * 1024 * 1024), "1.5 GB");
    }

    #[test]
    fn sums_a_fake_shell_tree_like_the_performance_page() {
        let dir = tempfile::tempdir().unwrap();
        let proc = dir.path().join("proc");
        let sys = dir.path().join("sys");
        add(&proc, 100, ".ravel-shell-wr", 1, 10000, 50000, 0);
        add(&proc, 101, "WebContent", 100, 20000, 100000, 3000);
        add(&proc, 102, "WebContent", 100, 4000, 30000, 0);
        add(&proc, 103, "RequestServer", 100, 500, 7500, 100);
        add(&proc, 104, "ImageDecoder", 103, 100, 900, 0);
        add(&proc, 200, "unrelated", 1, 900000, 900000, 0);
        // Four direct-placement placeholders: /proc shows each with the shell's memory again.
        for pid in 300..304 {
            add(&proc, pid, PLACEHOLDER_COMM, 100, 10000, 50000, 0);
        }
        write(
            &sys.join("block/zram0/mm_stat"),
            "4000000 1000000 1200000 0 0\n",
        );
        write(
            &proc.join("swaps"),
            "Filename Type Size Used Priority\n/dev/zram0 partition 8000000 3100 100\n",
        );
        let cg = sys.join("fs/cgroup/user.slice/app.slice/ravel-tab-100-\x1b[31m\u{202e}7.scope");
        write(&cg.join("memory.current"), "5242880\n");

        let r = sample(&proc, &sys, true);
        assert_eq!(r.shells.len(), 1);
        let s = &r.shells[0];
        assert_eq!(s.pid, 100);
        assert_eq!(s.pages_bytes, (120000 + 34000) * 1024);
        assert_eq!(s.page_processes, 2);
        assert_eq!(s.helpers_bytes, (8000 + 1000) * 1024);
        assert_eq!(s.shell_bytes, 60000 * 1024);
        assert!(s.processes.iter().all(|p| p.name != PLACEHOLDER_COMM));
        assert_eq!(
            s.total_bytes,
            s.pages_bytes + s.helpers_bytes + s.shell_bytes
        );
        assert_eq!(s.compressed_bytes, 3100 * 1024);
        assert_eq!(r.zram_ratio, Some(0.25));
        assert!(!r.swap_on_disk);
        assert_eq!(r.tab_scopes.len(), 1);
        assert_eq!(r.tab_scopes[0].memory_current, 5 * 1024 * 1024);

        let text = render(&r, true);
        assert!(text.contains("218 MB total"), "{text}");
        assert!(text.contains("page processes: 150 MB in 2"), "{text}");
        assert!(text.contains("compressed: 3 MB (≈ 1 MB of RAM)"), "{text}");
        assert!(text.contains("ravel-tab-100-7.scope"), "{text}");
        assert!(!text.contains("unrelated"), "{text}");
    }

    #[test]
    fn says_so_when_memory_cant_be_read() {
        let dir = tempfile::tempdir().unwrap();
        let proc = dir.path().join("proc");
        // A shell whose smaps_rollup is missing (stands in for "permission denied"), with one
        // readable page process, and a second shell nothing can be read from.
        add(&proc, 100, ".ravel-shell-wr", 1, 10000, 50000, 0);
        add(&proc, 101, "WebContent", 100, 20000, 100000, 0);
        fs::remove_file(proc.join("100/smaps_rollup")).unwrap();
        add(&proc, 300, "ravel-shell", 1, 1, 1, 0);
        fs::remove_file(proc.join("300/smaps_rollup")).unwrap();

        let r = sample(&proc, dir.path(), false);
        assert_eq!(r.shells.len(), 2);
        assert_eq!(r.shells[0].unreadable, 1);
        assert_eq!(r.shells[1].unreadable, 1);
        let text = render(&r, false);
        assert!(
            text.contains("not counted: 1 process this user can't read"),
            "{text}"
        );
        assert!(
            text.contains("memory (pid 300): can't read it from here"),
            "{text}"
        );
        assert!(!text.contains("memory (pid 300): 0 MB"), "{text}");
    }

    #[test]
    fn says_so_when_ravel_isnt_running() {
        let dir = tempfile::tempdir().unwrap();
        let r = sample(dir.path(), dir.path(), false);
        assert!(r.shells.is_empty());
        assert_eq!(render(&r, false), "memory: Ravel isn't running");
    }
}
