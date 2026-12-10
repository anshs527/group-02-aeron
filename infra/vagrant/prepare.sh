#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
source_dir="$PWD/.vagrant/source"
[[ ! -e $source_dir && ! -L $source_dir ]] || { echo "Source snapshot already exists. See README.md." >&2; exit 1; }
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
mkdir -p "${source_dir%/*}"
stage_dir=$(mktemp -d "${source_dir}.XXXXXXXX")
trap 'rm -rf -- "$stage_dir"' EXIT
cd ../..
git ls-files --cached --others --exclude-standard -z |
  while IFS= read -r -d '' path; do
    if [[ -e $path || -L $path ]]; then
      printf '%s\0' "$path"
    fi
  done |
  tar --null --no-recursion --files-from=- -cf - |
  tar -xf - -C "$stage_dir"
revision_file="$stage_dir/source-revision.txt"
if [[ -e $revision_file || -L $revision_file ]]; then
  echo "Cannot prepare snapshot: source-revision.txt is reserved for snapshot metadata." >&2
  exit 1
fi
git rev-parse HEAD >"$revision_file"
git status --porcelain >>"$revision_file"
mv -nT -- "$stage_dir" "$source_dir"
[[ ! -d $stage_dir ]] || { echo "Source snapshot already exists. See README.md." >&2; exit 1; }
trap - EXIT
