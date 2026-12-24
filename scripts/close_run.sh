#!/usr/bin/env bash
# close_run.sh NAME PAYLOAD [attempts]
#
# Run one measurement window for the close-out thread.
#
#   PAYLOAD   a one-line shell command, the measurement itself
#   attempts  how many windows to try (default 8)
#
# Every window goes through scripts/cause_window.sh, which holds the crew
# measurement lock, raises governor and EPP to performance, pins the timed code
# to cpu2 and restores governor and EPP from an EXIT/INT/TERM trap.
#
# Gate policy, per the Captain's ruling of 2026-12-23:
#   attempts 1 and 2 run the unchanged crew rule (1-min loadavg <= 2.0);
#   attempt 3 and 4 the recorded deviation (loadavg <= 3.5); attempt 5 and later
#   the second recorded loosening, core_pair_only (no loadavg condition, the
#   core pair still checked on every sample). The mode, the rule text, every
#   waiting sample and the foreign processes go into the measurement receipt by
#   scripts/close_window_payload.py, and the receipt names the mode rather than
#   pretending the host was quiet.
#
# A window counts as done only when its receipt exists and its rc field is 0;
# cause_window.sh itself always exits 0 because it ends with an echo.
set -uo pipefail

NAME=${1:?usage: close_run.sh NAME PAYLOAD [attempts]}
PAYLOAD=${2:?usage: close_run.sh NAME PAYLOAD [attempts]}
ATTEMPTS=${3:-8}
GATE_TIMEOUT=${GATE_TIMEOUT:-1800}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLOSE=$ROOT/artifacts/proofs/frontier/close
mkdir -p "$CLOSE"

case "$NAME" in
    *rmi*) RECEIPT=$CLOSE/$NAME.json ;;
    *)     RECEIPT=$CLOSE/$NAME.json ;;
esac
RECEIPT_REL=artifacts/proofs/frontier/close/$NAME.json
PAYLOAD_CMD=$(tr '\n' ' ' <"$PAYLOAD")

prewait() {
    local limit=$1 start now load1 comp pct cname
    start=$(date +%s)
    while true; do
        load1=$(cut -d' ' -f1 /proc/loadavg)
        comp=$(top -bn2 -d1 -w 200 2>/dev/null |
               awk '/^%Cpu/{sn++} sn>=2 && /^ *[0-9]/ {print $9, $12; exit}')
        pct=${comp%% *}; cname=${comp##* }
        if awk "BEGIN{exit !($limit >= 100.0)}"; then
            echo "=== prewait skipped: core_pair_only, the in-window gate decides"
            return 0
        fi
        if awk "BEGIN{exit !($load1 <= $limit && ${pct:-0} <= 15.0)}"; then
            echo "=== prewait ok: loadavg=$load1 busiest=${cname:-none} at ${pct:-0}% (limit $limit)"
            return 0
        fi
        echo "=== prewait: loadavg=$load1 busiest=${cname} at ${pct}% (limit $limit)"
        now=$(date +%s)
        [ $((now - start)) -ge "$GATE_TIMEOUT" ] && return 1
        sleep 10
    done
}

for a in $(seq 1 "$ATTEMPTS"); do
    if [ -n "${MODE_FORCE:-}" ]; then MODE=$MODE_FORCE
        case "$MODE" in strict) LIMIT=2.0;; deviation) LIMIT=3.5;; *) LIMIT=100.0;; esac
    elif [ "$a" -le 2 ]; then MODE=strict; LIMIT=2.0
    elif [ "$a" -le 4 ]; then MODE=deviation; LIMIT=3.5
    else MODE=core_pair_only; LIMIT=100.0; fi
    prewait "$LIMIT" || { echo "=== prewait timed out for attempt $a"; continue; }
    TMP=$(mktemp)
    {
        echo "taskset -c 0 scripts/close_window_payload.py --name $NAME --mode $MODE --attempt $a --attempts-planned $ATTEMPTS --need 12 --gate-timeout $GATE_TIMEOUT --receipt $ROOT/$RECEIPT_REL --sample-out $ROOT/artifacts/proofs/frontier/close/gate_$NAME.json -- bash -c '$PAYLOAD_CMD'"
    } >"$TMP"
    echo "=== $NAME attempt $a/$ATTEMPTS mode=$MODE $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    "$ROOT/scripts/close_window.sh" "$NAME" <"$TMP"
    rm -f "$TMP"
    wrc=$(sed -n 's/.*"rc": \([0-9-]*\).*/\1/p' \
          "$ROOT/artifacts/proofs/frontier/close/windows/$NAME.json" 2>/dev/null | head -1)
    rrc=$(python3 - "$ROOT/$RECEIPT" "$ROOT/artifacts/proofs/frontier/close/gate_$NAME.json" <<'EOF'
import json,sys
for p in sys.argv[1:]:
    try:
        d=json.load(open(p))
        v=d.get("gate",{}).get("measurement_rc")
        if v is None and "accepted" in d:
            v=d.get("measurement_rc")
        if v is not None:
            print(v)
            raise SystemExit
    except SystemExit:
        raise
    except Exception:
        pass
print("none")
EOF
)
    echo "=== $NAME attempt $a window_rc=${wrc:-none} measurement_rc=${rrc:-none}"
    if [ "${wrc:-1}" = "0" ] && [ "${rrc:-1}" != "none" ] && [ "${rrc:-1}" != "False" ] && [ "${rrc:-1}" != "1" ]; then
        echo "=== $NAME done on attempt $a (mode $MODE)"
        exit 0
    fi
done
echo "=== $NAME gave up after $ATTEMPTS attempts" >&2
exit 1
