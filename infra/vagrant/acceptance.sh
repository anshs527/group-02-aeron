#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
scenario=${1:-happy}
case "$scenario" in happy|no-peer|disconnect-after-command|slow-consumer|stalled-consumer|loss|reorder|workload) ;; *) exit 2 ;; esac
guest_args=
if [[ $scenario == workload ]]; then
  seed=${2:-22} idle=${3:-yield} drain=${4:-64}
  [[ $seed =~ ^(22|23|24|25|26|27)$ && $idle =~ ^(yield|spin)$ ]]
  [[ $drain =~ ^([1-9]|[1-5][0-9]|6[0-4])$ ]]
  guest_args=" $seed $idle $drain"
fi
export PYTHONDONTWRITEBYTECODE=1
host_logs=$(mktemp -d "${TMPDIR:-/tmp}/hft-vm.XXXXXXXX")
run=${host_logs##*/}
echo "VM acceptance logs: $host_logs"
exec 9<Vagrantfile
flock -n 9
topology=${HFT_TOPOLOGY:-two-guest}
[[ $topology == two-guest || $topology == host-guest ]] || exit 2
if [[ $topology == host-guest ]]; then
  [[ ${HFT_GCP:-0} == 0 && -s .vagrant/known_hosts ]]
  timeout 15s vagrant ssh-config exchange >"$host_logs/exchange.ssh"
  remote() {
    if [[ $1 == trader ]]; then
      timeout --kill-after=3s 65s bash -c "$2"
    else
      timeout --kill-after=3s 65s ssh -F "$host_logs/exchange.ssh" -o BatchMode=yes \
        -o StrictHostKeyChecking=yes -o UserKnownHostsFile="$PWD/.vagrant/known_hosts" -T exchange "$2"
    fi
  }
  ip -4 route get 192.168.249.11 | grep -F 'src 192.168.249.1 '
  remote exchange "ip -4 route get 192.168.249.1" | grep -F 'src 192.168.249.11 '
elif [[ ${HFT_GCP:-0} == 1 ]]; then
  : "${HFT_PROJECT:?}" "${HFT_EXPERIMENT:?}"
  gcp_ssh() {
    timeout --kill-after=3s 65s gcloud compute ssh "$HFT_EXPERIMENT-$1" --project="$HFT_PROJECT" \
      --zone=us-central1-a --tunnel-through-iap --quiet --command="$2"
  }
  remote() { gcp_ssh "$@"; }
  date -u >"$host_logs/host.log"
  for role in exchange trader; do
    gcloud compute instances describe "$HFT_EXPERIMENT-$role" --zone=us-central1-a \
      --project="$HFT_PROJECT" --format='yaml(name,zone,machineType,disks,networkInterfaces)' >>"$host_logs/host.log"
  done
  remote exchange 'cat /opt/hft/source-revision.txt' >"$host_logs/exchange-source.txt"
  if [[ $scenario == workload ]]; then
    remote trader 'cat /opt/hft/source-revision.txt' >"$host_logs/trader-source.txt"
    cmp "$host_logs/exchange-source.txt" "$host_logs/trader-source.txt"
  fi
  cat "$host_logs/exchange-source.txt" >>"$host_logs/host.log"
else
{
  date -u
  uname -a
  vagrant --version
  vagrant plugin list
  vagrant box list
  virsh -c qemu:///system version
  vagrant status
  cat .vagrant/source/source-revision.txt
} >"$host_logs/host.log" 2>&1
chmod 700 "$host_logs"
for role in exchange trader; do
  if [[ $role == trader && $scenario == no-peer ]]; then continue; fi
  timeout 15s vagrant ssh-config "$role" >"$host_logs/$role.ssh"
done
remote() {
  timeout --kill-after=3s 65s ssh -F "$host_logs/$1.ssh" -o BatchMode=yes -T "$1" "$2"
}
fi
exchange_command="timeout --kill-after=5s 55s bash /opt/hft/infra/vagrant/guest.sh exchange $scenario $run"
trader_script=/opt/hft/infra/vagrant/guest.sh
if [[ $topology == host-guest ]]; then
  exchange_command+=" host-guest"
  trader_script=./guest.sh
  guest_args=" host-guest$guest_args"
fi
run_exchange() {
  if [[ $scenario == slow-consumer || $scenario == stalled-consumer ]]; then
    local -a statuses
    set +e
    remote exchange "$exchange_command" 2>&1 |
      tee "$host_logs/exchange.log" |
      remote trader "umask 077; mkdir -p /tmp/$run && cat > /tmp/$run/control.log" >"$host_logs/relay.log" 2>&1
    statuses=("${PIPESTATUS[@]}")
    if ((statuses[1] || statuses[2])); then return 125; fi
    return "${statuses[0]}"
  fi
  remote exchange "$exchange_command" >"$host_logs/exchange.log" 2>&1
}
run_exchange &
exchange=$!
trader_status=0
if [[ $scenario != no-peer ]]; then
  remote trader "timeout --kill-after=5s 50s bash $trader_script trader $scenario $run$guest_args" \
    >"$host_logs/trader.log" 2>&1 || trader_status=$?
fi
stop_status=0
if [[ $scenario =~ ^(happy|loss|reorder|slow-consumer|workload)$ ]]; then
  remote exchange "touch /tmp/$run/stop" >>"$host_logs/host.log" 2>&1 || stop_status=$?
fi
exchange_status=0
wait "$exchange" || exchange_status=$?
printf 'scenario=%s exchange=%s trader=%s stop=%s\n' "$scenario" "$exchange_status" "$trader_status" "$stop_status" |
  tee "$host_logs/status.log"
collect_status=0
for role in exchange trader; do
  if [[ $role == trader && $scenario == no-peer ]]; then continue; fi
  remote "$role" "cat /tmp/$run/driver.log" >"$host_logs/$role-driver.log" 2>&1 || collect_status=$?
done
[[ $collect_status == 0 ]]
case "$scenario" in
  workload)
    [[ $exchange_status == 0 && $trader_status == 0 && $stop_status == 0 ]]
    remote trader "tar -C /tmp/$run -cf - workload.spec results" >"$host_logs/workload.tar" 2>"$host_logs/archive.log"
    tar -xOf "$host_logs/workload.tar" results/metadata.txt >"$host_logs/metadata.txt"
    PYTHONPATH=../.. python3 - "$host_logs/metadata.txt" "$host_logs/exchange.log" "$host_logs/workload.tar" "$idle" "$drain" <<'PYTHON'
