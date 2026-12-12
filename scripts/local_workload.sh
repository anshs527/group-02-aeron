#!/usr/bin/env bash
# Open-loop workload over the real trading loop (issue #22, docs/workload.md):
# native Aeron driver, local_exchange and workload_trader over IPC.
#   steady | burst  one run; the trader's accounting must reconcile with the
#                   exchange's processed command and event counts.
#   repeat          two runs of a one-client spec on fresh exchanges; plan and
#                   response digests must match.
#   overload        the exchange is paused for 1.5 s mid-measurement; failed
#                   sends, timeouts and late responses must all be counted.
# Every run also writes latency histograms (issue #23) under the build tree's
# logs directory; their sample counts must reconcile with the accounting.
# These runs are functional validation, not benchmarks.
set -euo pipefail
if [[ ${1:-} != --bounded ]]; then
  exec timeout --kill-after=3s 55s bash "$0" --bounded "$@"
fi
shift
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
scenario=${2:-steady}
if [[ $scenario == baseline ]]; then
  logs=${3:?baseline trial directory required}
  tuning=("${@:4}")
else
  tuning=("${@:3}")
fi
for ((i=0; i<${#tuning[@]}; i+=2)); do
  case ${tuning[i]} in --idle-strategy|--drain-cap) ;; *) echo "Unknown tuning flag: ${tuning[i]}" >&2; exit 2;; esac
done
case "$scenario" in
  baseline) spec="$root/scripts/baseline.spec" ;;
  steady|burst|overload) spec="$root/tests/fixtures/workload/$scenario.txt" ;;
  repeat) spec="$root/tests/fixtures/workload/repeat.txt" ;;
  *) echo "Unknown scenario: $scenario" >&2; exit 2 ;;
esac
mkdir -p "$build/logs"
if [[ $scenario == baseline ]]; then
  mkdir "$logs"
else
  logs=$(mktemp -d "$build/logs/local-workload.XXXXXXXX")
fi
runtime=$(mktemp -d /tmp/hft-local-workload.XXXXXXXX)
test_metrics_dir=
if [[ $scenario == overload && ${HFT_TEST_OVERLOAD_METRICS:-} == 1 ]]; then
  test_metrics_dir=$(mktemp -d /dev/shm/hft-workload-metrics.XXXXXXXX)
  export HFT_METRICS_DIR="$test_metrics_dir"
metrics_dir=
if [[ $scenario == overload ]]; then
  metrics_dir=$(mktemp -d /dev/shm/hft-workload-metrics.XXXXXXXX)
  export HFT_METRICS_DIR="$metrics_dir"
