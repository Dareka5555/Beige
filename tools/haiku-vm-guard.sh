#!/bin/bash
# Runs a build or packaging command on Haiku R1/beta6 and repeats what that
# system spoils. Called in the VM by tools/haiku-vm-build.sh.
#
#   haiku-vm-guard.sh build <build tree> <last build number or -> <command...>
#   haiku-vm-guard.sh package <output folder> <command...>
#
# beta6 has three faults that are not the build's (the first two, seen 2026-12-22,
# are reported by nothing):
#  - it loses pages of a file being written (zeros in a program, blank icons).
#    Only the kernel says so, in the syslog: what was written is made again.
#  - a compiler can lock up while writing its output and never end, with the
#    processor idle. It is killed and the build goes on.
#  - a write can fail with "Interrupted system call", and ninja stops (seen
#    2027-01-02). The build goes on from there.
set -u
mode=$1 dir=$2; shift 2
lost() { cat /var/log/syslog.old /var/log/syslog 2>/dev/null | grep -c 'returned error .Device/File/Resource busy'; }

if [ "$mode" = package ]; then
    for try in 1 2 3 4 5 6; do
        before=$(lost); rm -rf "$dir"
        "$@" || exit 1
        sync
        [ "$(lost)" = "$before" ] && exit 0
        echo "==> Haiku lost part of the package: packaging again"
    done
    echo "haiku-vm-guard: Haiku kept losing data; restart the VM" >&2
    exit 1
fi

number=$1; shift
hung=$dir/.build-hung
# Two minutes without any load while the build runs: a compiler hangs.
watch() {
    idle=0
    while sleep 20; do
        case $(uptime) in *"load average: 0.0"*) idle=$((idle + 1)) ;; *) idle=0 ;; esac
        [ $idle -ge 6 ] || continue
        # ps: name (cut off), team, threads, group, user
        teams=$(ps | grep -E '/develop/tools/|/bin/(c\+\+|g\+\+|gcc|cc|ld|ar|ranlib|cmake -D|cmake -E) ' | awk '{ print $(NF - 3) }')
        touch "$hung"
        echo "==> a compiler hangs: ending it (teams" $teams")"
        kill -9 $teams 2>/dev/null
        idle=0
    done
}
for try in 1 2 3 4 5 6 7 8; do
    touch "$dir/.build-start"; rm -f "$hung"; before=$(lost)
    # Before each try: a try that linked has counted one up.
    [ "$number" = - ] || echo "$number" > .build-number
    watch & watcher=$!
    "$@" 2>&1 | tee "$dir/.build-output"; rc=${PIPESTATUS[0]}
    kill $watcher 2>/dev/null; wait $watcher 2>/dev/null
    sync
    if [ "$(lost)" != "$before" ]; then
        echo "==> Haiku lost part of what this build wrote (kernel: Resource busy): building it again"
        find "$dir" -type f \( -name '*.o' -o -name '*.a' -o -name Beige \) -newer "$dir/.build-start" -delete
        continue
    fi
    [ $rc = 0 ] && exit 0
    [ -f "$hung" ] && continue
    grep -q 'Interrupted system call' "$dir/.build-output" || exit 1
    echo "==> Haiku interrupted a write: going on with the build"
done
echo "haiku-vm-guard: Haiku kept losing data or hanging; restart the VM" >&2
exit 1
