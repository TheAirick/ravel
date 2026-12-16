#!/bin/bash
# RAV-48 soak side-log (read-only): every 30 s, record what else is running on the soak machine, so
# the report can mark the windows when other workers' cloud-tests and builds ran next to the soak.
# It never takes a lock: run.lock holders are read from /proc/locks.
#   systemd-run --user --collect --unit=ravel-soak-activity -p Nice=19 -p RuntimeMaxSec=9h \
#     ~/ravel-soak/vm-activity-logger.sh ~/ravel-soak/runs/<label>/activity.csv <soak shell unit>
# Columns: t, cloud_test_lock_pid, cloud_test_run (run directory of the lock holder), test_shells
# (ravel-shell processes outside the soak's unit), nix_builders (nixbld processes), cargo_rustc,
# other_cpu_pct (all CPU minus the soak unit's), psi_mem_some10, psi_mem_full10, psi_cpu_some10,
# mem_available_mb, load1
set -u
out=$1
soak_unit=${2:-ravel-soak-run-B.service}
lockf=$HOME/ravel-cloud-test/run.lock
soak_cg=/sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/app.slice/$soak_unit
[ -s "$out" ] || echo "t,cloud_test_lock_pid,cloud_test_run,test_shells,nix_builders,cargo_rustc,other_cpu_pct,psi_mem_some10,psi_mem_full10,psi_cpu_some10,mem_available_mb,load1" >"$out"
read_cpu() { awk '/^cpu /{print $2+$3+$4+$6+$7+$8}' /proc/stat; }
app=/sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/app.slice
soak_shell_pids() { for p in $(cat "$soak_cg/cgroup.procs" 2>/dev/null); do
  case "$(tr '\0' ' ' <"/proc/$p/cmdline" 2>/dev/null)" in *ravel-shell*) echo "$p";; esac; done; }
# CPU of the soak: its unit plus the tab scopes of its shell(s). Approximate: a scope that goes
# away between two samples takes its count with it (the delta is clamped at 0 below).
soak_usec() { local s=0 v p f
  v=$(awk '/^usage_usec/{print $2}' "$soak_cg/cpu.stat" 2>/dev/null); s=$((s + ${v:-0}))
  for p in $(soak_shell_pids); do for f in "$app"/ravel-tab-"$p"-*.scope/cpu.stat "$app"/ravel-tab-process-"$p"-*.scope/cpu.stat; do
    [ -e "$f" ] || continue; v=$(awk '/^usage_usec/{print $2}' "$f"); s=$((s + ${v:-0})); done; done
  echo $s; }
hz=$(getconf CLK_TCK)
prev_cpu=$(read_cpu); prev_soak=$(soak_usec); prev_t=$(date +%s.%N)
while true; do
  sleep 30
  t=$(date +%s.%N)
  cpu=$(read_cpu); soak=$(soak_usec)
  other=$(awk -v a="$prev_cpu" -v b="$cpu" -v s0="$prev_soak" -v s1="$soak" -v t0="$prev_t" -v t1="$t" -v hz="$hz" \
    'BEGIN{d=t1-t0; all=(b-a)/hz; so=(s1-s0)/1e6; v=(all-so)/d*100; if(v<0)v=0; printf "%.0f", v}')
  prev_cpu=$cpu; prev_soak=$soak; prev_t=$t
  lockpid=""; run=""
  if [ -e "$lockf" ]; then
    ino=$(stat -c %i "$lockf")
    lockpid=$(awk -v i=":$ino " 'index($0" ",i) && $2!="->" {print $5; exit}' /proc/locks)
    if [ -n "$lockpid" ] && [ -d "/proc/$lockpid" ]; then
      run=$(readlink "/proc/$lockpid/cwd" 2>/dev/null | sed "s|$HOME/||")
    fi
  fi
  # ravel-shell and ravel-*-tests processes that are not the soak's (cloud-test's checks).
  shells=$(ps -eo pid=,args= | awk '$2 ~ /ravel-shell|ravel-[a-z-]*-tests/ {print $1}' | while read -r p; do
    grep -q "$soak_unit" "/proc/$p/cgroup" 2>/dev/null || echo "$p"; done | wc -l)
  nixb=$(ps -u nixbld -o pid= 2>/dev/null | wc -l)
  [ "$nixb" -gt 0 ] || nixb=$(ps -eo user= | grep -c '^nixbld' || true)
  cargo=$(pgrep -c -x 'rustc|cargo|cc1plus|clang\+\+' 2>/dev/null); cargo=${cargo:-0}
  psi_ms=$(awk '/^some/{split($2,a,"=");print a[2]}' /proc/pressure/memory)
  psi_mf=$(awk '/^full/{split($2,a,"=");print a[2]}' /proc/pressure/memory)
  psi_cs=$(awk '/^some/{split($2,a,"=");print a[2]}' /proc/pressure/cpu)
  avail=$(awk '/^MemAvailable/{printf "%.0f", $2/1024}' /proc/meminfo)
  load=$(cut -d' ' -f1 /proc/loadavg)
  echo "$(date +%s),$lockpid,$run,$shells,$nixb,$cargo,$other,$psi_ms,$psi_mf,$psi_cs,$avail,$load" >>"$out"
done
