#!/usr/bin/env bash
# Open-loop workload over the real trading loop (issue #22, docs/workload.md):
# native Aeron driver, local_exchange and workload_trader over IPC.
#   steady | burst  one run; the trader's accounting must reconcile with the
#                   exchange's processed command and event counts.
#   repeat          two runs of a one-client spec on fresh exchanges; plan and
#                   response digests must match.
#   overload        the exchange is paused for 1.5 s mid-measurement; failed
#                   sends, timeouts and late responses must all be counted.
#   diagnostic      one run of $HFT_BASELINE_SPEC into the given directory (issue
#                   #35, docs/diagnosis.md). Reconciled like baseline, but send
#                   failures, unsent commands and timeouts are recorded, not fatal.
# Every run also writes latency histograms (issue #23) under the build tree's
# logs directory; their sample counts must reconcile with the accounting.
# These runs are functional validation, not benchmarks.
set -euo pipefail
if [[ ${1:-} != --bounded ]]; then
  timeout_options=(--kill-after=3s)
  if [[ ${HFT_EXPERIMENT_PROCESS_GROUP:-} == 1 ]]; then
    timeout_options+=(--foreground)
  fi
  exec timeout "${timeout_options[@]}" 55s bash "$0" --bounded "$@"
fi
shift
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
scenario=${2:-steady}
if [[ $scenario == baseline || $scenario == diagnostic ]]; then
  logs=${3:?baseline trial directory required}
  tuning=("${@:4}")
else
  tuning=("${@:3}")
fi
for ((i=0; i<${#tuning[@]}; i+=2)); do
  case ${tuning[i]} in --idle-strategy|--drain-cap) ;; *) echo "Unknown tuning flag: ${tuning[i]}" >&2; exit 2;; esac
done
case "$scenario" in
  baseline) spec="${HFT_BASELINE_SPEC:-$root/scripts/baseline.spec}" ;;
  diagnostic) spec="${HFT_BASELINE_SPEC:?diagnostic requires HFT_BASELINE_SPEC}" ;;
  steady|burst|overload) spec="$root/tests/fixtures/workload/$scenario.txt" ;;
  repeat) spec="$root/tests/fixtures/workload/repeat.txt" ;;
  *) echo "Unknown scenario: $scenario" >&2; exit 2 ;;
esac
driver_cpu=() exchange_cpu=() trader_cpu=()
for role in driver exchange trader; do
  case "$role" in
    driver) cpu=${HFT_RESEARCH_DRIVER_CPU:-};;
    exchange) cpu=${HFT_RESEARCH_EXCHANGE_CPU:-};;
    trader) cpu=${HFT_RESEARCH_TRADER_CPU:-};;
  esac
  if [[ -n $cpu ]]; then
    [[ $cpu =~ ^(0|[1-9][0-9]{0,5})$ ]] || { echo "Invalid $role CPU" >&2; exit 2; }
    case "$role" in
      driver) driver_cpu=(taskset -c "$cpu");;
      exchange) exchange_cpu=(taskset -c "$cpu");;
      trader) trader_cpu=(taskset -c "$cpu");;
    esac
  fi
done
mkdir -p "$build/logs"
if [[ $scenario == baseline || $scenario == diagnostic ]]; then
  mkdir "$logs"
else
  logs=$(mktemp -d "$build/logs/local-workload.XXXXXXXX")
fi
runtime=$(mktemp -d /tmp/hft-local-workload.XXXXXXXX)
test_metrics_dir=
stop_children() {
  local pid
  local -a owned
  # A previously waited child may no longer own its former numerical PID.
  # Consult the shell's running and stopped jobs before sending signals.
  mapfile -t owned < <(jobs -pr; jobs -ps)
  for pid in "${owned[@]}"; do
    kill -CONT "$pid" 2>/dev/null || true
    kill -TERM "$pid" 2>/dev/null || true
  done
  for ((i=0; i<20; ++i)); do
    mapfile -t owned < <(jobs -pr; jobs -ps)
    (("${#owned[@]}")) || return 0
    sleep 0.1
  done
  for pid in "${owned[@]}"; do kill -KILL "$pid" 2>/dev/null || true; done
  for pid in "${owned[@]}"; do wait "$pid" 2>/dev/null || true; done
}

