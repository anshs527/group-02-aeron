#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/release/monitoring
out=$(mktemp -d "$PWD/build/release/monitoring/run.XXXXXXXX")
echo "Monitoring evidence $out"
mkdir "$out"/{off,on}
cmake --preset release >"$out/configure.log" 2>&1
cmake --build --preset release >"$out/build.log" 2>&1
cp scripts/baseline.spec build/release/CMakeCache.txt "$out/"
cp -r monitoring/grafana "$out/"
cp monitoring/{compose.yaml,prometheus.yaml,collect.py,benchmark.sh} "$out/"
git rev-parse HEAD >"$out/commit.txt"
git diff --binary HEAD >"$out/source.patch"
lscpu >"$out/cpu.txt"
export HFT_TEXTFILE_DIR="$out/textfiles"
mkdir "$HFT_TEXTFILE_DIR"
suffix=${out##*.}
stack=(docker compose -p "ie421-monitoring-${suffix,,}" -f monitoring/compose.yaml)
metrics=$(mktemp -d /dev/shm/hft28.XXXXXXXX)
collector=
stop() {
  if [[ -n $collector ]]; then kill "$collector" 2>/dev/null || true; wait "$collector" 2>/dev/null || true; collector=; fi
  "${stack[@]}" down -v
}
trap 'stop; rm -rf "$metrics"' EXIT
"${stack[@]}" config -q
"${stack[@]}" run --rm --no-deps --entrypoint /bin/promtool prometheus check config /etc/prometheus/prometheus.yml
for n in 1 2 3 4 5; do
  order=(off on)
  if ((n % 2 == 0)); then order=(on off); fi
  for mode in "${order[@]}"; do
    if [[ $mode == on ]]; then
      "${stack[@]}" up -d
      python3 monitoring/collect.py build/release/bin/metrics_export "$metrics" "$HFT_TEXTFILE_DIR/trading.prom" >>"$out/collector.log" 2>&1 &
      collector=$!
      # Prometheus can take a few seconds to discover the scrape target.
      for attempt in {1..20}; do
        if curl -fsSG http://127.0.0.1:9090/api/v1/query \
          --data-urlencode 'query=up{job="trading"} == 1' |
          python3 -c 'import json,sys; sys.exit(not json.load(sys.stdin)["data"]["result"])'
        then break; fi
        [[ $attempt -lt 20 ]] || exit 1
        sleep 1
      done
      export HFT_METRICS_DIR="$metrics"
    else
      unset HFT_METRICS_DIR
    fi
    cat /proc/loadavg >>"$out/$mode/load.txt"
    status=0
    bash scripts/local_workload.sh build/release baseline "$out/$mode/$n" >"$out/$mode/$n.log" 2>&1 || status=$?
    echo "$status" >"$out/$mode/$n.status"
    cat /proc/loadavg >>"$out/$mode/load.txt"
    if [[ $mode == on ]]; then stop; fi
  done
done
result=0
for mode in off on; do
  python3 scripts/baseline_report.py "$out/$mode" | tee "$out/$mode/report.txt" || result=1
done
exit "$result"
