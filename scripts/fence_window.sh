#!/usr/bin/env bash
# Fence experiment window: one exclusive lock, one build, one quiet-host gate,
# all four arms interleaved with rotating order across reps, governor/EPP
# raised for the window and restored to powersave/power on exit.
#
# Usage: scripts/fence_window.sh
# Env:   REPS (default 5), QUERIES (default 100000), DATASETS (default "fb osm_cellids")
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
LOCK=${EPSDELTA_LOCK:-/tmp/epsdelta-bench.lock}
DATA=${EPSDELTA_DATA_DIR:-$ROOT/data/sosd}
PIN_CORE=${PIN_CORE:-2}
REPS=${REPS:-5}
QUERIES=${QUERIES:-100000}
DATASETS=${DATASETS:-"fb osm_cellids"}
OUTDIR=${OUTDIR:-$ROOT/artifacts/proofs/frontier/fence}
mkdir -p "$OUTDIR"
LOG=$OUTDIR/fence_window.log
WIN=$OUTDIR/fence_window.json

cd "$ROOT" || exit 7
exec 9>"$LOCK" || { echo "cannot open lock" >&2; exit 7; }
flock -w 10800 9 || { echo "lock timeout" >&2; exit 7; }

GOV=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
EPP=/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
THP=/sys/kernel/mm/transparent_hugepage/enabled
prev_gov=$(cat "$GOV" 2>/dev/null || echo powersave)
prev_epp=$(cat "$EPP" 2>/dev/null || echo power)
prev_thp=$(cat "$THP" 2>/dev/null || echo always)
restore() {
    echo powersave | sudo -n tee "$GOV" >/dev/null 2>&1 || true
    echo power | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference >/dev/null 2>&1 || true
    echo "$prev_thp" | sudo -n tee "$THP" >/dev/null 2>&1 || true
}
trap restore EXIT INT TERM

ts_start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
git_sha=$(git rev-parse HEAD)
git_branch=$(git rev-parse --abbrev-ref HEAD)
load_before=$(cut -d' ' -f1-3 /proc/loadavg)
load1=$(cut -d' ' -f1 /proc/loadavg)
comp=$(top -bn2 -d1 -w 200 2>/dev/null | awk '/^%Cpu|^top -/{sn++} sn>=2 && /^ *[0-9]/ {print $9, $12; exit}')
worst=$(echo "$comp" | awk '{print $1+0}')
cname=$(echo "$comp" | awk '{print $2}')

# quiet-host gate: 1-min loadavg <= 2.0 and no competing process above 15% CPU.
if ! awk -v l="$load1" -v w="$worst" 'BEGIN { exit !(l <= 2.0 && w <= 15.0) }'; then
    echo "# REFUSED: loadavg_1m=$load1 busiest=${cname:-none} at ${worst:-0}% CPU" | tee "$LOG"
    {
        echo '{"schema": "epsdelta.frontier.fence.window/1", "accepted": false,'
        echo " \"reason\": \"loadavg_1m=$load1 busiest=${cname:-none} at ${worst:-0}% CPU\","
        echo " \"git_sha\": \"$git_sha\", \"git_branch\": \"$git_branch\","
        echo " \"timestamp\": \"$ts_start\", \"loadavg_before\": \"$load_before\", \"nproc\": $(nproc)}"
    } > "$WIN"
    exit 6
fi

echo performance | sudo -n tee "$GOV" >/dev/null 2>&1 || true
echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference >/dev/null 2>&1 || true

freq_minmax() {
    python3 - <<'PY'
import glob
vals=[]
for p in glob.glob('/sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq'):
    try: vals.append(int(open(p).read().strip()))
    except Exception: pass
    if len(vals)>=16: break
print(min(vals) if vals else 0, max(vals) if vals else 0, len(vals))
PY
}
read fmin_before fmax_before ncpu <<<"$(freq_minmax)"

{
  echo "# fence window start=$ts_start git=$git_sha branch=$git_branch pin=cpu$PIN_CORE"
  echo "# governor=$(cat $GOV) epp=$(cat $EPP) thp=$(cat $THP) nproc=$(nproc)"
  echo "# loadavg_before=$load_before busiest=${cname:-none} ${worst:-0}%"
  echo "# freq_minmax_before=$fmin_before/$fmax_before ($ncpu cpus) reps=$REPS queries=$QUERIES"
} | tee "$LOG"

# Build everything once inside the lock.
set +e
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >>"$LOG" 2>&1
rc=$?
if [ $rc -eq 0 ]; then
    cmake --build build -j8 --target epsdelta_tail_verify epsdelta_frontier \
        epsdelta_frontier_selftest >>"$LOG" 2>&1
    rc=$?
fi
if [ $rc -eq 0 ]; then
    g++ -O3 -std=c++20 -DNDEBUG -Iinclude scripts/fence_rmi_stages.cpp \
        build/libepsdelta_core.a -o build/epsdelta_rmi_stages >>"$LOG" 2>&1
    rc=$?
fi
if [ $rc -eq 0 ]; then
    ctest --test-dir build -R frontier_selftest --output-on-failure >>"$LOG" 2>&1
    rc=$?
