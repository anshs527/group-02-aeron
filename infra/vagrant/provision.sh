#!/usr/bin/env bash
set -euo pipefail
cd /opt/hft
sudo apt-get update
xargs -r -a requirements-ubuntu.txt sudo apt-get install -y --no-install-recommends
sudo apt-get install -y --no-install-recommends iproute2 rsync
if [[ ! -x .tools/cmake-3.31.6-linux-x86_64/bin/cmake ]]; then
  bash scripts/local_cmake.sh
fi
export PATH="/opt/hft/.tools/cmake-3.31.6-linux-x86_64/bin:$PATH"
preset=debug
targets=(local_exchange scripted_trader local_trading_peer aeronmd_s)
if [[ ${1:-} == host-guest ]]; then
  preset=release
  targets+=(event_tap_reader metrics_export aeron_positions)
fi
cmake --preset "$preset"
cmake --build --preset "$preset" --parallel 2 --target "${targets[@]}"
