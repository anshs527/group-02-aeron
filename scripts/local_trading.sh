#!/usr/bin/env bash
set -euo pipefail
if [[ ${1:-} != --bounded ]]; then
  exec timeout --kill-after=3s 45s bash "$0" --bounded "$@"
fi
shift
test_metrics=false
if [[ ${1:-} == --test-metrics ]]; then
  test_metrics=true
  shift
fi
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
scenario=${2:-happy}
transport=${3:-ipc}
case "$transport:$scenario" in
  ipc:*|udp:happy|udp:no-peer|udp:disconnect-after-command|udp:slow-consumer|udp:stalled-consumer) ;;
  *) echo "Unsupported transport/scenario: $transport/$scenario" >&2; exit 2 ;;
esac
case "$scenario" in happy|replace|no-driver|no-peer|wrong-response|missing-response|session-closed|identity-reject|invalid-command|peer-exit|duplicate-response|misrouted-response|wrong-book|exchange-crash|disconnect-after-command|duplicate-command|restart|slow-consumer|stalled-consumer) ;; *) echo "Unknown scenario: $scenario" >&2; exit 2;; esac
mkdir -p "$build/logs"
logs=$(mktemp -d "$build/logs/local-trading.XXXXXXXX")
runtime=$(mktemp -d /tmp/hft-local-trading.XXXXXXXX)
# Only integration checks own a directory and inject metrics failures.
test_metrics_dir=
if [[ $test_metrics == true ]]; then
  test_metrics_dir=$(mktemp -d /dev/shm/hft-metrics.XXXXXXXX)
  export HFT_METRICS_DIR="$test_metrics_dir"
  if [[ $scenario == identity-reject ]]; then
    export HFT_METRICS_DIR="$test_metrics_dir/missing"
  fi
# Keep one private tmpfs metrics directory across the simulated process restart.
metrics_dir=$(mktemp -d /dev/shm/hft-metrics.XXXXXXXX)
export HFT_METRICS_DIR="$metrics_dir"
if [[ $scenario == identity-reject ]]; then
  # Fail metrics initialization in both processes while the trading oracle runs.
  export HFT_METRICS_DIR="$metrics_dir/missing"
