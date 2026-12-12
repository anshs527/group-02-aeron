#!/usr/bin/env bash
set -euo pipefail
case ${1:-} in
  exchange) local_ip=192.168.249.11 peer_ip=192.168.249.12 ;;
  trader) local_ip=192.168.249.12 peer_ip=192.168.249.11 ;;
  *) exit 2 ;;
esac
nic=$(ip -4 -o addr show | awk -v ip="$local_ip" 'index($4, ip "/") == 1 {print $2}')
management=$(ip -4 route show default | awk 'NR == 1 {print $5}')
[[ -n $nic && -n $management && $nic != "$management" ]]
sudo ip route replace "$peer_ip/32" via 192.168.249.1 dev "$nic" onlink src "$local_ip"
read -r low high </proc/sys/net/ipv4/ip_local_port_range
[[ $low == 32768 && $high == 60999 ]]
bash /opt/hft/infra/vagrant/provision.sh