cleanup() {
  local status=$?
  trap - EXIT INT TERM
  stop_children
  rm -rf -- "$runtime"
  if [[ -n $test_metrics_dir ]]; then rm -rf -- "$test_metrics_dir"; fi
  if ((status != 0)); then tail -n 40 "$logs"/*.log >&2 || true; fi
  echo "Local workload logs: $logs"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

if [[ $scenario == overload && ${HFT_TEST_OVERLOAD_METRICS:-} == 1 ]]; then
  test_metrics_dir=$(mktemp -d /dev/shm/hft-workload-metrics.XXXXXXXX)
  export HFT_METRICS_DIR="$test_metrics_dir"
fi

start_driver() {
  local directory=$1 log=$2
  env -i PATH="$PATH" AERON_DIR="$directory" AERON_THREADING_MODE=SHARED \
    AERON_DIR_DELETE_ON_START=false AERON_DIR_DELETE_ON_SHUTDOWN=false \
    AERON_IPC_TERM_BUFFER_LENGTH=65536 "${udp_env[@]}" \
    "${driver_cpu[@]}" "$build/bin/aeronmd_s" >"$log" 2>&1 &
  driver=$!
  for ((i=0; i<100; ++i)); do
    kill -0 "$driver" 2>/dev/null || { echo 'Driver exited during startup' >&2; exit 1; }
    [[ -s $directory/cnc.dat ]] && break
    sleep 0.1
  done
  [[ -s $directory/cnc.dat ]] || { echo 'Driver readiness timeout' >&2; exit 1; }
}

channels=() udp_env=() trader_driver_args=()
trader_directory="$runtime/aeron"
case "${HFT_RESEARCH_TRANSPORT:-ipc}" in
  ipc) ;;
  udp-loopback)
    source "$root/scripts/local_udp_channels.sh"
    setup_loopback_channels "$root"
    printf '%s\n' "${channels[@]}" >"$logs/channels.log"
    udp_env=(AERON_TERM_BUFFER_LENGTH=65536 AERON_SPIES_SIMULATE_CONNECTION=false
             AERON_RCV_INITIAL_WINDOW_LENGTH=16384)
    trader_directory="$runtime/trader-aeron"
    start_driver "$trader_directory" "$logs/trader-driver.log"
    trader_driver_args=(--trader-driver "$driver" --trader-aeron-dir "$trader_directory")
    ;;
  *) echo 'Unsupported research transport' >&2; exit 2 ;;
esac
start_driver "$runtime/aeron" "$logs/driver.log"
args=(--startup-timeout-ms 10000 --timeout-ms 5000 "${channels[@]}")
topology=${HFT_TOPOLOGY:-ipc}
case $topology in
  ipc) ;;
  host-guest)
    [[ $scenario == baseline || $scenario == steady ]] || exit 2
    if [[ "${HFT_RESEARCH_TRANSPORT:-ipc}" != ipc || "${HFT_RESEARCH_RESOURCES:-0}" == 1 ]]; then
      echo 'Use the dedicated topology tools for host-guest research collection' >&2
      exit 2
    fi
    vm="$root/infra/vagrant"
    exec 9<"$vm/Vagrantfile"
    flock -n 9 || { echo "VM session already active" >&2; exit 1; }
    (cd "$vm" && timeout 12s vagrant ssh-config exchange) >"$runtime/ssh"
    remote=(ssh -T -F "$runtime/ssh" -o ConnectTimeout=5 -o BatchMode=yes
      -o StrictHostKeyChecking=yes -o UserKnownHostsFile="$vm/.vagrant/known_hosts" exchange)
    host=192.168.249.1 guest=192.168.249.11
    ip -4 route get "$guest" | grep -F "src $host " >"$logs/route.log"
    "${remote[@]}" "ip -4 route get $host" | grep -F "src $guest " >>"$logs/route.log"
    args+=(--a-command-channel "aeron:udp?endpoint=$guest:18001|interface=$host"
      --a-event-channel "aeron:udp?endpoint=$host:18002|interface=$host"
      --b-command-channel "aeron:udp?endpoint=$guest:18003|interface=$host"
      --b-event-channel "aeron:udp?endpoint=$host:18004|interface=$host")
    ;;
  *) echo "Unknown topology" >&2; exit 2 ;;
esac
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

# Only called for a child started by this launcher in the overload scenario.
signal_exchange() {
  if [[ ${HFT_RESEARCH_TIMELINE:-0} != 1 ]]; then
    kill "-$1" "$2"
    case $1 in
      STOP) echo "paused exchange at $(date +%s%N)" ;;
      CONT) echo "resumed exchange at $(date +%s%N)" ;;
    esac
    return
  fi
  python3 - "$1" "$2" <<'PYTHON'
import json
import os
import signal
import sys
import time

action, pid = sys.argv[1:]
before = time.monotonic_ns()
os.kill(int(pid), {"STOP": signal.SIGSTOP, "CONT": signal.SIGCONT}[action])
after = time.monotonic_ns()
print(json.dumps({"signal": action, "beforeNs": before, "afterNs": after}))
PYTHON
}

# run <tag>: one exchange and one trader. Leaves $logs/<tag>-*.log and metadata.
run() {
  local tag=$1 view=
  if [[ $topology == host-guest ]]; then
    view=${HFT_VIEW_SESSION:-}
    [[ -z $view || $view =~ ^hft-[a-z0-9_]{8}$ ]] || exit 2
    if [[ -n $view ]]; then printf '%s\n' "$runtime/aeron" >"$HFT_METRICS_DIR/driver.path"; fi
    local run_id=${runtime##*/}
    mkfifo "$runtime/control"
    exec 8<>"$runtime/control"
    [[ $commit_diff == clean ]] || { echo "Clean commit required" >&2; exit 1; }
    commit=$(git -C "$root" rev-parse HEAD)
    revision=$("${remote[@]}" "cat /opt/hft/source-revision.txt")
    if [[ $revision != "$commit" ]]; then
      local runtime_digest guest_digest
      runtime_digest=$(git -C "$root" ls-tree -r HEAD -- CMakeLists.txt CMakePresets.json cmake cpp schemas scripts infra/vagrant requirements-ubuntu.txt | sha256sum | cut -d' ' -f1)
      guest_digest=$("${remote[@]}" "cat /opt/hft/source-runtime.txt 2>/dev/null" || true)
      [[ $guest_digest == "$runtime_digest" ]] || {
        echo "Guest runtime differs. Run bash infra/vagrant/refresh.sh" >&2
        exit 1
      }
    fi
    printf '%s\n' "$revision" >"$logs/guest-revision.txt"
    sha256sum "$spec" >"$logs/workload.sha256"
    "${remote[@]}" "timeout -k 3s 48s bash /opt/hft/infra/vagrant/guest.sh exchange session $run_id host-guest $view" \
      <"$runtime/control" 8>&- >"$logs/$tag-exchange.log" 2>&1 &
  else
    "${exchange_cpu[@]}" "$build/bin/local_exchange" --aeron-dir "$runtime/aeron" "${args[@]}" >"$logs/$tag-exchange.log" 2>&1 &
  fi
  local exchange=$!
  if [[ $topology == host-guest ]]; then
    for ((i=0; i<100; ++i)); do
      grep -qx 'DRIVER READY' "$logs/$tag-exchange.log" && break
      kill -0 "$exchange" || exit 1
      sleep .1
    done
    grep -qx 'DRIVER READY' "$logs/$tag-exchange.log"
  fi
  "${trader_cpu[@]}" "$build/bin/workload_trader" --aeron-dir "$trader_directory" "${args[@]}" --workload "$spec" "${tuning[@]}" \
    --metadata-out "$logs/$tag-metadata.txt" --results-dir "$logs/$tag-results" \
    --commit "$commit" --commit-diff "$commit_diff" >"$logs/$tag-trader.log" 2>&1 &
  local trader=$! sampler=
  if [[ -n ${view:-} ]]; then echo "$trader" >"$HFT_METRICS_DIR/service.pid"; fi
  if [[ ${HFT_RESEARCH_RESOURCES:-0} == 1 ]]; then
    local -a environment_args=()
    if [[ ${HFT_RESEARCH_HOST_ENVIRONMENT:-0} == 1 ]]; then
      environment_args=(--host-environment)
    fi
    python3 "$root/scripts/research_resources.py" "$driver" "$exchange" "$trader" \
      --aeron-reader "$build/bin/aeron_positions" --aeron-dir "$runtime/aeron" \
      "${trader_driver_args[@]}" "${environment_args[@]}" >"$logs/$tag-resources.jsonl" 2>"$logs/$tag-resources.err" &
    sampler=$!
  fi
  if [[ $scenario == overload ]]; then
    for ((i=0;i<100;++i)); do
      grep -q '^WORKLOAD READY' "$logs/$tag-trader.log" && break
      sleep 0.05
    done
    grep -q '^WORKLOAD READY' "$logs/$tag-trader.log" || { echo 'trader not ready' >&2; exit 1; }
    sleep 0.5
    signal_exchange STOP "$exchange" >"$logs/$tag-pause.log"
    if [[ -n $test_metrics_dir ]]; then
      "$build/bin/metrics_export" "$test_metrics_dir" >"$logs/live.prom"
      grep -Eq '^hft_commands_total\{service="local_exchange"\} [1-9][0-9]*$' "$logs/live.prom"
      # The collector exits unsuccessfully while both services are running.
      if "$build/bin/metrics_export" "$test_metrics_dir/missing"; then exit 1; fi
    fi
    sleep 1.5
    signal_exchange CONT "$exchange" >>"$logs/$tag-pause.log"
  fi
  local status=0
  if [[ $topology == host-guest ]]; then
    local finished
    wait -n -p finished "$trader" "$exchange" || status=$?
    if [[ ${finished:-} != "$trader" ]]; then
      echo "$tag: guest exchange ended before trader (status $status)" >&2
      exit 1
    fi
  else
    wait "$trader" || status=$?
  fi
  [[ $status == 0 ]] || { echo "$tag: trader status $status" >&2; exit 1; }
  if [[ $topology == host-guest ]]; then
    echo stop >&8
    exec 8>&-
  else
    kill -TERM "$exchange"
  fi
  status=0; wait "$exchange" || status=$?
  if [[ $topology == host-guest ]]; then
    "${remote[@]}" "cat /tmp/$run_id/driver.log" >"$logs/guest-driver.log"
  fi
  [[ $status == 0 ]] || { echo "$tag: exchange status $status (resting orders?)" >&2; exit 1; }
  if [[ -n $sampler ]]; then
    wait "$sampler" || { echo "$tag: resource sampler failed; see $tag-resources.err" >&2; exit 1; }
    [[ -s $logs/$tag-resources.jsonl ]] || { echo "$tag: resource sampler produced no evidence" >&2; exit 1; }
  fi
  # Measured runs never stream: the event tap (issue #72) must be off.
  if [[ -n ${view:-} ]]; then
    grep -q '^EXCHANGE EVENT TAP' "$logs/$tag-exchange.log"
  elif grep -q '^EXCHANGE EVENT TAP' "$logs/$tag-exchange.log"; then
    echo "$tag: event tap enabled in a workload run" >&2; exit 1
  fi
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
  [[ $(grep -c '^histogram=' "$results/histograms.txt") == 13 ]] ||
    { echo "$tag: histograms.txt does not hold 13 histograms" >&2; exit 1; }
  for name in response.all service.all response.accepted response.cancelled response.rejected \
              service.accepted service.cancelled service.rejected ack.accepted fill.partial fill.final sendLag offer; do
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
  diagnostic)
    # Evidence only: run first already reconciled processes, invariants and
    # histograms. Overload counters are what a diagnosis reads.
    ;;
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
