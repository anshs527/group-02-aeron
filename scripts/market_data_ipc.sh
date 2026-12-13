#!/usr/bin/env bash
set -euo pipefail
build=$(realpath "${1:-build/debug}")
tests_bin=${2:-hft_market_data_ipc_tests}
mkdir -p "$build/logs"
logs=$(mktemp -d "$build/logs/market-data-ipc.XXXXXXXX")
runtime=$(mktemp -d /tmp/hft-market-data-ipc.XXXXXXXX)
cleanup() {
  status=$?
  trap - EXIT INT TERM
  mapfile -t live_jobs < <(jobs -pr)
  if ((${#live_jobs[@]})); then
    kill -TERM "${live_jobs[@]}" 2>/dev/null || true
    for pid in "${live_jobs[@]}"; do wait "$pid" 2>/dev/null || true; done
  fi
  rm -rf -- "$runtime"
  cat "$logs/tests.log" 2>/dev/null || true
  if ((status != 0)); then cat "$logs/driver.log" >&2; fi
  echo "Market-data IPC logs: $logs"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
env -i PATH="$PATH" AERON_DIR="$runtime/aeron" AERON_THREADING_MODE=SHARED \
  AERON_DIR_DELETE_ON_START=false AERON_DIR_DELETE_ON_SHUTDOWN=false \
  AERON_IPC_TERM_BUFFER_LENGTH=65536 \
  timeout --kill-after=2s 75s "$build/bin/aeronmd_s" >"$logs/driver.log" 2>&1 &
driver_pid=$!
for ((attempt=0; attempt<100; ++attempt)); do
  kill -0 "$driver_pid" 2>/dev/null || { echo 'Native driver exited' >&2; exit 1; }
  [[ -s "$runtime/aeron/cnc.dat" ]] && break
  sleep 0.1
done
[[ -s "$runtime/aeron/cnc.dat" ]] || { echo 'Driver readiness timeout' >&2; exit 1; }
HFT_TEST_AERON_DIR="$runtime/aeron" timeout --kill-after=2s 60s \
  "$build/bin/$tests_bin" "${@:3}" >"$logs/tests.log" 2>&1 &
wait "$!"