fi
pids=()
stop_children() {
  local pid
  for pid in "${pids[@]}"; do kill -CONT "$pid" 2>/dev/null || true; kill -TERM "$pid" 2>/dev/null || true; done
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
  if [[ -n $metrics_dir ]]; then rm -rf -- "$metrics_dir"; fi
  if ((status != 0)); then tail -n 40 "$logs"/*.log >&2 || true; fi
  echo "Local workload logs: $logs"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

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
args=(--aeron-dir "$runtime/aeron" --startup-timeout-ms 10000 --timeout-ms 5000)
# Identity of uncommitted tracked changes; untracked files are not included.
# clean: no diff; a SHA-256: a diff; unknown: no usable Git metadata (for example
# a source archive without .git, or one unpacked inside another repository).
commit=unknown commit_diff=unknown
if [[ $(git -C "$root" rev-parse --show-toplevel 2>/dev/null) == "$(cd "$root" && pwd -P)" ]]; then
  commit=$(git -C "$root" describe --always --dirty --abbrev=40 2>/dev/null || echo unknown)
  # git diff --quiet exits 0 when clean, 1 when there are differences, and
  # anything else on error; only a diff that was read completely is hashed.
  diff_status=0
  git -C "$root" diff --quiet HEAD 2>/dev/null || diff_status=$?
  if ((diff_status == 0)); then
    commit_diff=clean
  elif ((diff_status == 1)) && git -C "$root" diff HEAD >"$runtime/commit.diff" 2>/dev/null; then
    commit_diff=$(sha256sum <"$runtime/commit.diff" | cut -d' ' -f1)
  fi
fi

value() { sed -n "s/^$2=//p" "$1"; }

# run <tag>: one exchange and one trader. Leaves $logs/<tag>-*.log and metadata.
run() {
  local tag=$1
  "$build/bin/local_exchange" "${args[@]}" >"$logs/$tag-exchange.log" 2>&1 &
  local exchange=$!; pids+=("$exchange")
  "$build/bin/workload_trader" "${args[@]}" --workload "$spec" "${tuning[@]}" \
    --metadata-out "$logs/$tag-metadata.txt" --results-dir "$logs/$tag-results" \
    --commit "$commit" --commit-diff "$commit_diff" >"$logs/$tag-trader.log" 2>&1 &
  local trader=$!; pids+=("$trader")
  if [[ $scenario == overload ]]; then
    for ((i=0;i<100;++i)); do
      grep -q '^WORKLOAD READY' "$logs/$tag-trader.log" && break
      sleep 0.05
    done
    grep -q '^WORKLOAD READY' "$logs/$tag-trader.log" || { echo 'trader not ready' >&2; exit 1; }
    sleep 0.5
    kill -STOP "$exchange"
    echo "paused exchange at $(date +%s%N)" >"$logs/$tag-pause.log"
    if [[ -n $test_metrics_dir ]]; then
      "$build/bin/metrics_export" "$test_metrics_dir" >"$logs/live.prom"
      grep -Eq '^hft_commands_total\{service="local_exchange"\} [1-9][0-9]*$' "$logs/live.prom"
      # The collector exits unsuccessfully while both services are running.
      if "$build/bin/metrics_export" "$test_metrics_dir/missing"; then exit 1; fi
    fi
    "$build/bin/metrics_export" "$metrics_dir" >"$logs/live.prom"
    grep -Eq '^hft_commands_total\{service="local_exchange"\} [1-9][0-9]*$' "$logs/live.prom"
    # The collector exits unsuccessfully while both services are running.
    if "$build/bin/metrics_export" "$metrics_dir/missing"; then exit 1; fi
    sleep 1.5
    kill -CONT "$exchange"
    echo "resumed exchange at $(date +%s%N)" >>"$logs/$tag-pause.log"
  fi
  local status=0
  wait "$trader" || status=$?
  [[ $status == 0 ]] || { echo "$tag: trader status $status" >&2; exit 1; }
  kill -TERM "$exchange"
  status=0; wait "$exchange" || status=$?
  [[ $status == 0 ]] || { echo "$tag: exchange status $status (resting orders?)" >&2; exit 1; }
  # Every published command was processed and every event was received.
  local sent events
  sent=$(sed -n 's/^WORKLOAD OK sent=\([0-9]*\) .*/\1/p' "$logs/$tag-trader.log")
  events=$(sed -n 's/^WORKLOAD OK .* events=\([0-9]*\) .*/\1/p' "$logs/$tag-trader.log")
  [[ $sent =~ ^[0-9]+$ && $events =~ ^[0-9]+$ ]] || { echo "$tag: no WORKLOAD OK line" >&2; exit 1; }
  grep -qx "EXCHANGE STOP commands=$sent events=$events resting=0" "$logs/$tag-exchange.log" ||
    { echo "$tag: exchange counts differ from trader sent=$sent events=$events" >&2; exit 1; }
  local meta="$logs/$tag-metadata.txt"
  [[ $(value "$meta" invariants) == ok && $(value "$meta" result) == ok ]] ||
    { echo "$tag: metadata reports failure" >&2; exit 1; }
  [[ $(value "$meta" total.outstanding) == 0 ]] || { echo "$tag: outstanding commands" >&2; exit 1; }
  check_histograms "$tag"
}

