//! One short-lived parser per document. Only bounded pipes cross this
//! boundary. No page bytes in argv, environment, diagnostics or on disk.
use super::{extract, Document, Refusal, Result, Url, DECODED, UNAVAILABLE, WIRE};
use flate2::read::MultiGzDecoder;
use std::{io::Read, process::Stdio};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    process::Command,
};

#[cfg(test)]
thread_local! {
    pub(super) static LAST_CHILD: std::cell::Cell<Option<u32>> = const { std::cell::Cell::new(None) };
}

pub(super) async fn parse(
    url: &Url,
    html: bool,
    gzip: bool,
    limit: usize,
    bytes: &[u8],
    cancelled: &mut tokio::sync::watch::Receiver<bool>,
    deadline: tokio::time::Instant,
) -> Result<Document> {
    let exe = std::env::current_exe().map_err(|_| UNAVAILABLE)?;
    #[cfg(test)]
    let exe = exe
        .parent()
        .and_then(|p| p.parent())
        .ok_or(UNAVAILABLE)?
        .join("raveld");
    let parent_pid = std::process::id() as libc::pid_t;
    let mut cmd = Command::new(exe);
    cmd.env_clear().env("RAVEL_DOCUMENT_PIPE", "1");
    #[cfg(debug_assertions)]
    if let Ok(allow) = std::env::var(crate::egress::TEST_ALLOW_ENV) {
        if !allow.is_empty() {
            cmd.env(crate::egress::TEST_ALLOW_ENV, allow);
        }
    }
    // SAFETY: `prctl(PR_SET_PDEATHSIG, ...)`, `getppid`, and `_exit` are
    // async-signal-safe. Ensures even `SIGKILL` of the parent terminates
    // the sandboxed parser child immediately.
    unsafe {
        cmd.pre_exec(move || {
            if libc::getppid() != parent_pid {
                libc::_exit(128 + libc::SIGKILL);
            }
            if libc::prctl(
                libc::PR_SET_PDEATHSIG,
                libc::SIGKILL as libc::c_ulong,
                0,
                0,
                0,
            ) != 0
            {
                return Err(std::io::Error::last_os_error());
            }
            // Re-check after `prctl` to close the parent-death race window.
            if libc::getppid() != parent_pid {
                libc::_exit(128 + libc::SIGKILL);
            }
            Ok(())
        });
    }
    let mut child = cmd
        .current_dir("/")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .kill_on_drop(true)
        .spawn()
        .map_err(|_| UNAVAILABLE)?;
    #[cfg(test)]
    LAST_CHILD.set(child.id());
    let work = async {
        let mut writer = child.stdin.take().ok_or(UNAVAILABLE)?;
        let header = format!("{} {} {} {}\n", html as u8, gzip as u8, limit, url);
        writer
            .write_all(header.as_bytes())
            .await
            .map_err(|_| UNAVAILABLE)?;
        writer.write_all(bytes).await.map_err(|_| UNAVAILABLE)?;
        drop(writer);
        let mut data = Vec::new();
        child
            .stdout
            .take()
            .ok_or(UNAVAILABLE)?
            .take((DECODED + 1) as u64)
            .read_to_end(&mut data)
            .await
            .map_err(|_| UNAVAILABLE)?;
        if data.len() > DECODED || !child.wait().await.map_err(|_| UNAVAILABLE)?.success() {
            return Err(Refusal::BudgetExceeded);
        }
        serde_json::from_slice(&data).map_err(|_| UNAVAILABLE)?
    };
    let result = tokio::select! {
        biased;
        _ = cancelled.changed() => Err(Refusal::Cancelled),
        _ = tokio::time::sleep_until(deadline) => Err(Refusal::BudgetExceeded),
        done = work => done,
    };
    if child.id().is_some() {
        // Complete cancellation only after reaping, even for a partially
        // written document. Dropping the whole operation also kills the child.
        let _ = child.kill().await;
        child.wait().await.map_err(|_| UNAVAILABLE)?;
    }
    result
}

