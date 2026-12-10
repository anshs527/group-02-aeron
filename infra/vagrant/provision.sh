#!/usr/bin/env bash
set -euo pipefail
cd /opt/hft
sudo apt-get update
xargs -r -a requirements-ubuntu.txt sudo apt-get install -y --no-install-recommends
sudo apt-get install -y --no-install-recommends iproute2 rsync
bash scripts/local_cmake.sh
export PATH="/opt/hft/.tools/cmake-3.31.6-linux-x86_64/bin:$PATH"
cmake --preset debug
cmake --build --preset debug --parallel 2 \
  --target local_exchange scripted_trader local_trading_peer aeronmd_s