# Latency histogram files and their reconciliation with the accounting (issue #23).
check_histograms() {
  local tag=$1 results="$logs/$1-results" meta="$logs/$1-metadata.txt" name key
  cmp -s "$meta" "$results/metadata.txt" || { echo "$tag: results metadata differs" >&2; exit 1; }
  [[ $(value "$meta" format) == 2 && $(value "$meta" latency.unit) == ns &&
     $(value "$meta" runClass) =~ ^(functional-validation|uncontrolled-release)$ ]] ||
    { echo "$tag: metadata format, unit or runClass missing" >&2; exit 1; }
  [[ $(grep -c '^histogram=' "$results/histograms.txt") == 10 ]] ||
    { echo "$tag: histograms.txt does not hold 10 histograms" >&2; exit 1; }
  for name in response.all service.all response.accepted response.cancelled response.rejected \
              service.accepted service.cancelled service.rejected sendLag offer; do
    [[ -s $results/$name.hgrm ]] || { echo "$tag: missing $name.hgrm" >&2; exit 1; }
    [[ $(value "$meta" "latency.$name.overflow") == 0 ]] || { echo "$tag: $name overflow" >&2; exit 1; }
    grep -q "^histogram=$name unit=ns lowest=1 highest=3600000000000 significantDigits=3 totalCount=$(value "$meta" "latency.$name.count") overflow=0 " \
      "$results/histograms.txt" || { echo "$tag: raw $name header disagrees with metadata" >&2; exit 1; }
  done
  local responses sent
  responses=$(value "$meta" measurement.responses); sent=$(value "$meta" measurement.sent)
  for key in latency.response.all.count latency.service.all.count; do
    [[ $(value "$meta" $key) == "$responses" ]] || { echo "$tag: $key != measurement.responses" >&2; exit 1; }
  done
  for key in latency.sendLag.count latency.offer.count; do
    [[ $(value "$meta" $key) == "$sent" ]] || { echo "$tag: $key != measurement.sent" >&2; exit 1; }
  done
  [[ $(( $(value "$meta" latency.response.accepted.count) + $(value "$meta" latency.response.cancelled.count) +
         $(value "$meta" latency.response.rejected.count) )) == "$responses" ]] ||
    { echo "$tag: outcome histograms do not sum to responses" >&2; exit 1; }
  for name in response.all service.all sendLag; do
    local p50 p95 p99 max
    p50=$(value "$meta" "latency.$name.p50"); p95=$(value "$meta" "latency.$name.p95")
    p99=$(value "$meta" "latency.$name.p99"); max=$(value "$meta" "latency.$name.max")
    [[ $p50 =~ ^[0-9]+$ && $p50 -le $p95 && $p95 -le $p99 && $p99 -le $max ]] ||
      { echo "$tag: $name percentiles not ordered: $p50 $p95 $p99 $max" >&2; exit 1; }
  done
}

