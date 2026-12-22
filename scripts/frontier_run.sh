#!/usr/bin/env bash
# Run one epsdelta frontier measurement window.
#
#   scripts/frontier_run.sh ./build/epsdelta_frontier <args...>
#
# 1. Holds the exclusive crew measurement lock (fd 9) for the whole window.
# 2. Raises the cpufreq governor to `performance` and the EPP hint to
#    `performance` on every CPU, remembering the previous values.
# 3. Restores governor and EPP from an EXIT/INT/TERM trap, so an abort leaves
#    the host on powersave/power.
# 4. Pins the measured process to one core (default 2, override with PIN_CORE).
set -uo pipefail

LOCK=/home/sifr/.capy/work/epsdelta-bench.lock
PIN_CORE=${PIN_CORE:-2}

if [ "$#" -eq 0 ]; then
    echo "usage: $0 <command> [args...]" >&2
    exit 2
fi

exec 9>"$LOCK" || { echo "cannot open lock $LOCK" >&2; exit 7; }
flock -w 10800 9 || { echo "timed out waiting for $LOCK" >&2; exit 7; }

GOV_FILE=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
prev_gov=$(cat "$GOV_FILE" 2>/dev/null || echo powersave)
epp_files=(/sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference)
declare -A prev_epp
for f in "${epp_files[@]}"; do
    prev_epp["$f"]=$(cat "$f" 2>/dev/null || echo power)
done

set_gov() {
    echo "$1" | sudo -n tee "$GOV_FILE" >/dev/null 2>&1 || true
}
set_epp() {
    local f
    for f in "${epp_files[@]}"; do
        echo "$1" | sudo -n tee "$f" >/dev/null 2>&1 || true
    done
}

restore() {
    set_gov "$prev_gov"
    local f
    for f in "${!prev_epp[@]}"; do
        echo "${prev_epp[$f]}" | sudo -n tee "$f" >/dev/null 2>&1 || true
    done
}
trap restore EXIT INT TERM

set_gov performance
set_epp performance

echo "window: governor=$(cat "$GOV_FILE" 2>/dev/null) epp=$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null) pin=cpu$PIN_CORE loadavg=$(cut -d' ' -f1-3 /proc/loadavg)" >&2

taskset -c "$PIN_CORE" "$@"
rc=$?
exit "$rc"
