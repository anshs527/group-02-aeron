#!/usr/bin/env bash
set -euo pipefail
if [[ ${1:-} != --bounded ]]; then
  exec timeout --kill-after=3s 45s bash "$0" --bounded "$@"
fi
shift
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
scenario=${2:-happy}
case "$scenario" in happy|no-driver|no-peer|wrong-response|missing-response|session-closed|identity-reject|invalid-command|peer-exit|duplicate-response|misrouted-response|wrong-book|exchange-crash) ;; *) echo "Unknown scenario: $scenario" >&2; exit 2;; esac
mkdir -p "$build/logs"
logs=$(mktemp -d "$build/logs/local-trading.XXXXXXXX")
runtime=$(mktemp -d /tmp/hft-local-trading.XXXXXXXX)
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
  if ((status != 0)); then cat "$logs"/*.log >&2 || true; fi
  echo "Local trading logs: $logs"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
if [[ $scenario != no-driver ]]; then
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
fi
args=(--aeron-dir "$runtime/aeron" --a-command 2001 --a-event 2002 --b-command 2003 --b-event 2004 --startup-timeout-ms 10000 --timeout-ms 5000)
if [[ $scenario == no-driver || $scenario == no-peer ]]; then
  args=(--aeron-dir "$runtime/aeron" --startup-timeout-ms 1000 --timeout-ms 1000)
  status=0
  "$build/bin/local_exchange" "${args[@]}" >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
  wait "$exchange" || status=$?
  [[ $status == 1 ]] || exit 1
  grep -q '^EXCHANGE FAILED:' "$logs/exchange.log"
  grep -Eq 'startup timeout|driver|Driver|cnc|CnC' "$logs/exchange.log"
  exit 0
fi
fixture="$root/tests/fixtures/acceptance/partial_fill_then_cancel.txt"
exchange_fixture=$fixture
if [[ $scenario == wrong-book ]]; then
  # The exchange checks a copy whose step-2 book leaves 5 instead of 6; the trader keeps
  # the real fixture. Exactly one line must change, or the scenario setup is broken.
  exchange_fixture="$runtime/wrong-book.txt"
  sed '/^resting: /s/ leavesQuantity=6$/ leavesQuantity=5/' "$fixture" >"$exchange_fixture"
  changed=$(diff "$fixture" "$exchange_fixture" | grep -c '^>' || true)
  [[ $changed == 1 ]] || { echo "wrong-book setup changed $changed lines, expected 1" >&2; exit 1; }
fi
if [[ $scenario == missing-response || $scenario == duplicate-response || $scenario == misrouted-response ]]; then
  "$build/bin/local_trading_peer" "$runtime/aeron" "$scenario" >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
  args=(--aeron-dir "$runtime/aeron" --timeout-ms 1000)
else
  exchange_args=("${args[@]}")
  if [[ $scenario == happy || $scenario == wrong-book || $scenario == exchange-crash ]]; then
    exchange_args+=(--fixture "$exchange_fixture")
  fi
  "$build/bin/local_exchange" "${exchange_args[@]}" >"$logs/exchange.log" 2>&1 &
  exchange=$!; pids+=("$exchange")
fi
if [[ $scenario == wrong-response ]]; then
  sed 's/fillPriceTicks=100/fillPriceTicks=99/g' "$fixture" >"$runtime/wrong.txt"
  fixture="$runtime/wrong.txt"
fi
if [[ $scenario == happy || $scenario == wrong-response || $scenario == missing-response || $scenario == duplicate-response || $scenario == misrouted-response || $scenario == wrong-book ]]; then
  "$build/bin/scripted_trader" "${args[@]}" --fixture "$fixture" >"$logs/trader.log" 2>&1 &
elif [[ $scenario == exchange-crash ]]; then
  "$build/bin/scripted_trader" "${args[@]}" --fixture "$fixture" --stop-after-step 1 >"$logs/trader.log" 2>&1 &
else
  "$build/bin/local_trading_peer" "$runtime/aeron" "$scenario" >"$logs/trader.log" 2>&1 &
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
  happy|identity-reject|invalid-command)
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
    if [[ $scenario == happy ]]; then
      # Expected totals come from the fixture: one cmd: and one book: per step.
      steps=$(grep -c '^step: ' "$fixture"); commands=$(grep -c '^cmd: ' "$fixture")
      events=$(grep -c '^expect: ' "$fixture")
      [[ $steps == "$commands" && $steps -gt 0 ]] || { echo 'fixture step/cmd count mismatch' >&2; exit 1; }
      grep -q "^TRADER OK commands=$commands events=$events\$" "$logs/trader.log"
      grep -q "^EXCHANGE STOP commands=$commands events=$events resting=0\$" "$logs/exchange.log"
      grep -q "^EXCHANGE BOOK OK steps=$steps\$" "$logs/exchange.log"
    else grep -q '^PEER OK' "$logs/trader.log"; fi ;;
esac
cat "$logs/trader.log" "$logs/exchange.log"
