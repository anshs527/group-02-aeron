#!/usr/bin/env bash
# Open-loop workload over the real trading loop (issue #22, docs/workload.md):
# native Aeron driver, local_exchange and workload_trader over IPC.
#   steady | burst  one run; the trader's accounting must reconcile with the
#                   exchange's processed command and event counts.
#   repeat          two runs of a one-client spec on fresh exchanges; plan and
#                   response digests must match.
#   overload        the exchange is paused for 1.5 s mid-measurement; failed
#                   sends, timeouts and late responses must all be counted.
set -euo pipefail
if [[ ${1:-} != --bounded ]]; then
  exec timeout --kill-after=3s 55s bash "$0" --bounded "$@"
fi
shift
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
scenario=${2:-steady}
case "$scenario" in
  steady|burst|overload) spec="$root/tests/fixtures/workload/$scenario.txt" ;;
  repeat) spec="$root/tests/fixtures/workload/repeat.txt" ;;
  *) echo "Unknown scenario: $scenario" >&2; exit 2 ;;
esac
mkdir -p "$build/logs"
logs=$(mktemp -d "$build/logs/local-workload.XXXXXXXX")
runtime=$(mktemp -d /tmp/hft-local-workload.XXXXXXXX)
pids=()
stop_children() {
  local pid
  for pid in "${pids[@]}"; do kill -CONT "$pid" 2>/dev/null || true; kill -TERM "$pid" 2>/dev/null || true; done
  for ((i=0; i<20; ++i)); do
    local alive=0
    for pid in "${pids[@]}"; do kill -0 "$pid" 2>/dev/null && alive=1; done
    ((alive)) || break
    sleep 0.1
  done
  for pid in "${pids[@]}"; do kill -KILL "$pid" 2>/dev/null || true; done
  for pid in "${pids[@]}"; do wait "$pid" 2>/dev/null || true; done
}
cleanup() {
  local status=$?
  trap - EXIT INT TERM
  stop_children
  rm -rf -- "$runtime"
  if ((status != 0)); then tail -n 40 "$logs"/*.log >&2 || true; fi
  echo "Local workload logs: $logs"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

env -i PATH="$PATH" AERON_DIR="$runtime/aeron" AERON_THREADING_MODE=SHARED \
  AERON_DIR_DELETE_ON_START=false AERON_DIR_DELETE_ON_SHUTDOWN=false \
  AERON_IPC_TERM_BUFFER_LENGTH=65536 "$build/bin/aeronmd_s" >"$logs/driver.log" 2>&1 &
driver=$!; pids+=("$driver")
for ((i=0;i<100;++i)); do
  kill -0 "$driver" 2>/dev/null || { echo 'Driver exited during startup' >&2; exit 1; }
  [[ -s $runtime/aeron/cnc.dat ]] && break
  sleep 0.1
done
[[ -s $runtime/aeron/cnc.dat ]] || { echo 'Driver readiness timeout' >&2; exit 1; }
args=(--aeron-dir "$runtime/aeron" --startup-timeout-ms 10000 --timeout-ms 5000)
commit=$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo unknown)

value() { sed -n "s/^$2=//p" "$1"; }

# run <tag>: one exchange and one trader. Leaves $logs/<tag>-*.log and metadata.
run() {
  local tag=$1
  "$build/bin/local_exchange" "${args[@]}" >"$logs/$tag-exchange.log" 2>&1 &
  local exchange=$!; pids+=("$exchange")
  "$build/bin/workload_trader" "${args[@]}" --workload "$spec" \
    --metadata-out "$logs/$tag-metadata.txt" --commit "$commit" >"$logs/$tag-trader.log" 2>&1 &
  local trader=$!; pids+=("$trader")
  if [[ $scenario == overload ]]; then
    for ((i=0;i<100;++i)); do
      grep -q '^WORKLOAD READY' "$logs/$tag-trader.log" && break
      sleep 0.05
    done
    grep -q '^WORKLOAD READY' "$logs/$tag-trader.log" || { echo 'trader not ready' >&2; exit 1; }
    sleep 0.5
    kill -STOP "$exchange"
    echo "paused exchange at $(date +%s%N)" >"$logs/$tag-pause.log"
    sleep 1.5
    kill -CONT "$exchange"
    echo "resumed exchange at $(date +%s%N)" >>"$logs/$tag-pause.log"
  fi
  local status=0
  wait "$trader" || status=$?
  [[ $status == 0 ]] || { echo "$tag: trader status $status" >&2; exit 1; }
  kill -TERM "$exchange"
  status=0; wait "$exchange" || status=$?
  [[ $status == 0 ]] || { echo "$tag: exchange status $status (resting orders?)" >&2; exit 1; }
  # Every published command was processed and every event was received.
  local sent events
  sent=$(sed -n 's/^WORKLOAD OK sent=\([0-9]*\) .*/\1/p' "$logs/$tag-trader.log")
  events=$(sed -n 's/^WORKLOAD OK .* events=\([0-9]*\) .*/\1/p' "$logs/$tag-trader.log")
  [[ $sent =~ ^[0-9]+$ && $events =~ ^[0-9]+$ ]] || { echo "$tag: no WORKLOAD OK line" >&2; exit 1; }
  grep -qx "EXCHANGE STOP commands=$sent events=$events resting=0" "$logs/$tag-exchange.log" ||
    { echo "$tag: exchange counts differ from trader sent=$sent events=$events" >&2; exit 1; }
  local meta="$logs/$tag-metadata.txt"
  [[ $(value "$meta" invariants) == ok && $(value "$meta" result) == ok ]] ||
    { echo "$tag: metadata reports failure" >&2; exit 1; }
  [[ $(value "$meta" total.outstanding) == 0 ]] || { echo "$tag: outstanding commands" >&2; exit 1; }
}

run first
meta="$logs/first-metadata.txt"
case "$scenario" in
  steady|burst)
    # No overload expected at these rates: every command sent and answered on time.
    for key in total.sendFailed total.unsent total.timedOut; do
      [[ $(value "$meta" "$key") == 0 ]] || { echo "$key is not 0" >&2; exit 1; }
    done
    [[ $(value "$meta" measurement.scheduled) == $(value "$meta" measurement.sent) ]]
    [[ $(value "$meta" total.rejected) -gt 0 && $(value "$meta" total.fills) -gt 0 ]] ;;
  repeat)
    run second
    for key in planDigest responseDigest events total.sent total.accepted total.cancelled \
               total.rejected total.fills; do
      a=$(value "$logs/first-metadata.txt" "$key"); b=$(value "$logs/second-metadata.txt" "$key")
      [[ -n $a && $a == "$b" ]] || { echo "repeat: $key differs: $a vs $b" >&2; exit 1; }
    done
    [[ $(value "$meta" total.timedOut) == 0 && $(value "$meta" total.sendFailed) == 0 ]] ;;
  overload)
    failed=$(value "$meta" measurement.sendFailed)
    timeouts=$(value "$meta" measurement.sendTimeouts)
    timed_out=$(value "$meta" total.timedOut)
    late=$(value "$meta" total.lateResponses)
    late_sends=$(value "$meta" measurement.lateSends)
    echo "overload: sendFailed=$failed sendTimeouts=$timeouts timedOut=$timed_out lateResponses=$late lateSends=$late_sends"
    [[ $failed -gt 0 && $timeouts == "$failed" && $timed_out -gt 0 && $late -gt 0 && $late_sends -gt 0 ]] ||
      { echo 'overload was not observed in the accounting' >&2; exit 1; } ;;
esac
cat "$logs"/first-trader.log
echo "WORKLOAD SCENARIO OK $scenario"
