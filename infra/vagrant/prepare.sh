#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
source_dir="$PWD/.vagrant/source"
[[ ! -e $source_dir ]] || { echo "Source snapshot already exists. See README.md." >&2; exit 1; }
[[ $(uname -sm) == 'Linux x86_64' && -r /dev/kvm && -w /dev/kvm ]]
vagrant --version | grep -Fx 'Vagrant 2.4.9'
vagrant plugin list | grep -E '^vagrant-libvirt \(0\.12\.2([,)]|$)'
virsh -c qemu:///system domcapabilities --virttype kvm >/dev/null
routes=$(ip -4 route show match 192.168.249.0/24)
subroutes=$(ip -4 route show root 192.168.249.0/24)
if grep -qvE '^(default |$)' <<<"$routes" || [[ -n $subroutes ]]; then
  echo "Private subnet conflicts with an existing host route" >&2
  exit 1
fi
mkdir -p "$source_dir"
cd ../..
git ls-files --cached --others --exclude-standard -z |
  tar --null --no-recursion --files-from=- -cf - |
  tar -xf - -C "$source_dir"
git rev-parse HEAD >"$source_dir/source-revision.txt"
git status --porcelain >>"$source_dir/source-revision.txt"
