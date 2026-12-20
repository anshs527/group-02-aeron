#!/usr/bin/env bash
set -euo pipefail
umask 077
role=$1 scenario=$2 run=$3
preset=debug
host_guest=0
if [[ ${4:-} == host-guest ]]; then
  host_guest=1
  preset=release
fi
if [[ $host_guest == 1 && $role == trader ]]; then
  cd "$(dirname "$0")/../.."
else
  cd /opt/hft
fi
state="/tmp/$run"
mkdir -p "$state"
runtime=$(mktemp -d "/dev/shm/hft-$role.XXXXXXXX")
demo_dir=
driver= service= monitor= impaired_nic=
cleanup() {
  local status=$?
  trap - EXIT
  for pid in "$monitor" "$service" "$driver"; do
    if [[ -n $pid ]]; then kill -TERM "$pid" 2>/dev/null || true; fi
  done
  if [[ -n $impaired_nic ]]; then
    stats=$(sudo -n tc -s qdisc show dev "$impaired_nic") || status=1
    printf '%s\n' "$stats"
    if [[ $scenario == loss ]] && ! grep -Eq 'dropped [1-9][0-9]*' <<<"$stats"; then
      echo "No drops recorded during the trading run" >&2
      status=1
    fi
    sudo -n tc qdisc del dev "$impaired_nic" root || status=1
    if sudo -n tc qdisc show dev "$impaired_nic" | grep -q '^qdisc netem '; then
      echo "netem remains after cleanup" >&2
      status=1
    fi
  fi
  wait || true
  if [[ -n $demo_dir ]]; then
    rm -f -- "$demo_dir/driver.path" "$demo_dir/service.pid" "$demo_dir/exchange.tap" "$demo_dir/local_exchange.v1"
    rmdir "$demo_dir"
  fi
  rm -rf -- "$runtime"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 143' TERM
trap 'exit 130' INT
exchange=192.168.249.11 trader=192.168.249.12
if [[ $host_guest == 1 ]]; then trader=192.168.249.1; fi
local_ip=$exchange peer_ip=$trader
if [[ $role == trader ]]; then local_ip=$trader peer_ip=$exchange; fi
route=$(ip route get "$peer_ip" from "$local_ip")
printf '%s\n' "$route"
if [[ $role == exchange && ( $scenario == loss || $scenario == reorder ) ]]; then
  nic=$(awk 'NR == 1 {for (i=1; i<NF; i++) if ($i == "dev") print $(i+1)}' <<<"$route")
  [[ -n $nic && $nic != lo ]]
  ip -4 -o address show dev "$nic" | grep -F " $local_ip/"
  management_nic=$(ip -4 route show default | awk 'NR == 1 {print $5}')
  [[ -n $management_nic && $nic != "$management_nic" ]]
  if [[ $scenario == loss ]]; then
    sudo -n tc qdisc add dev "$nic" root netem loss random 10%
  else
    sudo -n tc qdisc add dev "$nic" root netem delay 8ms reorder 100% gap 2
  fi
  impaired_nic=$nic
  sudo -n tc qdisc show dev "$nic"
fi
if [[ $scenario == reorder ]]; then
  python3 infra/vagrant/reorder_probe.py "$role" "$local_ip" "$peer_ip"
fi
ip -br address
uname -a
nproc
free -m
df -h . /dev/shm
timedatectl show -p NTPSynchronized || true
if [[ $scenario == workload ]]; then
  date -u +%s.%N
  if command -v chronyc >/dev/null; then chronyc tracking || true; fi
fi
fixture=tests/fixtures/acceptance/partial_fill_then_cancel.txt
sha256sum "$fixture"
if [[ $scenario == workload ]]; then preset=release; fi
cat "build/$preset/dependency-manifest.txt"
echo "AERON_DIR=$runtime"
export AERON_DIR="$runtime" AERON_THREADING_MODE=SHARED AERON_SPIES_SIMULATE_CONNECTION=false
export AERON_TERM_BUFFER_LENGTH=65536 AERON_RCV_INITIAL_WINDOW_LENGTH=16384
build="build/$preset/bin"
"$build/aeronmd_s" >"$state/driver.log" 2>&1 &
driver=$!
for ((i=0; i<100; i++)); do
  kill -0 "$driver"
  [[ ! -s $runtime/cnc.dat ]] || break
  sleep .1
done
[[ -s $runtime/cnc.dat ]]
startup_ms=10000 timeout_ms=5000
if [[ $scenario == no-peer ]]; then startup_ms=1000; timeout_ms=1000; fi
if [[ $role:$scenario == trader:disconnect-after-command ]]; then timeout_ms=1000; fi
args=(--aeron-dir "$runtime" --startup-timeout-ms "$startup_ms" --timeout-ms "$timeout_ms"
  --a-command-channel "aeron:udp?endpoint=$exchange:18001|interface=$local_ip"
  --a-event-channel "aeron:udp?endpoint=$trader:18002|interface=$local_ip"
  --b-command-channel "aeron:udp?endpoint=$exchange:18003|interface=$local_ip"
  --b-event-channel "aeron:udp?endpoint=$trader:18004|interface=$local_ip")
printf '%s\n' "${args[@]}"
case "$role:$scenario" in
  exchange:session)
    if [[ -n ${5:-} ]]; then
      [[ $5 =~ ^hft-[a-z0-9_]{8}$ ]] || exit 2
      mkdir -m 700 "/dev/shm/$5"
      demo_dir="/dev/shm/$5"
      printf '%s\n' "$runtime" >"$demo_dir/driver.path"
      export HFT_STAGE_TIMING=1
      export HFT_METRICS_DIR="$demo_dir"
      args+=(--event-tap "$demo_dir/exchange.tap")
    fi
    echo "DRIVER READY"
    "$build/local_exchange" "${args[@]}" &
    ;;
  exchange:workload)
    "$build/local_exchange" "${args[@]}" &
    ;;
  trader:workload)
    if [[ ${4:-} == host-guest ]]; then shift; fi
    seed=$4 idle=$5 drain=$6
    [[ $seed =~ ^(22|23|24|25|26|27)$ && $idle =~ ^(yield|spin)$ ]]
    [[ $drain =~ ^([1-9]|[1-5][0-9]|6[0-4])$ ]]
    sed "s/^seed=22$/seed=$seed/" configs/baseline.spec >"$state/workload.spec"
    if [[ $host_guest == 1 ]]; then
      revision=$(git rev-parse HEAD)
    else
      read -r revision <source-revision.txt
    fi
    "$build/workload_trader" "${args[@]}" --workload "$state/workload.spec" --commit "$revision" \
      --idle-strategy "$idle" --drain-cap "$drain" --results-dir "$state/results" &
    ;;
  exchange:no-peer)
    "$build/local_exchange" "${args[@]}" &
    ;;
  exchange:disconnect-after-command)
    "$build/local_trading_peer" "$scenario" "${args[@]}" &
    ;;
  exchange:happy|exchange:loss|exchange:reorder)
    "$build/local_exchange" "${args[@]}" --fixture "$fixture" &
    ;;
  exchange:slow-consumer|exchange:stalled-consumer)
    HFT_TEST_TRACE_EVENT_BACKPRESSURE=1 "$build/local_exchange" "${args[@]}" &
    service=$!
    "$build/local_trading_peer" monitor-event-window "${args[@]}" &
    monitor=$!
    ;;
  trader:slow-consumer|trader:stalled-consumer)
    "$build/local_trading_peer" "remote-$scenario" "$state/control.log" "${args[@]}" &
    ;;
  trader:happy|trader:disconnect-after-command|trader:loss|trader:reorder)
    "$build/scripted_trader" "${args[@]}" --fixture "$fixture" &
    ;;
esac
if [[ -z $service ]]; then service=$!; fi
if [[ -n $demo_dir ]]; then echo "$service" >"$demo_dir/service.pid"; fi
if [[ $role:$scenario == exchange:session ]]; then
  while kill -0 "$service" 2>/dev/null; do
    if read -r -t .2 instruction; then
      [[ $instruction == stop ]] || exit 1
      kill -TERM "$service"
      break
    else
      (( $? > 128 )) || exit 1
    fi
  done
fi
if [[ $role == exchange && $scenario =~ ^(happy|loss|reorder|slow-consumer|workload)$ ]]; then
  while kill -0 "$service" 2>/dev/null && [[ ! -e $state/stop ]]; do sleep .1; done
  if [[ -e $state/stop ]]; then kill -TERM "$service"; fi
fi
status=0
wait "$service" || status=$?
service=
exit "$status"
