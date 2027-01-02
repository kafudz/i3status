#!/bin/sh
# Runs i3status for a long time and records its resource use once per interval.
# Usage: tests/soak.sh <i3status> <config> [seconds] [sample interval]
set -eu
bin=$1
conf=$2
duration=${3:-86400}
every=${4:-60}

"$bin" -c "$conf" >/dev/null 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT

echo "seconds,rss_kib,fds,threads,cpu_ticks"
elapsed=0
while [ "$elapsed" -lt "$duration" ]; do
    sleep "$every"
    elapsed=$((elapsed + every))
    kill -0 "$pid" 2>/dev/null || {
        echo "i3status exited after about $elapsed seconds" >&2
        exit 1
    }
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/$pid/status")
    threads=$(awk '/^Threads:/ {print $2}' "/proc/$pid/status")
    fds=$(ls "/proc/$pid/fd" | wc -l)
    ticks=$(awk '{print $14 + $15}' "/proc/$pid/stat")
    echo "$elapsed,$rss,$fds,$threads,$ticks"
done
