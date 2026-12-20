#!/usr/bin/env bash
# Local live viewing over the exchange's opt-in event tap (issue #72,
# docs/operations/live-replay.md): native Aeron driver, local_exchange --event-tap, the
# scripted or workload trader, event_tap_reader and scripts/replay_live.py.
#   acceptance      the partial-fill-then-cancel run, read from the tap, matches
#                   the fixture: order, fields, resting counts, a closed status.
#   stalled-reader  a reader stopped (SIGSTOP) during a workload on a 16-record
#                   tap: the exchange finishes normally; the resumed reader
#                   reports what it missed as gaps and accounts for every record.
#   live-relay      reader | relay; two exchange runs on one tap path (restart);
#                   a browser-style SSE client disconnects and resumes without
#                   duplicates, a resume past the bounded buffer reports a relay
#                   gap, the recording equals the stream and the fixture; then
#                   the relay is killed and a third run still completes.
#   capture [OUT]   issue #70 (docs/operations/replay-demo.md): the acceptance run packaged
#                   as a verified recording (scripts/replay_package.py), OUT.jsonl
#                   plus OUT.js for the viewer; default under the log directory.
#                   Without OUT, also checks that it shows the same run as the
#                   bundled viewer/recordings/partial_fill_then_cancel.jsonl.
set -euo pipefail
if [[ ${1:-} != --bounded ]]; then
  exec timeout --kill-after=3s 80s bash "$0" --bounded "$@"
fi
shift
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
scenario=${2:-acceptance}
out=${3:-}
case "$scenario" in acceptance|stalled-reader|live-relay|capture) ;; *) echo "Unknown scenario: $scenario" >&2; exit 2 ;; esac
check=(python3 -I "$root/tests/replay_live_check.py")
fixture="$root/tests/fixtures/acceptance/partial_fill_then_cancel.txt"
mkdir -p "$build/logs"
logs=$(mktemp -d "$build/logs/event-tap.XXXXXXXX")
runtime=$(mktemp -d /tmp/hft-event-tap.XXXXXXXX)
tap_dir=$(mktemp -d /dev/shm/hft-event-tap.XXXXXXXX)
tap="$tap_dir/exchange.tap"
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
  rm -rf -- "$runtime" "$tap_dir"
  if ((status != 0)); then tail -n 40 "$logs"/* >&2 || true; fi
  echo "Event tap logs: $logs"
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

# wait_for <seconds> <description> <command...>: polls until the command succeeds.
wait_for() {
  local seconds=$1 what=$2; shift 2
  for ((i=0; i<seconds*20; ++i)); do "$@" && return 0; sleep 0.05; done
  echo "timeout waiting for $what" >&2; exit 1
}

# stop_exchange <pid> <log>: SIGTERM, then expect a clean exit with an empty book.
stop_exchange() {
  kill -TERM "$1"
  local status=0; wait "$1" || status=$?
  [[ $status == 0 ]] || { echo "exchange status $status ($2)" >&2; exit 1; }
}

# acceptance_run <tag> [exchange args...]: one fixture run with the tap on.
acceptance_run() {
  local tag=$1; shift
  "$build/bin/local_exchange" "${args[@]}" --fixture "$fixture" --event-tap "$tap" "$@" \
    >"$logs/$tag-exchange.log" 2>&1 &
  local exchange=$!; pids+=("$exchange")
  local status=0
  "$build/bin/scripted_trader" "${args[@]}" --fixture "$fixture" >"$logs/$tag-trader.log" 2>&1 || status=$?
  [[ $status == 0 ]] || { echo "$tag: trader status $status" >&2; exit 1; }
  stop_exchange "$exchange" "$logs/$tag-exchange.log"
  grep -q "^EXCHANGE EVENT TAP path=$tap capacity=" "$logs/$tag-exchange.log"
  grep -qx 'EXCHANGE STOP commands=3 events=5 resting=0' "$logs/$tag-exchange.log"
  grep -qx 'EXCHANGE BOOK OK steps=3' "$logs/$tag-exchange.log"
  grep -qx 'TRADER OK commands=3 events=5' "$logs/$tag-trader.log"
}

case "$scenario" in
acceptance)
  acceptance_run run
  # Read the finished run from the file: the stored-replay path.
  "$build/bin/event_tap_reader" --tap "$tap" >"$logs/capture.jsonl"
  "${check[@]}" acceptance "$fixture" "$logs/capture.jsonl"
  ;;
capture)
  acceptance_run run
  "$build/bin/event_tap_reader" --tap "$tap" >"$logs/capture.jsonl"
  bundled="$root/viewer/recordings/partial_fill_then_cancel.jsonl"
  recording=${out:-$logs/partial_fill_then_cancel.jsonl}
  [[ $recording == *.jsonl ]] || { echo "capture output must end in .jsonl: $recording" >&2; exit 2; }
  package=(python3 -I "$root/scripts/replay_package.py")
  "${package[@]}" package --fixture "$fixture" --capture "$logs/capture.jsonl" \
    --exchange-log "$logs/run-exchange.log" --trader-log "$logs/run-trader.log" \
    --out "$recording" --js "${recording%.jsonl}.js" --source-root "$root" --build "$build" \
    --command "scripts/event_tap.sh ${build#"$root"/} capture${out:+ ${out#"$root"/}}"
  "${package[@]}" verify "$recording" --fixture "$fixture" --js "${recording%.jsonl}.js"
  if [[ -z $out ]]; then "${package[@]}" compare "$bundled" "$recording"; fi
  ;;
stalled-reader)
  "$build/bin/event_tap_reader" --tap "$tap" --follow --open-timeout-ms 20000 \
    >"$logs/capture.jsonl" 2>"$logs/reader.err" &
  reader=$!; pids+=("$reader")
  "$build/bin/local_exchange" "${args[@]}" --event-tap "$tap" --event-tap-capacity 16 \
    >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
  wait_for 10 'reader open' grep -q '"state":"open"' "$logs/capture.jsonl"
  kill -STOP "$reader"
  status=0
  "$build/bin/workload_trader" "${args[@]}" --workload "$root/tests/fixtures/workload/steady.txt" \
    >"$logs/trader.log" 2>&1 || status=$?
  [[ $status == 0 ]] || { echo "trader status $status with a stopped reader" >&2; exit 1; }
  stop_exchange "$exchange" "$logs/exchange.log"
  read -r commands events < <(sed -n 's/^EXCHANGE STOP commands=\([0-9]*\) events=\([0-9]*\) resting=0$/\1 \2/p' "$logs/exchange.log")
  [[ $commands =~ ^[0-9]+$ && $commands -gt 100 ]] || { echo 'no EXCHANGE STOP line' >&2; exit 1; }
  sent=$(sed -n 's/^WORKLOAD OK sent=\([0-9]*\) .*/\1/p' "$logs/trader.log")
  [[ $sent == "$commands" ]] || { echo "trader sent=$sent exchange commands=$commands" >&2; exit 1; }
  # Still stopped: everything the exchange did happened without the reader.
  [[ $(awk '{print $3}' "/proc/$reader/stat") == T ]] || { echo 'reader was not stopped' >&2; exit 1; }
  kill -CONT "$reader"
  wait_for 10 'reader closed status' grep -q '"state":"closed"' "$logs/capture.jsonl"
  kill -TERM "$reader"; wait "$reader" || true
  "${check[@]}" accounting "$logs/capture.jsonl" --total $((commands + events)) --expect-gap
  ;;
