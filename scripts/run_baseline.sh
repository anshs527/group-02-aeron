#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
[[ -z ${CI+x} && -z ${GITHUB_ACTIONS+x} ]] || { echo 'Local benchmark only' >&2; exit 2; }
mkdir -p build/release/baselines
out=$(mktemp -d "$PWD/build/release/baselines/run.XXXXXXXX")
echo "Baseline evidence $out"
cmake --preset release -DHFT_SANITIZERS=OFF >"$out/configure.log" 2>&1
cmake --build --preset release >"$out/build.log" 2>&1
cp configs/baseline.spec scripts/{local_workload.sh,run_baseline.sh,baseline_report.py} build/release/CMakeCache.txt "$out/"
git diff --binary HEAD >"$out/source.patch"
lscpu >"$out/cpu.txt" || echo unavailable >>"$out/cpu.txt"
systemd-detect-virt >"$out/virtualization.txt" || true
for trial in {1..5}; do
  status=0
  cat /proc/loadavg >>"$out/load.txt"
  bash scripts/local_workload.sh build/release baseline "$out/$trial" "$@" >"$out/$trial.log" 2>&1 || status=$?
  echo "$status" >"$out/$trial.status"
  cat /proc/loadavg >>"$out/load.txt"
done
python3 scripts/baseline_report.py "$out"