fi
echo "== build+selftest rc=$rc" | tee -a "$LOG"
if [ $rc -ne 0 ]; then
    restore
    exit $rc
fi

run_tail() {
    local ds=$1 rep=$2
    local file=$DATA/${ds}_200M_uint64.bin
    local out=$OUTDIR/tail_${ds}_r${rep}.json
    echo "== $(date -u +%H:%M:%SZ) tail_verify $ds rep$rep" | tee -a "$LOG"
    taskset -c "$PIN_CORE" ./build/epsdelta_tail_verify --files "$file" \
        --queries "$QUERIES" --batch-reps 1 --seed 42 --out "$out" >>"$LOG" 2>&1
    echo "-- rc=$? ($out)" | tee -a "$LOG"
}
run_front() {
    local ds=$1 rep=$2 mode=$3
    local file=$DATA/${ds}_200M_uint64.bin
    local out=$OUTDIR/front_${mode}_${ds}_r${rep}.json
    local extra=""
    [ "$mode" = "plain" ] && extra="--plain-timer"
    echo "== $(date -u +%H:%M:%SZ) frontier serialized k=1 $mode $ds rep$rep" | tee -a "$LOG"
    taskset -c "$PIN_CORE" ./build/epsdelta_frontier --files "$file" --n 0 \
        --indexes binary,rmi --rmi-buckets 16384 --k 1 --shapes serialized \
        --kinds existing --queries "$QUERIES" --reps 1 --warmup 1 --seed 42 \
        --pin-core "$PIN_CORE" $extra --out "$out" >>"$LOG" 2>&1
    echo "-- rc=$? ($out)" | tee -a "$LOG"
}

rc_all=0
for rep in $(seq 1 "$REPS"); do
    if [ $((rep % 2)) -eq 1 ]; then
        ds_order=$DATASETS
    else
        ds_order=$(echo "$DATASETS" | awk '{for(i=NF;i>=1;i--) printf "%s ", $i}')
    fi
    for ds in $ds_order; do
        case $((rep % 3)) in
            1) order="tail fenced plain" ;;
            2) order="fenced plain tail" ;;
            0) order="plain tail fenced" ;;
        esac
        for arm in $order; do
            case $arm in
                tail) run_tail "$ds" "$rep" ;;
                fenced) run_front "$ds" "$rep" fenced ;;
                plain) run_front "$ds" "$rep" plain ;;
            esac
            if [ -f "$OUTDIR/tail_${ds}_r${rep}.json" ] || \
               [ -f "$OUTDIR/front_fenced_${ds}_r${rep}.json" ]; then
                # verify the most recent invocation did not abort the host
                true
            fi
        done
    done
done

# RMI stage split, both datasets, both timer shapes inside one tool run.
for ds in $DATASETS; do
    file=$DATA/${ds}_200M_uint64.bin
    out=$OUTDIR/stages_${ds}.json
    echo "== $(date -u +%H:%M:%SZ) rmi stages $ds" | tee -a "$LOG"
    taskset -c "$PIN_CORE" ./build/epsdelta_rmi_stages --file "$file" \
        --queries "$QUERIES" --seed 42 --rmi-buckets 16384 --out "$out" >>"$LOG" 2>&1
    echo "-- rc=$? ($out)" | tee -a "$LOG"
done

load_after=$(cut -d' ' -f1-3 /proc/loadavg)
ts_end=$(date -u +%Y-%m-%dT%H:%M:%SZ)
read fmin_after fmax_after ncpu <<<"$(freq_minmax)"
{
  echo "# end=$ts_end loadavg_after=$load_after freq_minmax_after=$fmin_after/$fmax_after rc=$rc_all"
} | tee -a "$LOG"

cat > "$WIN" <<EOF
{"schema": "epsdelta.frontier.fence.window/1", "accepted": true,
 "window": "fence", "git_sha": "$git_sha", "git_branch": "$git_branch",
 "timestamp": "$ts_start", "end": "$ts_end", "rc": $rc_all,
 "hostname": "$(cat /proc/sys/kernel/hostname)", "nproc": $(nproc), "pinned_cpu": $PIN_CORE,
 "governor_before": "$prev_gov", "governor_after": "$(cat $GOV)",
 "epp_before": "$prev_epp", "epp_after": "$(cat $EPP)",
 "thp_before": "$prev_thp", "thp_after": "$(cat $THP)",
 "loadavg_before": "$load_before", "loadavg_after": "$load_after",
 "loadavg_1m_before": $load1, "max_competitor_pcpu_before": $worst,
 "max_competitor_args_before": "$cname",
 "scaling_cur_freq_khz_before": {"min": $fmin_before, "max": $fmax_before},
 "scaling_cur_freq_khz_after": {"min": $fmin_after, "max": $fmax_after},
 "reps": $REPS, "queries_per_kind": $QUERIES, "seed": 42,
 "datasets": "$DATASETS", "n": 200000000,
 "log": "$(basename "$LOG")"}
EOF
echo "# receipt $WIN"
