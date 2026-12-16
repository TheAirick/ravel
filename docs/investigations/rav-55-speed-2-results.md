# RAV-55 speed batch 2: session saves off the GUI thread, no polling of paused media

Findings 6 and 8 of [the speed audit](rav-55-speed-audit.md). Measured 2026-12-16.

## What changed

**Session saves (finding 6).** A tab, Space or folder change still schedules a save after 300 ms.
The GUI thread now only takes a snapshot of what the session needs. Most lists are copied by a
reference-count bump, and each tab's session fields are copied one by one. A `ravel-session`
thread builds the JSON, encodes it compactly, and writes it with `QSaveFile` (temp file, fsync,
rename), then fsyncs the directory.

- **Coalescing.** While a write is in flight, newer saves replace each other in the queue, so only
  the newest one is written after it.
- **No duplicate writes.** A save with the same bytes as the last write is skipped.
- **Quit stays synchronous.** `saveSessionNow` is still synchronous and durable, for quit, update
  restarts and imports. It drops a queued save, waits for an in-flight one, and writes on the
  calling thread, so an older background write can never land after it.
- **Shutdown drain.** A save still queued when `TabManager` goes away is written first.
- **Old sessions still load.** The reader takes the old indented files and the new compact ones.
  Smart resume (scroll and media position of unloaded tabs), sleep levels, folders and the archive
  round-trip unchanged. Anything that searches the file's text rather than parsing it must allow
  for no space after the colon: `--verify-resume` check 17a did, and now accepts both spellings.
- **Other JSON files are compact too.** History (`history.json`), site preferences
  (`site-prefs.json`) and the PiP and Peek window geometry files share the same save helper, so
  they are now written as compact JSON as well. Their readers parse JSON, so old and new files load
  either way. They still save on the GUI thread, and only the session fsyncs its directory after
  the rename: the other files don't get that second fsync, so a history save doesn't stall the GUI
  thread any longer than it did before this branch.
- **Favicons stay in the file.** Moving them into a separate cache would need clean-up of orphans,
  and a downgrade would lose them, so that idea from the audit was left out.

**Media poll (finding 8).** The poll now probes only these tabs:

- tabs that are playing;
- the open picture-in-picture tab;
- for 10 seconds, a tab that just played, changed audio state, was activated, or was controlled
  from the mini player, MPRIS or PiP (play, pause, seek, mute, volume, next or previous).

After that, a paused tab gets no probes and the timer stops. Frozen and unloaded tabs are never
probed. A thaw re-checks the poll. `RAVEL_DEBUG_MEDIA_POLL=1` logs each poll probe and each
audible change.

**Known limit: muted playback in a background tab.** When a page starts playing **muted** in a
background tab whose poll has already stopped, the engine reports no audio, so nothing wakes the
poll. Until you switch to that tab, the mini player shows it as paused, and the tab can be frozen
like any quiet tab. Nothing is lost: freezing stops the video where it is, and unloading saves its
position. Sound, or any control from the mini player, MPRIS or PiP, wakes the poll at once.

A page-to-shell 'play' ping was considered and left out. The engine's only channel for it is
console output, which can't be switched off again once on, and while it is on, every object a tab
logs stays alive in its page process. A follow-up after RAV-48 could probe once before freezing a
tab that has media instead.

## Numbers

Before is `main` at `1a10eb1`, after is this branch, both local `Release` builds of `ravel-shell`
from the same toolchain. Each was measured twice, interleaved. The harness is
[`scripts/bench/shell_audit.py`](../../scripts/bench/shell_audit.py) in headless weston, pinned
to CPUs 4-7 and 12-15 at nice 10, with load 1.2–6.3.

| 200 tabs | Before | After |
| --- | --- | --- |
| Tab switch: GUI-thread CPU per switch, save included (`switch --tabs 200 --switches 30`) | 3.05 / 3.16 ms | **1.90 / 1.97 ms** |
| Tab switch: request → next frame (median) | 2.37 / 2.47 ms | 2.36 / 2.49 ms |
| Space switch: GUI-thread CPU per switch (`spaces --tabs 200 --switches 20`) | 37.0 / 37.7 ms | **34.7 / 35.2 ms** |
| Space switch: max GUI polish (median) | 25 / 26 ms | 24 / 25 ms |
| Bytes the GUI thread writes per tab switch | 115 KB | **0.75 KB** (sockets only) |
| Session save on the GUI thread (time) | serialize + write + fsync + rename | **snapshot 0.02 ms** median (max 0.04) per tab switch; 0.10–0.11 ms per Space switch |
| Session-file fsync/rename calls on the GUI thread, 10 Space switches (`--strace-saves`) | 10 (0.46 ms total on an idle NVMe) | **0** (10 on `ravel-session`) |
| Session bytes written in 30 tab switches | 3,454 KB (indented) | 2,336 KB (compact) |

On an idle NVMe the fsync itself is cheap. The win that matters is that a busy disk (compiles,
game updates) can no longer stall a frame: the GUI thread no longer waits on the disk at all.

**Snapshot with most tabs unloaded.** The figures above were taken with loaded tabs. For an
unloaded tab the snapshot also turns its resume point (scroll and media position) into JSON on
the GUI thread. With 200 tabs, all unloaded and 190 of them holding a resume point, the
snapshot costs **0.31 ms mean, 0.50 ms max** over 50 saves (`ravel-tabmodel-tests`, local
Release build, load 3.7). That is under the 1 ms bar, so the resume JSON isn't cached on the tab.

**Paused media.** The headless sandbox can't make the engine report a tab as audible, even with
a private PipeWire and WirePlumber. `shell_audit.py media --private-audio` really plays and
pauses audio in five tabs, but the audio stream stays idle and no PlayingAudio indicator arrives.
Both builds show the same wakeups as the `--silent` control (GUI thread 187–195 per minute),
because the old poll never starts there either.

The figure therefore comes from the unit test, which drives the real `MediaController` timer and
probe path with five paused media tabs:

| 5 paused media tabs, per minute | Before (1.5 s poll, by design) | After (measured in `ravel-tabmodel-tests`) |
| --- | --- | --- |
| Media probes (renderer wakeups) | 200 | **0** |
| Shell poll-timer wakeups | 40 | **0** (timer stopped) |

## Tests

These are in `ravel-tabmodel-tests` (`test_rav55_*`).

**Session saves:**
- coalescing (5 saves during one in-flight write become 1 follow-up write);
- skipping identical bytes;
- the quit-time save never being overtaken by an older background write;
- the shutdown drain;
- SIGKILL halfway through a background write (the previous session stays byte for byte and
  loads);
- an old indented session with smart resume;
- only session saves fsync the directory (history, site preferences and geometry don't);
- the snapshot of 200 unloaded tabs with resume points (printed, and checked to stay cheap).

**Media poll:**
- paused tabs park, resume on play, and keep a short window after a pause, seek, activation or
  PiP close;
- an open PiP tab stays polled;
- frozen tabs get zero probes, and polling resumes on thaw;
- unloaded tabs leave the poll.