from pathlib import Path
import sys
import tarfile
from optimizer.experiment import read_metadata, validate

metadata, exchange, archive, idle, drain = sys.argv[1:]
data = validate(read_metadata(Path(metadata)), (idle, int(drain)))
histograms = ["histograms.txt", "sendLag.hgrm", "offer.hgrm"]
histograms.extend(f"{kind}.{outcome}.hgrm" for kind in ("response", "service")
                  for outcome in ("all", "accepted", "cancelled", "rejected"))
with tarfile.open(archive) as evidence:
    for name in histograms:
        member = evidence.getmember(f"results/{name}")
        if not member.isfile() or member.size == 0:
            raise SystemExit(f"missing histogram evidence: {name}")
expected = f"EXCHANGE STOP commands={data['total.sent']} events={data['events']} resting=0"
if expected not in Path(exchange).read_text().splitlines():
    raise SystemExit("exchange totals differ from workload metadata")
PYTHON
    ;;
  happy|loss|reorder)
    [[ $exchange_status == 0 && $trader_status == 0 && $stop_status == 0 ]]
    grep -qx 'TRADER OK commands=3 events=5' "$host_logs/trader.log"
    grep -qx 'EXCHANGE STOP commands=3 events=5 resting=0' "$host_logs/exchange.log"
    grep -qx 'EXCHANGE BOOK OK steps=3' "$host_logs/exchange.log"
    if [[ $scenario == reorder ]]; then grep -q '^Reorder probe passed:' "$host_logs/trader.log"; fi
    ;;
  slow-consumer|stalled-consumer)
    [[ $trader_status == 0 ]]
    id=$(sed -n 's/^PEER event window exhausted clientOrderId=//p' "$host_logs/trader.log")
    [[ $id =~ ^[0-9]+$ ]]
    grep -qx "PEER OK remote-$scenario commands=$id" "$host_logs/trader.log"
    if [[ $scenario == slow-consumer ]]; then
      [[ $exchange_status == 0 && $stop_status == 0 ]]
      grep -qx "EXCHANGE REJECT BACKPRESSURED clientId=1 clientOrderId=$id" "$host_logs/exchange.log"
      grep -qx "EXCHANGE STOP commands=$id events=$id resting=0" "$host_logs/exchange.log"
    else
      [[ $exchange_status == 1 ]]
      grep -Eq "^EXCHANGE FAILED:.*publication timeout.*for command clientId=1 clientOrderId=$id$" "$host_logs/exchange.log"
    fi
    ;;
  no-peer)
    [[ $exchange_status == 1 ]]
    grep -qx 'EXCHANGE FAILED: startup timeout waiting for both client routes' "$host_logs/exchange.log"
    ;;
  disconnect-after-command)
    [[ $exchange_status == 0 && $trader_status == 1 ]]
    grep -q '^PEER OK received clientId=1 clientOrderId=101' "$host_logs/exchange.log"
    grep -q '^TRADER FAILED:.*timeout.*clientId=1 clientOrderId=101 outcome=unknown replies=0/1' "$host_logs/trader.log"
    ;;
esac
