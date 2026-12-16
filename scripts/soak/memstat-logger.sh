#!/bin/bash
# RAV-48 soak side-log (read-only): every 120 s, record the cgroup memory counters of every Ravel tab
# scope of this user, to see which counter grows while a tab is frozen (bug 6 in
# docs/investigations/rav-48-cloud-soak.md). Run it on the soak machine next to a running soak:
#   systemd-run --user --collect --unit=ravel-soak-memstat -p Nice=19 -p RuntimeMaxSec=8h \
#     ~/ravel-soak/memstat-logger.sh ~/ravel-soak/runs/<label>/memstat.log
# Line format: <unix time> <scope> tabs=<user.ravel.tabs label> frozen= weight= procs= current= swap= <memory.stat fields in bytes>
set -u
out=$1
cg=/sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/app.slice
while true; do
  t=$(date +%s)
  for d in "$cg"/ravel-tab-*.scope; do
    [ -e "$d/cgroup.events" ] || continue
    f=$(awk '$1=="frozen"{print $2}' "$d/cgroup.events")
    w=$(cat "$d/cpu.weight" 2>/dev/null)
    n=$(wc -l <"$d/cgroup.procs")
    tabs=$(python3 -c 'import os,sys
try: print(os.getxattr(sys.argv[1], "user.ravel.tabs").decode() or "-")
except OSError: print("-")' "$d" 2>/dev/null)
    echo "$t $(basename "$d") tabs=${tabs:--} frozen=$f weight=$w procs=$n current=$(cat "$d/memory.current") swap=$(cat "$d/memory.swap.current") $(awk '$1~/^(anon|file|shmem|sock|kernel|slab|swapcached|file_mapped|percpu|vmalloc|kernel_stack|pagetables)$/{printf "%s=%s ",$1,$2}' "$d/memory.stat")"
  done >>"$out"
  sleep 120
done
