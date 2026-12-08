#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(realpath "${1:-$root/build/debug}")
mkdir -p "$build/logs"
log=$(mktemp "$build/logs/udp-netem.XXXXXXXX.log")
echo "UDP netem log: $log"
# Configure only the loopback device created with this disposable namespace.
unshare --user --map-root-user --net -- bash -es -- "$root" "$build" <<'NAMESPACE' 2>&1 | tee "$log"
set -o pipefail
root=$1
build=$2
ip link set lo up

tc qdisc add dev lo root netem loss random 10% seed 42
tc qdisc show dev lo
bash "$root/scripts/local_trading.sh" "$build" happy udp
loss_stats=$(tc -s qdisc show dev lo)
printf '%s\n' "$loss_stats"
if ! grep -Eq 'dropped [1-9][0-9]*' <<<"$loss_stats"; then
  echo 'No packet loss recorded during the trading run' >&2
  exit 1
fi

tc qdisc del dev lo root
tc qdisc add dev lo root netem delay 8ms reorder 100% gap 2 seed 42
tc qdisc show dev lo
# Verify the configured path actually delivers datagrams out of send order.
python3 - <<'PY'
import socket

with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver, \
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
    receiver.bind(("127.0.0.1", 0))
    receiver.settimeout(1)
    sent = list(range(8))
    for sequence in sent:
        sender.sendto(bytes([sequence]), receiver.getsockname())
    received = [receiver.recv(1)[0] for _ in sent]
    if sorted(received) != sent or received == sent:
        raise SystemExit(f"Expected reordered delivery, received {received}")
    print(f"Reorder probe sent={sent} received={received}")
PY
tc -s qdisc show dev lo
bash "$root/scripts/local_trading.sh" "$build" happy udp
tc -s qdisc show dev lo
NAMESPACE
