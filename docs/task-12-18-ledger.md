# Host-to-guest execution ledger

Baseline ffacf5a, clean before build. GitHub issue inventory via
`gh issue list --state all --limit 100` on Dec 18. Closed #26, #31–33,
#35. Open #34 (cloud validation excluded), #36 (demo).

|Task|Needs|Gate and component|State|
|---|---|---|---|
|T01|—|Release unit/integration and IPC smoke|Passed|
|T02|—|Host capacity and private subnet|Passed|
|T03|1,2|Vagrant one guest, SSH, native release, UDP both ways|Provisioning|
|T04|3|Bounded lifecycle and cleanup|In progress|
|T05|4|UDP acceptance, failure and restart|Pending|
|T06|4|Viewer live tap and reconnect|Pending|
|T07|1|Timing dictionary and correlation|Pending|
|T08|7|Histogram accounting and overhead|Pending|
|T09|4,7|Both roles sampled and reconciled|Pending|
|T10|4,8,9|Experiment backend and regression|Pending|
|T11|6,10|Live and saved metrics|Pending|
|T12|5,10,11|Repeated release trials and sweep|Pending|
|T13|1–12|CI presets, demo, review and report|Pending|

## Inventory

Vagrant 2.4.9 and libvirt plugin 0.12.2 available, pinned box cached.
Host Ubuntu 26.04.1 x86_64, 22 available CPUs, 16 GiB available RAM,
735 GiB disk free. KVM ACL rw and system libvirt lists no domains.
Only default libvirt network active. No overlapping 192.168.249.0/24
route. Allocate 2 vCPUs and 4096 MiB. Local probes in build/audit/preflight.

Aeron 1.48.0 native driver per role. Commands 2001/2003 to exchange
18001/18003, events 2002/2004 to trader 18002/18004. Market data
3001/3002. Existing guest.sh and acceptance.sh cover happy, no-peer,
disconnect-after-command, slow-consumer, stalled-consumer, loss and
reorder. Last two require guest tc and reorder uses a Python probe.
scripts/experiment.py and local_workload.sh launch IPC and reconcile
trader sent/events against exchange stop with zero resting orders.
Reuse HdrHistogram_c 0.12.1, SBE 1.35.0 and GoogleTest 1.16.0.
scripts/replay_live.py serves viewer/ with opt-in tap outside measured runs.

CI uses cmake --preset PRESET, cmake --build --preset PRESET and
ctest --preset PRESET with unit and integration labels for debug,
release and asan.

At ffacf5a, cmake --preset release and cmake --build --preset release -j6
passed (build/audit/config and build). bash scripts/ipc_smoke.sh build/release
happy passed, 1,100 replies (build/audit/smoke). ctest --preset release
started before source changes (build/audit/tests). Baseline spec seed 22,
two clients, 500/s, 2 s warmup, 10 s measurement and 2 s drain.

Baseline result 77/77 passed (28 unit and 49 integration, 147.13 s).
At d78696d both Vagrant configurations validated. Ran bash prepare.sh,
then HFT_TOPOLOGY=host-guest vagrant up exchange --provider=libvirt
from infra/vagrant. Logs in build/audit/up. Domain vagrant_exchange,
40 GiB virtual disk, Ubuntu 24.04.5 x86_64, 2 GiB /dev/shm.
Host virbr2 .1 and guest ens6 .11 on isolated 192.168.249.0/24
exchanged a random UDP token with Python sockets (.11:38051 to
.1:60353 and back). Management via vagrant-libvirt. SSH trust on
first use with subsequent strict verification. No host packages changed.
After adding the backend, bash -n exposed quoting in remote revision
check. Moved comparison to host and rechecked syntax. Default bash
scripts/local_workload.sh build/release steady passed (677 sent,
1307 events, build/audit/ipc-regression2). Next sync committed scripts
after provisioning and run host-guest acceptance.
