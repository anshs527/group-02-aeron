# Trading service monitoring

From the repository root, build the Release preset and start the local stack.

```bash
cmake --build --preset release
mkdir -p monitoring/textfiles
docker compose -f monitoring/compose.yaml up -d
export HFT_METRICS_DIR=$(mktemp -d /dev/shm/hft-monitoring.XXXXXXXX)
python3 monitoring/collect.py build/release/bin/metrics_export "$HFT_METRICS_DIR" monitoring/textfiles/trading.prom
```

Run the trading launcher in another terminal with the same absolute
`HFT_METRICS_DIR`. Keep that tmpfs directory for as long as you want counters to
accumulate across service restarts. Run the collector on the trading host in
the same PID namespace as the services. It reads writer locks from
`/proc/locks` and publishes an atomic textfile snapshot once per second.

Open Grafana on `http://localhost:3000` and select **Trading services**.
Use the default local Grafana credentials `admin/admin` on first login.
Prometheus is available on `http://localhost:9090`. Both ports bind to loopback.
The throughput panels use ten-second rates. All failure, reject, timeout,
backpressure, and restart panels show cumulative counts. An active writer
has value 1, and a stopped or missing role has value 0. After five seconds
without a fresh export the activity panel drops its samples and the collector
panel reports 0. Here, activity means the service holds its writer lock.

Stop the Python process with Ctrl+C, then run
`docker compose -f monitoring/compose.yaml down -v`. Remove
`monitoring/textfiles/trading.prom` and the private tmpfs metrics directory
when finished with their contents.

## Measuring overhead

Run `bash monitoring/benchmark.sh` with ports 3000 and 9090 available.
It alternates the order of five monitored and five unmonitored Release trials
of the same 500-command/s workload and seed. The monitored trials include
the collector and all three Compose services. Histograms, metadata, resolved
configuration, trial logs, and summaries are saved under
`build/release/monitoring/`. Compare medians alongside the observed ranges
and treat results from shared hosts as uncontrolled measurements.

## Local validation on 2026-12-12

Five trials per mode used seed 22 and the same plan digest
`11893908529054976641`. All ten passed the baseline accounting gates and
completed 500 responses/s. Measured p99 client response latency across trials
had a median of 9.927 µs (9.495–13.999 µs) with monitoring off and 14.503 µs
(10.695–15.927 µs) with monitoring on. The observed median difference was
+4.576 µs. The ranges overlap and the host was shared, so this does not
establish a controlled overhead estimate.

Prometheus scraped 3 commands and 5 events for each role in the happy IPC
fixture, with one start and zero restarts, rejects, failures, timeouts, and
backpressured sends. The writer gauges returned to zero after exit. The
collector health expression returned zero after the collector stopped.
The Grafana API returned the provisioned eight-panel dashboard. Raw runs,
Prometheus responses, and summaries are under
`build/monitoring-verification/` in the validation checkout.