fi
pids=()
stop_children() {
  local pid
  for pid in "${pids[@]}"; do kill -TERM "$pid" 2>/dev/null || true; done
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
  if [[ -n $test_metrics_dir ]]; then rm -rf -- "$test_metrics_dir"; fi
  rm -rf -- "$runtime" "$metrics_dir"
  if ((status != 0)); then cat "$logs"/*.log >&2 || true; fi
  echo "Local trading logs: $logs"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
start_driver() {
  local directory=$1 log=$2
  local -a udp_env=()
  if [[ $transport == udp ]]; then
    udp_env=(AERON_SPIES_SIMULATE_CONNECTION=false AERON_TERM_BUFFER_LENGTH=65536
             AERON_RCV_INITIAL_WINDOW_LENGTH=16384)
  fi
  env -i PATH="$PATH" AERON_DIR="$directory" AERON_THREADING_MODE=SHARED \
    AERON_DIR_DELETE_ON_START=false AERON_DIR_DELETE_ON_SHUTDOWN=false \
    "${udp_env[@]}" \
    AERON_IPC_TERM_BUFFER_LENGTH=65536 "$build/bin/aeronmd_s" >"$log" 2>&1 &
  driver=$!; pids+=("$driver")
  for ((i=0;i<100;++i)); do
    kill -0 "$driver" 2>/dev/null || { echo 'Driver exited during startup' >&2; exit 1; }
    [[ -s $directory/cnc.dat ]] && break
    sleep 0.1
  done
  [[ -s $directory/cnc.dat ]] || { echo 'Driver readiness timeout' >&2; exit 1; }
}
channels=()
trader_dir="$runtime/aeron"
if [[ $transport == udp ]]; then
  # Serialize port selection and use across presets of this checkout.
  exec 9<"$root"
  flock -x -w 20 9
  ports=$(python3 - <<'PY'
import socket

sockets = [socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(4)]
for sock in sockets:
    sock.bind(("127.0.0.1", 0))
print(*(sock.getsockname()[1] for sock in sockets))
PY
)
  read -r a_command a_event b_command b_event <<<"$ports"
  channels=(
    --a-command-channel "aeron:udp?endpoint=127.0.0.1:$a_command|interface=127.0.0.1"
    --a-event-channel "aeron:udp?endpoint=127.0.0.1:$a_event|interface=127.0.0.1"
    --b-command-channel "aeron:udp?endpoint=127.0.0.1:$b_command|interface=127.0.0.1"
    --b-event-channel "aeron:udp?endpoint=127.0.0.1:$b_event|interface=127.0.0.1"
  )
  printf '%s\n' "${channels[@]}" >"$logs/channels.log"
  trader_dir="$runtime/trader-aeron"
  if [[ $scenario != no-peer ]]; then start_driver "$trader_dir" "$logs/trader-driver.log"; fi
fi
if [[ $scenario != no-driver ]]; then start_driver "$runtime/aeron" "$logs/driver.log"; fi
args=(--aeron-dir "$runtime/aeron" --a-command 2001 --a-event 2002 --b-command 2003 --b-event 2004 --startup-timeout-ms 10000 --timeout-ms 5000 "${channels[@]}")
if [[ $scenario == no-driver || $scenario == no-peer ]]; then
  args=(--aeron-dir "$runtime/aeron" --startup-timeout-ms 1000 --timeout-ms 1000 "${channels[@]}")
  status=0
  "$build/bin/local_exchange" "${args[@]}" >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
  wait "$exchange" || status=$?
  [[ $status == 1 ]] || exit 1
  grep -q '^EXCHANGE FAILED:' "$logs/exchange.log"
  if [[ $transport == udp ]]; then
    grep -qx 'EXCHANGE FAILED: startup timeout waiting for both client routes' "$logs/exchange.log"
  else
    grep -Eq 'startup timeout|driver|Driver|cnc|CnC' "$logs/exchange.log"
  fi
  exit 0
fi
fixture="$root/tests/fixtures/acceptance/partial_fill_then_cancel.txt"
if [[ $scenario == replace ]]; then
  # Issue #38: replace priority, a crossing replace with a partial fill, replace
  # rejects and reducing to the filled quantity, checked by both processes.
  fixture="$root/tests/fixtures/acceptance/replace_priority_and_fills.txt"
fi
exchange_fixture=$fixture
if [[ $scenario == wrong-book ]]; then
  # The exchange checks a copy whose step-2 book leaves 5 instead of 6; the trader keeps
  # the real fixture. Exactly one line must change, or the scenario setup is broken.
  exchange_fixture="$runtime/wrong-book.txt"
  sed '/^resting: /s/ leavesQuantity=6$/ leavesQuantity=5/' "$fixture" >"$exchange_fixture"
  changed=$(diff "$fixture" "$exchange_fixture" | grep -c '^>' || true)
  [[ $changed == 1 ]] || { echo "wrong-book setup changed $changed lines, expected 1" >&2; exit 1; }
fi
if [[ $scenario == restart ]]; then
  "$build/bin/local_exchange" "${args[@]}" >"$logs/before-exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
  "$build/bin/local_trading_peer" before-restart --aeron-dir "$runtime/aeron" >"$logs/before-trader.log" 2>&1 &
  before_trader=$!; pids+=("$before_trader")
  wait "$before_trader"
  kill -TERM "$exchange"
  status=0; wait "$exchange" || status=$?
  [[ $status == 1 ]]
  grep -qx 'EXCHANGE STOP commands=1 events=1 resting=1' "$logs/before-exchange.log"
  kill -TERM "$driver"
  status=0; wait "$driver" || status=$?
  [[ $status == 15 ]]
  grep -qx "Shutting down driver..." "$logs/driver.log"
  pids=()
  start_driver "$runtime/restarted" "$logs/restarted-driver.log"
  args[1]="$runtime/restarted"
  trader_dir="$runtime/restarted"
fi
if [[ $scenario == missing-response || $scenario == duplicate-response || $scenario == misrouted-response || $scenario == disconnect-after-command ]]; then
  "$build/bin/local_trading_peer" "$scenario" "${args[@]}" >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
  args=(--aeron-dir "$runtime/aeron" --timeout-ms 1000 "${channels[@]}")
else
  exchange_args=("${args[@]}")
  if [[ $scenario == happy || $scenario == replace || $scenario == wrong-book || $scenario == exchange-crash ]]; then
    exchange_args+=(--fixture "$exchange_fixture")
  fi
  exchange_env=()
  if [[ $scenario == slow-consumer ]]; then
    exchange_env=(env HFT_TEST_TRACE_EVENT_BACKPRESSURE=1)
  fi
  "${exchange_env[@]}" "$build/bin/local_exchange" "${exchange_args[@]}" >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
fi
args[1]="$trader_dir"
if [[ $scenario == wrong-response ]]; then
  sed 's/fillPriceTicks=100/fillPriceTicks=99/g' "$fixture" >"$runtime/wrong.txt"
  fixture="$runtime/wrong.txt"
fi
if [[ $scenario == happy || $scenario == replace || $scenario == wrong-response || $scenario == missing-response || $scenario == duplicate-response || $scenario == misrouted-response || $scenario == wrong-book || $scenario == disconnect-after-command ]]; then
  "$build/bin/scripted_trader" "${args[@]}" --fixture "$fixture" >"$logs/trader.log" 2>&1 &
elif [[ $scenario == exchange-crash ]]; then
  "$build/bin/scripted_trader" "${args[@]}" --fixture "$fixture" --stop-after-step 1 >"$logs/trader.log" 2>&1 &
else
  mode=$scenario
  if [[ $scenario == restart ]]; then mode=after-restart; fi
  peer_args=("$mode")
  if [[ $scenario == slow-consumer || $scenario == stalled-consumer ]]; then
    peer_args+=("$logs/exchange.log" "$runtime/aeron")
  fi
  "$build/bin/local_trading_peer" "${peer_args[@]}" "${args[@]}" >"$logs/trader.log" 2>&1 &
fi
trader=$!; pids+=("$trader")
if [[ $scenario == exchange-crash ]]; then
  # The trader prints the step-1 marker and then stops itself (SIGSTOP), so the exchange
  # dies at a known point: after step 1's book check, before step 2's command is sent.
  stopped=0
  for ((i=0;i<200;++i)); do
    kill -0 "$trader" 2>/dev/null || break
    state=$(awk '{print $3}' "/proc/$trader/stat" 2>/dev/null || true)
    if [[ $state == T ]] && grep -q '^TRADER STEP 1 DONE$' "$logs/trader.log"; then stopped=1; break; fi
    sleep 0.05
  done
  ((stopped)) || { echo 'exchange-crash: no step-1 marker/stopped trader within 10 s; exchange not killed' >&2; exit 1; }
  kill -KILL "$exchange"
  status=0; wait "$exchange" || status=$?
  [[ $status == 137 ]] || { echo "exchange-crash: exchange status $status, expected 137 (SIGKILL)" >&2; exit 1; }
  kill -CONT "$trader"
fi
status=0; wait "$trader" || status=$?
case "$scenario" in
  wrong-book)
    [[ $status == 1 ]] || exit 1
    grep -q 'TRADER FAILED:.*step 2: timeout' "$logs/trader.log"
    status=0; wait "$exchange" || status=$?
    [[ $status == 1 ]] || exit 1
    grep -q '^EXCHANGE FAILED:.*book mismatch step=2 ' "$logs/exchange.log" ;;
  exchange-crash)
    [[ $status == 1 ]] || exit 1
    grep -q 'TRADER FAILED:.*step 2: timeout' "$logs/trader.log"
    if grep -q '^EXCHANGE STOP' "$logs/exchange.log"; then echo 'exchange-crash: exchange stopped normally' >&2; exit 1; fi ;;
  wrong-response)
    [[ $status == 1 ]] || exit 1
    grep -q 'TRADER FAILED:.*response mismatch' "$logs/trader.log" ;;
  disconnect-after-command)
    [[ $status == 1 ]]
    wait "$exchange"
    grep -q "^PEER OK received clientId=1 clientOrderId=101" "$logs/exchange.log"
    grep -q "^TRADER FAILED:.*timeout.*clientId=1 clientOrderId=101 outcome=unknown replies=0/1" "$logs/trader.log" ;;
  missing-response|duplicate-response|misrouted-response)
    [[ $status == 1 ]] || exit 1
    if [[ $scenario == missing-response ]]; then grep -q 'TRADER FAILED:.*timeout' "$logs/trader.log";
    else grep -Eq 'TRADER FAILED:.*(mismatch|unexpected|duplicate)' "$logs/trader.log"; fi
    wait "$exchange" ;;
  session-closed|peer-exit)
    [[ $status == 0 ]] || exit 1
    status=0; wait "$exchange" || status=$?
    [[ $status == 1 ]] || exit 1
    if [[ $scenario == session-closed ]]; then grep -q 'gateway session closed' "$logs/exchange.log";
    else grep -q 'exchange idle timeout' "$logs/exchange.log"; fi ;;
  stalled-consumer)
    [[ $status == 0 ]]
    status=0; wait "$exchange" || status=$?
    [[ $status == 1 ]]
    id=$(sed -n 's/^PEER event window exhausted clientOrderId=//p' "$logs/trader.log")
    [[ $id =~ ^[0-9]+$ ]]
    grep -q "^EXCHANGE FAILED:.*publication timeout.*for command clientId=1 clientOrderId=$id$" "$logs/exchange.log" ;;
  happy|replace|identity-reject|invalid-command|duplicate-command|restart|slow-consumer)
    [[ $status == 0 ]] || exit 1
    kill -0 "$driver" 2>/dev/null || { echo "Driver exited" >&2; exit 1; }
    kill -TERM "$exchange"
    for ((i=0;i<20;++i)); do
      kill -0 "$exchange" 2>/dev/null || break
      sleep 0.1
    done
    if kill -0 "$exchange" 2>/dev/null; then
      kill -KILL "$exchange" 2>/dev/null || true
      echo 'Exchange shutdown timeout' >&2; exit 1
    fi
    status=0; wait "$exchange" || status=$?
    [[ $status == 0 ]] || exit 1
    grep -q 'resting=0$' "$logs/exchange.log"
    if [[ $scenario == happy || $scenario == replace ]]; then
      # Expected totals come from the fixture: one cmd: and one book: per step.
      steps=$(grep -c '^step: ' "$fixture"); commands=$(grep -c '^cmd: ' "$fixture")
      events=$(grep -c '^expect: ' "$fixture")
      [[ $steps == "$commands" && $steps -gt 0 ]] || { echo 'fixture step/cmd count mismatch' >&2; exit 1; }
      grep -q "^TRADER OK commands=$commands events=$events\$" "$logs/trader.log"
      grep -q "^EXCHANGE STOP commands=$commands events=$events resting=0\$" "$logs/exchange.log"
      grep -q "^EXCHANGE BOOK OK steps=$steps\$" "$logs/exchange.log"
    elif [[ $scenario == slow-consumer ]]; then
      id=$(sed -n 's/^PEER event window exhausted clientOrderId=//p' "$logs/trader.log")
      [[ $id =~ ^[0-9]+$ ]]
      grep -qx "EXCHANGE STOP commands=$id events=$id resting=0" "$logs/exchange.log"
      grep -qx "PEER OK slow-consumer commands=$id" "$logs/trader.log"
    elif [[ $scenario == duplicate-command || $scenario == restart ]]; then
      grep -qx "EXCHANGE STOP commands=3 events=3 resting=0" "$logs/exchange.log"
      grep -q "^PEER OK" "$logs/trader.log"
    else grep -q '^PEER OK' "$logs/trader.log"; fi ;;
esac
if [[ $test_metrics == true ]]; then
  # No exporter ran during trading. Read the final snapshots in a separate process.
  "$build/bin/metrics_export" "$test_metrics_dir" >"$logs/metrics.prom"
  metric() { grep -Fx "hft_${1}_total{service=\"$2\"} $3" "$logs/metrics.prom" >/dev/null; }
  case "$scenario" in
    happy|replace)
      rejects=$(grep -c '^expect: .*msg=OrderRejected ' "$fixture" || true)
      for service in local_exchange scripted_trader; do
        metric commands "$service" "$commands"
        metric events "$service" "$events"
        metric rejected "$service" "$rejects"
        metric failures "$service" 0
        metric timeouts "$service" 0
        metric starts "$service" 1
        metric restarts "$service" 0
      done ;;
    restart) metric restarts local_exchange 1; metric commands local_exchange 4 ;;
    missing-response) metric timeouts scripted_trader 1; metric failures scripted_trader 1 ;;
    slow-consumer|stalled-consumer)
      grep -Eq '^hft_backpressure_total\{service="local_exchange"\} [1-9][0-9]*$' "$logs/metrics.prom" ;;
    identity-reject) [[ ! -e "$test_metrics_dir/local_exchange.v1" ]] ;;
  esac
fi
# No exporter ran during trading. Read the final snapshots in a separate process.
"$build/bin/metrics_export" "$metrics_dir" >"$logs/metrics.prom"
metric() { grep -Fx "hft_${1}_total{service=\"$2\"} $3" "$logs/metrics.prom" >/dev/null; }
case "$scenario" in
  happy|replace)
    rejects=$(grep -c '^expect: .*msg=OrderRejected ' "$fixture" || true)
    for service in local_exchange scripted_trader; do
      metric commands "$service" "$commands"
      metric events "$service" "$events"
      metric rejected "$service" "$rejects"
      metric failures "$service" 0
      metric timeouts "$service" 0
      metric starts "$service" 1
      metric restarts "$service" 0
    done ;;
  restart) metric restarts local_exchange 1; metric commands local_exchange 4 ;;
  missing-response) metric timeouts scripted_trader 1; metric failures scripted_trader 1 ;;
  slow-consumer|stalled-consumer)
    grep -Eq '^hft_backpressure_total\{service="local_exchange"\} [1-9][0-9]*$' "$logs/metrics.prom" ;;
  identity-reject) [[ ! -e "$metrics_dir/local_exchange.v1" ]] ;;
esac
cat "$logs/trader.log" "$logs/exchange.log"
