#!/usr/bin/env bash
# cause_window.sh NAME <<'EOF' ... commands ... EOF
#
# One exclusive measurement window for the cause thread. Takes the crew flock,
# refuses to start unless the 1-minute loadavg is <= 2.0 and no competitor is
# above 15% CPU, raises governor and EPP to performance, and restores both from
# an EXIT/INT/TERM trap so an abort still restores. Every timed command is
# pinned to cpu 2 (whose SMT sibling is cpu 3). Writes a window receipt with git
# SHA, ISO times, loadavg, governor/EPP before/during/after, THP setting and the
# verbatim log. Receipts go to artifacts/proofs/frontier/cause/windows/.
set -uo pipefail

NAME=${1:?usage: cause_window.sh NAME < cmd-file}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LOCK=${EPSDELTA_LOCK:-/tmp/epsdelta-bench.lock}
PIN_CORE=${PIN_CORE:-2}
OUTDIR=$ROOT/artifacts/proofs/frontier/cause/windows
mkdir -p "$OUTDIR"
LOG=$OUTDIR/${NAME}.log
JSON=$OUTDIR/${NAME}.json

exec 9>"$LOCK" || { echo "cannot open lock" >&2; exit 7; }
flock -w 10800 9 || { echo "lock timeout" >&2; exit 7; }

GOV=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
THP=/sys/kernel/mm/transparent_hugepage/enabled
prev_gov=$(cat "$GOV" 2>/dev/null || echo powersave)
prev_epp=$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null || echo power)
prev_thp=$(cat "$THP" 2>/dev/null || echo always)
restore() {
    echo "$prev_gov" | sudo -n tee "$GOV" >/dev/null 2>&1 || true
    echo "$prev_epp" | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference >/dev/null 2>&1 || true
    echo "$prev_thp" | sudo -n tee "$THP" >/dev/null 2>&1 || true
}
trap restore EXIT INT TERM

# quiet-host gate. `ps pcpu` is a lifetime average, so a process that just
# burst once reads as 100 forever; top's second refresh gives true instantaneous
# percentage. Require the sustained competitor (2nd sample) to be under 15.
load1=$(cut -d' ' -f1 /proc/loadavg)
if awk "BEGIN{exit !($load1 > 2.0)}"; then
    echo "GATE: loadavg $load1 > 2.0, refusing to time" >&2; exit 8
fi
comp=$(top -bn2 -d1 -w 200 2>/dev/null | awk '/^%Cpu|^top -/{sn++} sn>=2 && /^ *[0-9]/ {print $9, $12; exit}')
worst=$(echo "$comp" | awk '{print $1+0}')
cname=$(echo "$comp" | awk '{print $2}')
if awk "BEGIN{exit !(${worst:-0} > 15.0)}"; then
    echo "GATE: competitor ${cname} at ${worst}% CPU > 15%, refusing to time" >&2; exit 8
fi
echo "# gate ok: loadavg $load1, worst competitor ${cname:-none} at ${worst:-0}% CPU"

echo performance | sudo -n tee "$GOV" >/dev/null 2>&1 || true
echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference >/dev/null 2>&1 || true

load_before=$(cut -d' ' -f1-3 /proc/loadavg)
ts_start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
git_sha=$(git -C "$ROOT" rev-parse HEAD)
git_branch=$(git -C "$ROOT" rev-parse --abbrev-ref HEAD)
freq_before=$(cat /sys/devices/system/cpu/cpu${PIN_CORE}/cpufreq/scaling_cur_freq 2>/dev/null || echo 0)
sib_before=$(awk '/^cpu3 /{t=0;for(i=2;i<=NF;i++)t+=$i;print t, $5+$6}' /proc/stat)
{
  echo "# window $NAME"
  echo "# git=$git_sha branch=$git_branch start=$ts_start"
  echo "# governor=$(cat $GOV 2>/dev/null) epp=$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference 2>/dev/null) pin=cpu$PIN_CORE"
  echo "# thp=$(cat $THP 2>/dev/null)  loadavg_before=$load_before nproc=$(nproc)"
  echo "# freq_before=$freq_before  curve1_before=$(cat /sys/devices/system/cpu/cpu${PIN_CORE}/cpufreq/scaling_cur_freq 2>/dev/null || echo na)"
  echo "# top_before: $(ps -eo pcpu=,comm= --sort=-pcpu | head -4 | tr '\n' '|')"
} | tee "$LOG"

rc_all=0
while IFS= read -r cmd; do
    [ -z "$cmd" ] && continue
    case "$cmd" in \#*) echo "$cmd" >>"$LOG"; continue;; esac
    echo "== $(date -u +%H:%M:%SZ) $cmd" | tee -a "$LOG"
    taskset -c "$PIN_CORE" bash -c "$cmd" >>"$LOG" 2>&1
    rc=$?
    echo "-- rc=$rc" | tee -a "$LOG"
    if [ $rc -ne 0 ]; then rc_all=$rc; echo "!! aborting window rc=$rc" | tee -a "$LOG"; break; fi
done

load_after=$(cut -d' ' -f1-3 /proc/loadavg)
ts_end=$(date -u +%Y-%m-%dT%H:%M:%SZ)
freq_after=$(cat /sys/devices/system/cpu/cpu${PIN_CORE}/cpufreq/scaling_cur_freq 2>/dev/null || echo 0)
sib_after=$(awk '/^cpu3 /{t=0;for(i=2;i<=NF;i++)t+=$i;print t, $5+$6}' /proc/stat)
{
  echo "# end=$ts_end loadavg_after=$load_after freq_after=$freq_after rc=$rc_all"
} | tee -a "$LOG"

cat > "$JSON" <<EOF
{"schema": "epsdelta.frontier.cause.window/1", "window": "$NAME",
 "git_sha": "$git_sha", "git_branch": "$git_branch",
 "start": "$ts_start", "end": "$ts_end", "rc": $rc_all, "pinned_cpu": $PIN_CORE,
 "governor_before": "$prev_gov", "governor_during": "$(cat $GOV)",
 "epp_before": "$prev_epp", "epp_during": "$(cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference)",
 "thp_before": "$prev_thp", "thp_during": "$(cat $THP)",
 "loadavg_before": "$load_before", "loadavg_after": "$load_after",
 "freq_khz_before": $freq_before, "freq_khz_after": $freq_after,
 "smt_sibling_cpu": 3, "smt_sibling_before": "$sib_before", "smt_sibling_after": "$sib_after",
 "log": "$(basename "$LOG")"}
EOF
echo "# receipt $JSON"