live-relay)
  mkfifo "$runtime/stream"
  "$build/bin/event_tap_reader" --tap "$tap" --follow --open-timeout-ms 30000 \
    >"$runtime/stream" 2>"$logs/reader.err" &
  reader=$!; pids+=("$reader")
  python3 -I "$root/scripts/replay_live.py" --port 0 --buffer 12 --heartbeat-ms 200 \
    --record "$logs/recorded.jsonl" <"$runtime/stream" >"$logs/relay.log" 2>"$logs/relay.err" &
  relay=$!; pids+=("$relay")
  wait_for 10 'relay ready' grep -q '^RELAY READY' "$logs/relay.log"
  port=$(sed -n 's|^RELAY READY url=http://127.0.0.1:\([0-9]*\)/$|\1|p' "$logs/relay.log")
  [[ $port =~ ^[0-9]+$ ]] || { echo 'no relay port' >&2; exit 1; }
  curl -fsS "http://127.0.0.1:$port/" | grep -q '<title>Exchange replay viewer</title>'

  acceptance_run run1
  last_a=$("${check[@]}" sse 127.0.0.1 "$port" "$logs/a.tsv" --until-closed 1)
  acceptance_run run2 # a restarted exchange on the same tap path
  last_b=$("${check[@]}" sse 127.0.0.1 "$port" "$logs/b.tsv" --last-id "$last_a" --until-closed 1)
  # The resumed connection continues at the next id: nothing repeated, nothing lost.
  [[ $(head -n 1 "$logs/b.tsv" | cut -f1) == $((last_a + 1)) ]] ||
    { echo "resume after id $last_a started at $(head -n 1 "$logs/b.tsv" | cut -f1)" >&2; exit 1; }
  cat "$logs/a.tsv" "$logs/b.tsv" >"$logs/streamed.tsv"
  "${check[@]}" same "$logs/streamed.tsv" "$logs/recorded.jsonl"
  "${check[@]}" acceptance "$fixture" "$logs/recorded.jsonl" --runs 2
  # Resuming from the start exceeds the 12-line relay buffer: a visible relay gap.
  "${check[@]}" sse 127.0.0.1 "$port" "$logs/c.tsv" --until-closed 1 >/dev/null
  head -n 1 "$logs/c.tsv" | cut -f2 | grep -qx \
    "{\"type\":\"gap\",\"source\":\"relay\",\"fromId\":1,\"toId\":$((last_b - 12)),\"missed\":$((last_b - 12))}"

  # Stream failure cannot block the exchange: kill the relay, then trade again.
  kill -KILL "$relay"; wait "$relay" 2>/dev/null || true
  acceptance_run run3
  wait_for 10 'reader exit after its consumer died' bash -c "! kill -0 $reader 2>/dev/null"
  status=0; wait "$reader" || status=$?
  [[ $status == 1 ]] || { echo "reader status $status after a closed pipe" >&2; exit 1; }
  ;;
esac
echo "EVENT TAP OK scenario=$scenario"
