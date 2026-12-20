#!/usr/bin/env bash
# Refresh a task-owned, already provisioned guest without deleting build caches.
set -euo pipefail
cd "$(dirname "$0")"
export HFT_TOPOLOGY=host-guest
exec 9<Vagrantfile
flock -n 9 || exit 1
[[ -s .vagrant/known_hosts && -s .vagrant/machines/exchange/libvirt/id ]]
[[ -z $(git status --porcelain) ]] || { echo "Clean checkout required" >&2; exit 1; }
config=$(mktemp)
trap 'rm -f "$config"' EXIT
timeout 15s vagrant ssh-config exchange >"$config"
remote=(ssh -T -F "$config" -oBatchMode=yes -oConnectTimeout=5 -oStrictHostKeyChecking=yes
  -oUserKnownHostsFile="$PWD/.vagrant/known_hosts" exchange)
revision=$(git rev-parse HEAD)
runtime_digest=$(git -C ../.. ls-tree -r HEAD -- CMakeLists.txt CMakePresets.json cmake cpp schemas scripts infra/vagrant requirements-ubuntu.txt | sha256sum | cut -d' ' -f1)
"${remote[@]}" 'cd /opt/hft && echo building > source-revision.txt && echo building > source-runtime.txt'
# Keep unchanged source timestamps so an incremental refresh reuses objects.
git -C ../.. ls-files -z | rsync -rc --from0 --files-from=- \
  -e "ssh -F $config -oBatchMode=yes -oConnectTimeout=5 -oStrictHostKeyChecking=yes -oUserKnownHostsFile=.vagrant/known_hosts" \
  ../../ exchange:/opt/hft/
"${remote[@]}" 'cd /opt/hft && .tools/cmake-3.31.6-linux-x86_64/bin/cmake --build --preset release --parallel 2 --target local_exchange scripted_trader local_trading_peer aeronmd_s event_tap_reader metrics_export aeron_positions'
printf '%s\n' "$revision" | "${remote[@]}" 'cat > /opt/hft/source-revision.txt'
printf '%s\n' "$runtime_digest" | "${remote[@]}" 'cat > /opt/hft/source-runtime.txt'