run first
meta="$logs/first-metadata.txt"
case "$scenario" in
  steady|burst|baseline)
    # No overload expected at these rates: every command sent and answered on time.
    for key in total.sendFailed total.unsent total.timedOut; do
      [[ $(value "$meta" "$key") == 0 ]] || { echo "$key is not 0" >&2; exit 1; }
    done
    [[ $(value "$meta" measurement.scheduled) == $(value "$meta" measurement.sent) ]]
    # Nothing timed out, so every scheduled measurement command is a response sample.
    [[ $(value "$meta" latency.response.all.count) == $(value "$meta" measurement.scheduled) ]]
    [[ $(value "$meta" latency.response.all.p99.all) == $(value "$meta" latency.response.all.p99) ]]
    [[ $(value "$meta" total.rejected) -gt 0 && $(value "$meta" total.fills) -gt 0 ]] ;;
  repeat)
    run second
    for key in planDigest responseDigest events total.sent total.accepted total.cancelled \
               total.rejected total.fills; do
      a=$(value "$logs/first-metadata.txt" "$key"); b=$(value "$logs/second-metadata.txt" "$key")
      [[ -n $a && $a == "$b" ]] || { echo "repeat: $key differs: $a vs $b" >&2; exit 1; }
    done
    # Same sample counts per outcome; the latency values themselves are not compared.
    for key in latency.response.accepted.count latency.response.cancelled.count \
               latency.response.rejected.count latency.sendLag.count histogram.lowestNs \
               histogram.highestNs histogram.significantDigits; do
      a=$(value "$logs/first-metadata.txt" "$key"); b=$(value "$logs/second-metadata.txt" "$key")
      [[ -n $a && $a == "$b" ]] || { echo "repeat: $key differs: $a vs $b" >&2; exit 1; }
    done
    [[ $(value "$meta" total.timedOut) == 0 && $(value "$meta" total.sendFailed) == 0 ]] ;;
  overload)
    failed=$(value "$meta" measurement.sendFailed)
    timeouts=$(value "$meta" measurement.sendTimeouts)
    timed_out=$(value "$meta" total.timedOut)
    late=$(value "$meta" total.lateResponses)
    late_sends=$(value "$meta" measurement.lateSends)
    if [[ -n $test_metrics_dir ]]; then
      "$build/bin/metrics_export" "$test_metrics_dir" >"$logs/final.prom"
      for service in workload_trader local_exchange; do
        grep -Fxq "hft_commands_total{service=\"$service\"} $(value "$meta" total.sent)" "$logs/final.prom"
        grep -Fxq "hft_events_total{service=\"$service\"} $(value "$meta" events)" "$logs/final.prom"
      done
      grep -Fxq "hft_timeouts_total{service=\"workload_trader\"} $(( $(value "$meta" total.sendTimeouts) + timed_out ))" "$logs/final.prom"
      grep -Fxq "hft_failures_total{service=\"workload_trader\"} $(value "$meta" total.sendFailed)" "$logs/final.prom"
    fi
    "$build/bin/metrics_export" "$metrics_dir" >"$logs/final.prom"
    for service in workload_trader local_exchange; do
      grep -Fxq "hft_commands_total{service=\"$service\"} $(value "$meta" total.sent)" "$logs/final.prom"
      grep -Fxq "hft_events_total{service=\"$service\"} $(value "$meta" events)" "$logs/final.prom"
    done
    grep -Fxq "hft_timeouts_total{service=\"workload_trader\"} $(( $(value "$meta" total.sendTimeouts) + timed_out ))" "$logs/final.prom"
    grep -Fxq "hft_failures_total{service=\"workload_trader\"} $(value "$meta" total.sendFailed)" "$logs/final.prom"
    echo "overload: sendFailed=$failed sendTimeouts=$timeouts timedOut=$timed_out lateResponses=$late lateSends=$late_sends"
    [[ $failed -gt 0 && $timeouts == "$failed" && $timed_out -gt 0 && $late -gt 0 && $late_sends -gt 0 ]] ||
      { echo 'overload was not observed in the accounting' >&2; exit 1; }
    # Timeouts are never samples: fewer service samples than measurement sends.
    samples=$(value "$meta" latency.service.all.count)
    [[ $samples == $(value "$meta" measurement.responses) && $samples -lt $(value "$meta" measurement.sent) ]] ||
      { echo "overload: service samples $samples include timed-out commands" >&2; exit 1; }
    [[ $(value "$meta" latency.sendLag.max) -ge 1000000 ]] || { echo 'overload: no send lag recorded' >&2; exit 1; }
    for key in latency.response.all.p99.all latency.service.all.p99.all; do
      v=$(value "$meta" $key)
      [[ $v == unobserved || ( $v =~ ^[0-9]+$ && $v -le 100000000 ) ]] ||
        { echo "overload: $key=$v is neither unobserved nor within the response timeout" >&2; exit 1; }
    done
    echo "overload: serviceSamples=$samples response.p99.all=$(value "$meta" latency.response.all.p99.all) sendLag.max=$(value "$meta" latency.sendLag.max)" ;;
esac
cat "$logs"/first-trader.log
echo "WORKLOAD SCENARIO OK $scenario"
