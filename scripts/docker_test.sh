#!/usr/bin/env bash
# Run the CI checks inside the docker/Dockerfile toolchain.
# Usage: bash scripts/docker_test.sh [debug|release|asan]   (default debug)
#        bash scripts/docker_test.sh shell                  (interactive shell)
# Builds into build/<preset> of this checkout as the calling user.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mode=${1:-debug}
case $mode in debug | release | asan | shell) ;; *) echo "usage: $0 [debug|release|asan|shell]" >&2; exit 2 ;; esac
image=hft-test:local
docker build --platform linux/amd64 -f "$root/docker/Dockerfile" -t "$image" "$root"
run=(docker run --rm --platform linux/amd64 --user "$(id -u):$(id -g)" --shm-size=1g
  -e TF_DATA_DIR=/tmp/terraform -v "$root:/src" -w /src)
if [[ $mode == shell ]]; then
  exec "${run[@]}" -it "$image" bash
fi
exec "${run[@]}" "$image" bash -euo pipefail -c '
preset=$1
mkdir -p "build/$preset/logs"
bash scripts/format.sh --check
cmake --preset "$preset" -DHFT_REQUIRE_REPLAY_TESTS=ON 2>&1 | tee "build/$preset/logs/configure.log"
cmake --build --preset "$preset" 2>&1 | tee "build/$preset/logs/build.log"
ctest --preset "$preset" -L unit
timeout --kill-after=5s 180s ctest --preset "$preset" -L integration
cd infra/terraform
terraform init -backend=false -lockfile=readonly -input=false
terraform fmt -check -recursive
terraform validate
terraform test
echo "DOCKER CHECKS OK $preset"
' _ "$mode"
