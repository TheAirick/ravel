#!/usr/bin/env bash
# RAV-54 run 3: agent tabs in the Automation Space. INSIDE bwrap only.
set -u
P=${RAVEL_PKG:-/nix/store/mhm6rxkb4a42inxm4qp7mx5mnalbxm17-ravel-0.1.0}
T=/tmp/rav54-tools; FIX=/tmp/rav54-fixtures; OUT=/tmp/rav54-out
mkdir -p "$OUT" "$XDG_CONFIG_HOME/ravel" "$XDG_RUNTIME_DIR" "$XDG_STATE_HOME" "$XDG_DATA_HOME"; chmod 700 "$XDG_RUNTIME_DIR"
ms() { date +%s%3N; }
log() { echo "[$(date +%T)] $*" | tee -a "$OUT/log.txt"; }
snap() { python3 "$T/procmem.py" snap $SHELL_PID "$1" >>"$OUT/snaps.jsonl"; }
cat > "$XDG_CONFIG_HOME/ravel/config.toml" <<'C'
[automation]
enabled = true
automation_space_enabled = false
default_trust = "full-control"
allow_agent_auth = true

[automation.spaces.automation]
trust = "full-control"
allow_agent_auth = true
allowed_domains = ["127.0.0.1"]
C
(cd "$FIX" && exec python3 -m http.server 8765 --bind 127.0.0.1 >/dev/null 2>&1) & HTTP=$!
sleep 1
A=http://127.0.0.1:8765/article.html; B=http://127.0.0.1:8765/app.html
QT_QPA_PLATFORM=offscreen "$P/bin/ravel-shell" >"$OUT/shell-stdout.txt" 2>"$OUT/shell-stderr.txt" & SHELL_PID=$!
for _ in $(seq 1 300); do [ -S "$XDG_RUNTIME_DIR/ravel/automation.sock" ] && break; sleep 0.1; done
sleep 3
sed 's/automation_space_enabled = false/automation_space_enabled = true/' "$XDG_CONFIG_HOME/ravel/config.toml" > "$XDG_CONFIG_HOME/ravel/c.new"; mv "$XDG_CONFIG_HOME/ravel/c.new" "$XDG_CONFIG_HOME/ravel/config.toml"
sleep 4
cp "$XDG_CONFIG_HOME/ravel/config.toml" "$OUT/config-after-create.toml"
sed 's/trust = "read-only"/trust = "full-control"/' "$XDG_CONFIG_HOME/ravel/config.toml" > "$XDG_CONFIG_HOME/ravel/c.new"; mv "$XDG_CONFIG_HOME/ravel/c.new" "$XDG_CONFIG_HOME/ravel/config.toml"
sleep 8
snap idle-automation-space-empty
for i in 1 2 3; do
  t0=$(ms); "$P/bin/ravel" --json open-tab --space automation "$B?t=$i" >"$OUT/open-tab-$i.json" 2>&1; t1=$(ms)
  log "open-tab $i: $((t1-t0)) ms $(head -c 160 "$OUT/open-tab-$i.json" | tr '\n' ' ')"
done
sleep 10; snap agent-tabs-plus10s
sleep 30; snap agent-tabs-plus40s
sleep 30; snap agent-tabs-plus70s
"$P/bin/ravel" --json tabs --space automation >"$OUT/tabs.json" 2>&1
sleep 80; snap agent-tabs-plus150s
IDS=$(grep -ho '"tab_id": *[0-9]*' "$OUT"/open-tab-*.json | grep -o '[0-9]*$' | sort -u)
log "tab ids: $IDS"
for id in $IDS; do
  t0=$(ms); "$P/bin/ravel" --json sleep-tab --space automation --tab "$id" >"$OUT/sleep-$id.json" 2>&1; t1=$(ms)
  log "sleep-tab $id: $((t1-t0)) ms $(head -c 200 "$OUT/sleep-$id.json" | tr '\n' ' ')"
done
sleep 10; snap agent-tabs-slept-plus10s
sleep 20; snap agent-tabs-slept-plus30s
FIRST=$(echo $IDS | awk '{print $1}')
t0=$(ms); "$P/bin/ravel" --json read --space automation --tab "$FIRST" >"$OUT/read-slept-tab.json" 2>&1; t1=$(ms)
log "read --tab $FIRST while slept: $((t1-t0)) ms $(head -c 220 "$OUT/read-slept-tab.json" | tr '\n' ' ')"
t0=$(ms); "$P/bin/ravel" --json read --auth --space automation "$A" >"$OUT/read-auth.json" 2>&1; t1=$(ms)
log "auth read with agent tabs slept: $((t1-t0)) ms ok=$(grep -o '"ok": *[a-z]*' "$OUT/read-auth.json" | head -1)"
sleep 2; snap after-wake-read
kill $SHELL_PID; sleep 3; kill -9 $SHELL_PID 2>/dev/null; kill $HTTP 2>/dev/null
log done