fn parser_filter() -> Option<Vec<libc::sock_filter>> {
    // Linux audit ABI tags include the word size and byte order. Never
    // interpret another ABI's syscall numbers using the native allowlist.
    let arch = if cfg!(all(target_arch = "x86_64", target_pointer_width = "64")) {
        0xc000_003e // AUDIT_ARCH_X86_64
    } else if cfg!(all(
        target_arch = "aarch64",
        target_endian = "little",
        target_pointer_width = "64"
    )) {
        0xc000_00b7 // AUDIT_ARCH_AARCH64
    } else {
        return None;
    };
    // Only the pipe descriptors survive. Default deny includes open, exec,
    // socket and all connection operations. Allow allocation and exit.
    let op = |code, jt, jf, k| libc::sock_filter { code, jt, jf, k };
    let load_word = |offset: usize| op(0x20, 0, 0, offset as u32);
    let mut rules = vec![
        load_word(std::mem::offset_of!(libc::seccomp_data, arch)),
        op(0x15, 1, 0, arch), // Only the native ABI may skip the kill.
        op(0x06, 0, 0, libc::SECCOMP_RET_KILL_PROCESS),
        load_word(std::mem::offset_of!(libc::seccomp_data, nr)),
    ];
    for call in [
        libc::SYS_read,
        libc::SYS_write,
        libc::SYS_close,
        libc::SYS_exit,
        libc::SYS_exit_group,
        libc::SYS_brk,
        libc::SYS_mmap,
        libc::SYS_munmap,
        libc::SYS_mremap,
        libc::SYS_mprotect,
        libc::SYS_madvise,
        libc::SYS_futex,
        libc::SYS_rt_sigreturn,
        libc::SYS_getrandom,
        libc::SYS_clock_gettime,
    ] {
        rules.push(op(0x15, 0, 1, call as u32));
        rules.push(op(0x06, 0, 0, libc::SECCOMP_RET_ALLOW));
    }
    rules.push(op(0x06, 0, 0, libc::SECCOMP_RET_ERRNO | libc::EPERM as u32));
    Some(rules)
}

#[test]
fn parser_checks_native_arch_before_syscall_number() {
    let native = match (
        std::env::consts::ARCH,
        usize::BITS,
        cfg!(target_endian = "little"),
    ) {
        ("x86_64", 64, true) => 0xc000_003e,
        ("aarch64", 64, true) => 0xc000_00b7,
        _ => return assert!(parser_filter().is_none()),
    };
    let rules = parser_filter().expect("supported native ABI");
    // Check the emitted BPF, including the true and false branch offsets.
    let instruction = |i: usize| {
        let op = &rules[i];
        (op.code, op.jt, op.jf, op.k)
    };
    assert_eq!(instruction(0), (0x20, 0, 0, 4));
    assert_eq!(instruction(1), (0x15, 1, 0, native));
    assert_eq!(instruction(2), (0x06, 0, 0, libc::SECCOMP_RET_KILL_PROCESS));
    assert_eq!(instruction(3), (0x20, 0, 0, 0));
}

fn restrict() -> bool {
    let Some(mut rules) = parser_filter() else {
        return false;
    };
    let memory = libc::rlimit {
        rlim_cur: 256 << 20,
        rlim_max: 256 << 20,
    };
    let cpu = libc::rlimit {
        rlim_cur: 3,
        rlim_max: 3,
    };
    let filter = libc::sock_fprog {
        len: rules.len() as u16,
        filter: rules.as_mut_ptr(),
    };
    // SAFETY: the fresh single-threaded process owns the descriptors and
    // both rlimits and the filter are fully initialized for each syscall.
    unsafe {
        libc::syscall(libc::SYS_close_range, 3u32, u32::MAX, 0u32) == 0
            && libc::setrlimit(libc::RLIMIT_AS, &memory) == 0
            && libc::setrlimit(libc::RLIMIT_CPU, &cpu) == 0
            && libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0
            && libc::prctl(libc::PR_SET_SECCOMP, libc::SECCOMP_MODE_FILTER, &filter) == 0
    }
}

pub(super) fn document(input: &[u8]) -> Result<Document> {
    let end = input.iter().position(|b| *b == b'\n').ok_or(UNAVAILABLE)?;
    let mut fields = std::str::from_utf8(&input[..end])
        .map_err(|_| UNAVAILABLE)?
        .split(' ');
    let html = fields.next() == Some("1");
    let gzip = fields.next() == Some("1");
    let limit = fields
        .next()
        .and_then(|s| s.parse::<usize>().ok())
        .filter(|n| *n <= 64_000)
        .ok_or(UNAVAILABLE)?;
    let url = Url::parse(fields.next().ok_or(UNAVAILABLE)?).map_err(|_| UNAVAILABLE)?;
    let body = &input[end + 1..];
    if body.len() > WIRE {
        return Err(Refusal::BudgetExceeded);
    }
    let mut decoded = Vec::new();
    let body = if gzip {
        MultiGzDecoder::new(body)
            .take((DECODED + 1) as u64)
            .read_to_end(&mut decoded)
            .map_err(|_| Refusal::Denied)?;
        if decoded.len() > DECODED {
            return Err(Refusal::BudgetExceeded);
        }
        &decoded[..]
    } else {
        body
    };
    extract::extract(
        std::str::from_utf8(body).map_err(|_| Refusal::Denied)?,
        &url,
        html,
        limit,
    )
}

#[doc(hidden)]
pub fn parser_child() -> bool {
    if !restrict() {
        return false;
    }
    let mut data = Vec::new();
    if std::io::stdin()
        .take((WIRE + 8300) as u64)
        .read_to_end(&mut data)
        .is_err()
    {
        return false;
    }
    serde_json::to_writer(std::io::stdout().lock(), &document(&data)).is_ok()
}
