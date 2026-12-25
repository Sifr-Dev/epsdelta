#!/usr/bin/env bash
# falsify_window.sh NAME <<'EOF' ... EOF
#
# One exclusive measurement window: takes the crew flock, raises governor and
# EPP to performance, restores them from an EXIT/INT/TERM trap, runs every
# command given on stdin sequentially, and writes a window receipt with git
# SHA, ISO time, loadavg before/after, governor/EPP before/after and the
# verbatim log of every command.
#
# The window receipt goes to artifacts/proofs/frontier/falsify/windows/.
set -uo pipefail

NAME=${1:?usage: falsify_window.sh NAME < cmd-file}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LOCK=${EPSDELTA_LOCK:-/tmp/epsdelta-bench.lock}
PIN_CORE=${PIN_CORE:-2}
OUTDIR=$ROOT/artifacts/proofs/frontier/falsify/windows
mkdir -p "$OUTDIR"
LOG=$OUTDIR/${NAME}.log
JSON=$OUTDIR/${NAME}.json

exec 9>"$LOCK" || { echo "cannot open lock" >&2; exit 7; }
flock -w 10800 9 || { echo "lock timeout" >&2; exit 7; }

GOV=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
prev_gov=$(cat "$GOV" 2>/dev/null || echo powersave)
prev_epp=$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null || echo power)
restore() {
    echo "$prev_gov" | sudo -n tee "$GOV" >/dev/null 2>&1 || true
    echo "$prev_epp" | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference >/dev/null 2>&1 || true
}
trap restore EXIT INT TERM
echo performance | sudo -n tee "$GOV" >/dev/null 2>&1 || true
echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference >/dev/null 2>&1 || true

load_before=$(cut -d' ' -f1-3 /proc/loadavg)
ts_start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
git_sha=$(git -C "$ROOT" rev-parse HEAD)
git_branch=$(git -C "$ROOT" rev-parse --abbrev-ref HEAD)
freq_before=$(cat /sys/devices/system/cpu/cpu${PIN_CORE}/cpufreq/scaling_cur_freq 2>/dev/null || echo 0)
{
  echo "# window $NAME"
  echo "# git=$git_sha branch=$git_branch start=$ts_start"
  echo "# governor=$(cat $GOV 2>/dev/null) epp=$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null) pin=cpu$PIN_CORE"
  echo "# loadavg_before=$load_before nproc=$(nproc)"
  echo "# curve1_before=$(cat /sys/devices/system/cpu/cpu${PIN_CORE}/cpufreq/scaling_cur_freq 2>/dev/null || echo na)"
  echo "# top_before: $(ps -eo pcpu=,args= --sort=-pcpu | head -4 | tr '\n' '|')"
} | tee "$LOG"

rc_all=0
while IFS= read -r cmd; do
    [ -z "$cmd" ] && continue
    case "$cmd" in \#*) echo "$cmd" >>"$LOG"; continue;; esac
    echo "== $(date -u +%H:%M:%SZ) $cmd" | tee -a "$LOG"
    bash -c "taskset -c $PIN_CORE $cmd" >>"$LOG" 2>&1
    rc=$?
    echo "-- rc=$rc" | tee -a "$LOG"
    if [ $rc -ne 0 ]; then
        rc_all=$rc
        echo "!! window command failed rc=$rc; aborting window" | tee -a "$LOG"
        break
    fi
done

load_after=$(cut -d' ' -f1-3 /proc/loadavg)
ts_end=$(date -u +%Y-%m-%dT%H:%M:%SZ)
freq_after=$(cat /sys/devices/system/cpu/cpu${PIN_CORE}/cpufreq/scaling_cur_freq 2>/dev/null || echo 0)
{
  echo "# end=$ts_end loadavg_after=$load_after curve1_after=$freq_after rc=$rc_all"
} | tee -a "$LOG"

cat > "$JSON" <<EOF
{"schema": "epsdelta.falsify.window/1", "window": "$NAME",
 "git_sha": "$git_sha", "git_branch": "$git_branch",
 "start": "$ts_start", "end": "$ts_end", "rc": $rc_all,
 "pinned_cpu": $PIN_CORE,
 "governor_before": "$prev_gov", "governor_during": "performance",
 "epp_before": "$prev_epp", "epp_during": "performance",
 "loadavg_before": "$load_before", "loadavg_after": "$load_after",
 "freq_khz_before": $freq_before, "freq_khz_after": $freq_after,
 "nproc": $(nproc), "log": "$LOG"}
EOF
echo "window $NAME done rc=$rc_all -> $JSON"
exit $rc_all
