#!/usr/bin/env bash
# RAV-54 runs 1–2: one-process-per-read headless cost, then signed-in reads in a live shell's Automation Space.
# Run ONLY inside the bwrap sandbox (measure/sandbox.sh reads.sh): own PID + net namespace, tmpfs home, no D-Bus.
# This is a tidied copy of the script used for runs 1 and 2 (same commands and order; run 2 skipped phase A,
# and its last idle snapshot was labelled after the open-tab attempts, which that run refused). See results/.
# Copy this directory to /tmp/rav54-tools and the fixtures to /tmp/rav54-fixtures first (see the design doc, §2.1).
set -u
P=${RAVEL_PKG:-/nix/store/mhm6rxkb4a42inxm4qp7mx5mnalbxm17-ravel-0.1.0}
T=/tmp/rav54-tools; FIX=/tmp/rav54-fixtures; OUT=/tmp/rav54-out
mkdir -p "$OUT" "$XDG_CONFIG_HOME/ravel" "$XDG_RUNTIME_DIR" "$XDG_STATE_HOME" "$XDG_DATA_HOME"; chmod 700 "$XDG_RUNTIME_DIR"
ms() { date +%s%3N; }
log() { echo "[$(date +%T)] $*" | tee -a "$OUT/log.txt"; }
snap() { python3 "$T/procmem.py" snap $SHELL_PID "$1" >>"$OUT/snaps.jsonl"; }

# The Automation Space is created when automation_space_enabled flips on at run time (like the Settings
# toggle), so start with it off.
cat > "$XDG_CONFIG_HOME/ravel/config.toml" <<'EOF'
[automation]
enabled = true
automation_space_enabled = false
default_trust = "read-only"
allow_agent_auth = true

[automation.spaces.automation]
trust = "full-control"
allow_agent_auth = true
allowed_domains = ["127.0.0.1"]
EOF

(cd "$FIX" && exec python3 -m http.server 8765 --bind 127.0.0.1 >/dev/null 2>&1) & HTTP=$!
sleep 1
A=http://127.0.0.1:8765/article.html; B=http://127.0.0.1:8765/app.html

# ---------- A. one process per read (what raveld does for public reads) ----------
for i in 1 2 3; do
  for u in "$A" "$B"; do
    t0=$(ms)
    QT_QPA_PLATFORM=offscreen "$P/bin/ravel-shell" --headless-read "$u" >"$OUT/headless-$i.json" 2>>"$OUT/headless-stderr.txt" &
    pid=$!
    python3 "$T/procmem.py" peak $pid "$OUT/headless-peak-$i-$(basename $u).json" &
    wait $pid; rc=$?; t1=$(ms); sleep 0.2
    log "headless-read $(basename $u) run $i rc=$rc wall_ms=$((t1-t0)) peak=$(cat "$OUT/headless-peak-$i-$(basename $u).json")"
  done
done

# ---------- B. live shell, signed-in reads in the Automation Space ----------
QT_QPA_PLATFORM=offscreen "$P/bin/ravel-shell" >"$OUT/shell-stdout.txt" 2>"$OUT/shell-stderr.txt" & SHELL_PID=$!
for _ in $(seq 1 300); do [ -S "$XDG_RUNTIME_DIR/ravel/automation.sock" ] && break; sleep 0.1; done
sleep 3
sed 's/automation_space_enabled = false/automation_space_enabled = true/' "$XDG_CONFIG_HOME/ravel/config.toml" > "$XDG_CONFIG_HOME/ravel/c.new"
mv "$XDG_CONFIG_HOME/ravel/c.new" "$XDG_CONFIG_HOME/ravel/config.toml"
sleep 12
snap idle-no-reads; sleep 30; snap idle-no-reads-plus30s

R() { "$P/bin/ravel" --json read --auth --space automation "$1" >"$OUT/read-$2.json" 2>&1; }
t0=$(ms); R "$A" 1; t1=$(ms); log "auth read 1 (first in shell) article: $((t1-t0)) ms"
sleep 2; snap after-1-read-plus2s
for i in $(seq 2 11); do
  u=$A; [ $((i % 2)) -eq 0 ] && u=$B
  t0=$(ms); R "$u" $i; t1=$(ms)
  log "auth read $i $(basename $u): $((t1-t0)) ms ok=$(grep -o '"ok": *[a-z]*' "$OUT/read-$i.json" | head -1)"
done
sleep 2; snap after-11-reads-plus2s
sleep 30; snap after-11-reads-plus32s
sleep 50; snap after-11-reads-plus82s

kill $SHELL_PID; sleep 3; kill -9 $SHELL_PID 2>/dev/null; kill $HTTP 2>/dev/null
log done
