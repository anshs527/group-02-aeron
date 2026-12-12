#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
mkdir -p "$build/logs"
logs=$(mktemp -d "$build/logs/local-concurrent.XXXXXXXX")
pids=()
cleanup() {
  local status=$?
  trap - EXIT INT TERM
  for pid in "${pids[@]}"; do kill -TERM "$pid" 2>/dev/null || true; done
  for pid in "${pids[@]}"; do wait "$pid" 2>/dev/null || true; done
  cat "$logs"/*.log
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
bash "$root/scripts/local_trading.sh" --test-metrics "$build" >"$logs/a.log" 2>&1 &
pids+=("$!")
bash "$root/scripts/local_trading.sh" --test-metrics "$build" >"$logs/b.log" 2>&1 &
pids+=("$!")
for pid in "${pids[@]}"; do wait "$pid"; done
[[ $(sed -n 's/^Local trading logs: //p' "$logs/a.log") != $(sed -n 's/^Local trading logs: //p' "$logs/b.log") ]]
