#!/usr/bin/env bash
set -euo pipefail
build=$1
root=$(cd "$(dirname "$0")/.." && pwd)
metrics_dir=$(mktemp -d /dev/shm/hft-caller.XXXXXXXX)
trap 'rm -rf -- "$metrics_dir"' EXIT
export HFT_METRICS_DIR="$metrics_dir"
for run in 1 2; do
  bash "$root/scripts/local_trading.sh" "$build" happy
  snapshot=$("$build/bin/metrics_export" "$metrics_dir")
  for role in local_exchange scripted_trader; do
    for sample in "starts $run" "restarts $((run - 1))" "commands $((3 * run))" "events $((5 * run))"; do
      read -r name value <<<"$sample"
      grep -Fxq "hft_${name}_total{service=\"$role\"} $value" <<<"$snapshot"
    done
  done
done
