# Single guest on Linux

The laptop runs the workload trader, its native Aeron driver and the viewer.
The Ubuntu guest runs local_exchange (gateway and matcher in one process)
and a second native driver. The private network has forwarding disabled.

```text
host .1   -- UDP 18001/18003, streams 2001/2003 --> guest .11
          <- UDP 18002/18004, streams 2002/2004 ---
host      -- SSH over vagrant-libvirt -----------> guest
browser   -- loopback port 8072 -----------------> host relay
```

Start with a clean checkout and the pinned prerequisites in
[the VM guide](../../infra/vagrant/README.md). Check KVM access, system
libvirt, CPU and free RAM (allow 2 vCPUs and 4 GiB plus host headroom),
space for a 40 GiB sparse disk, and no conflicting 192.168.249.0/24
or management subnet. The pinned box already exists on the test host.

```bash
free -h
df -h . /dev/shm
ip -4 route
virsh -c qemu:///system list --all
virsh -c qemu:///system net-list --all
cmake --preset release
cmake --build --preset release -j4
(
  cd infra/vagrant
  export HFT_TOPOLOGY=host-guest
  bash prepare.sh
  vagrant up exchange --provider=libvirt
  vagrant ssh-config exchange >.vagrant/ssh
  ssh -F .vagrant/ssh -oStrictHostKeyChecking=accept-new \
    -oUserKnownHostsFile="$PWD/.vagrant/known_hosts" exchange 'ip -4 route'
)
HFT_TOPOLOGY=host-guest bash infra/vagrant/acceptance.sh happy
python3 scripts/host_session.py start
```

Open http://127.0.0.1:8072/ during the bounded demo. In another terminal
use `python3 scripts/host_session.py status` or `python3 scripts/host_session.py stop`.
After completion use `python3 scripts/host_session.py view` for the last session
or append its hft- identifier. Stop the historical viewer with Ctrl+C.
The CLI owns the processes. A disconnected browser can reconnect using SSE.
A diagnostic demo includes tap and collector overhead. Run the comparison
separately with `python3 scripts/host_campaign.py`. Each invocation creates a
new build/release/campaign-* directory. Check results.jsonl and per-trial
first-results/histograms.txt, metadata and logs. No automated tuning.

For subsequent commits rebuild the host and run `bash infra/vagrant/refresh.sh`
on this task-owned guest. It overlays tracked files and rebuilds guest targets.
A failed refresh leaves the revision marked building until a successful retry.
If SSH verification fails, verify the guest identity through libvirt before
updating the pin. To power off only this guest after stopping workloads,
in infra/vagrant run `HFT_TOPOLOGY=host-guest vagrant halt exchange`.
The working guest was left running.

Session evidence lives in build/sessions/hft-*/. Each role emits one JSON
sample per second with a local monotonic timestamp, CPU utilization and
steal from /proc/stat deltas, MemAvailable and service RSS in KiB, service
context switches, cumulative interface counters and per-second deltas.
Counter decreases suppress that interval. Interface totals include all
traffic on the selected private interface. Service totals are the existing
Prometheus counters. Missing readings are unavailable. Whole-run accepted
RTT uses [the timing contract](../experiments/measurement.md). Samples include startup
and cleanup, while the final summary excludes warmup. No cross-clock
subtraction. The demo includes dispatch, matching and event publication histograms
from the guest steady clock. CPU0 frequency and thermal zone 0 are optional
raw Linux readings. Treat physically impossible temperatures as invalid.
Aeron lag, thermal attribution and one-way latency remain unavailable. Cloud and independent-machine validation,
Azure and autonomous optimization are deferred.

## Acceptance and troubleshooting

Run from the repository root with the guest running and no other session.
The loss and reorder cases temporarily apply netem on the guest data NIC.

```bash
for scenario in happy no-peer disconnect-after-command slow-consumer stalled-consumer loss reorder; do
  HFT_TOPOLOGY=host-guest bash infra/vagrant/acceptance.sh "$scenario" || break
done
HFT_TOPOLOGY=host-guest bash infra/vagrant/acceptance.sh workload 22 yield 64
HFT_TOPOLOGY=host-guest bash scripts/local_workload.sh build/release steady
bash scripts/local_workload.sh build/release steady
```

A host-guest session checks the host key, routes and source revision before
launch. A driver readiness failure leaves driver.log in the trial directory.
For an early guest exit inspect first-exchange.log and launcher.err. The
launcher watches both children and bounds the remote lifetime with timeout.
A new invocation has a fresh driver directory and order state. Use the
session ID printed at startup to open a specific historical session.
The viewer displays last active samples on completion. The two sides
sample independently, including cleanup. Their instantaneous rates may differ.
Final command and event totals come from the reconciled workload metadata.
