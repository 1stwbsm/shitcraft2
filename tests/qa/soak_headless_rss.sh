#!/usr/bin/env bash
# soak_headless_rss.sh — Headless soak: runs shitcraft2 for N ticks unthrottled, samples
# VmRSS from /proc/<pid>/status, and fails if memory does not plateau.
#
# Owner: qa-tester (tests/qa/). Linux only (/proc). Thread-safety: n/a.
# Usage: soak_headless_rss.sh <shitcraft2> <scratch-dir> [ticks=36000] [max_growth_kib=2048] [--realtime]
# Optimised builds run 36000 unthrottled ticks in ~0.2 s, too short to sample: the ctest uses
# 360000 ticks (100 sim-minutes). --realtime drops --unthrottled (36000 ticks = 10 wall-minutes).
# Plateau rule: RSS at the end minus RSS at 25% of the run must be <= max_growth_kib.
# The first 25% is warm-up (allocator pools, page faults of chunk slabs, ASan shadow).
set -u
BIN=$1; DIR=$2; TICKS=${3:-36000}; MAXG=${4:-2048}; MODE=--unthrottled
[ "${5:-}" = "--realtime" ] && MODE=""
mkdir -p "$DIR"
SAMPLES="$DIR/rss_samples.txt"; : > "$SAMPLES"
TIMEV=""
[ -x /usr/bin/time ] && TIMEV="/usr/bin/time -v -o $DIR/time_v.txt"
$TIMEV "$BIN" --headless --ticks "$TICKS" $MODE --user-dir "$DIR/user" > "$DIR/stdout.txt" 2>&1 &
PID=$!
# with /usr/bin/time (when installed) the child of interest is the engine; find it
sleep 0.05
EPID=$(pgrep -P "$PID" -x shitcraft2 || echo "$PID")
T0=$(date +%s.%N)
while kill -0 "$EPID" 2>/dev/null; do
  R=$(awk '/^VmRSS:/{r=$2}/^VmHWM:/{h=$2}END{if(r)print r, h}' /proc/"$EPID"/status 2>/dev/null)
  [ -n "$R" ] && echo "$(date +%s.%N) $R" >> "$SAMPLES"
  sleep 0.005
done
wait "$PID"; RC=$?
N=$(wc -l < "$SAMPLES")
echo "exit code $RC, $N RSS samples"
grep -E "summary|LEAK|ERROR" "$DIR/stdout.txt" "$DIR"/user/logs/*.log 2>/dev/null | grep -E "sim ticks|entities|LEAK|ERROR" | head -5
[ -f "$DIR/time_v.txt" ] && grep -E "Maximum resident|Elapsed" "$DIR/time_v.txt"
if [ "$RC" -ne 0 ] || [ "$N" -lt 8 ]; then echo "FAIL: rc=$RC samples=$N"; exit 1; fi
q() { awk -v f="$1" -v n="$N" 'NR==int(n*f) || (f==1 && NR==n){print $2; exit}' "$SAMPLES"; }
R10=$(q 0.10); R25=$(q 0.25); R50=$(q 0.50); R75=$(q 0.75); REND=$(tail -1 "$SAMPLES" | awk '{print $2}')
RMAX=$(awk 'm<$3{m=$3}END{print m}' "$SAMPLES")
G=$((REND - R25))
echo "RSS KiB: 10%=$R10 25%=$R25 50%=$R50 75%=$R75 end=$REND VmHWM=$RMAX growth(25%->end)=$G KiB (limit $MAXG)"
if [ "$G" -gt "$MAXG" ]; then echo "FAIL: RSS grew $G KiB after warm-up"; exit 1; fi
echo "PASS: RSS plateaued"
