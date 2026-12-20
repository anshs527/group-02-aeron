# Host-to-guest execution ledger

Baseline ffacf5a, clean before build. GitHub issue inventory via
`gh issue list --state all --limit 100` on Dec 18. Closed #26, #31–33,
#35. Open #34 (cloud validation excluded), #36 (demo).

|Task|Needs|Gate and component|State|
|---|---|---|---|
|T01|—|Release unit/integration and IPC smoke|Passed|
|T02|—|Host capacity and private subnet|Passed|
|T03|1,2|Vagrant one guest, SSH, native release, UDP both ways|Passed · d78696d, 6743660|
|T04|3|Bounded lifecycle and cleanup|Passed · 05a8a34, a1b5a31|
|T05|4|UDP acceptance, failure and restart|Seven UDP cases and fault tests passed · 9ecfa6b, a1b5a31. Guest market-data IPC 3/3 passed|
|T06|4|Viewer live tap and reconnect|Passed · fcd900b and viewer follow-up|
|T07|1|Timing dictionary and correlation|Reviewed · 9ecfa6b, 6743660|
|T08|7|Histogram accounting and overhead|Passed · 6743660. Guest stages optional|
|T09|4,7|Both roles sampled and reconciled|Sampled · fcd900b, 6743660. Aeron lag unavailable|
|T10|4,8,9|Experiment backend and regression|Passed · 05a8a34, a1b5a31|
|T11|6,10|Live and saved metrics|Verified · 6743660 and viewer follow-up|
|T12|5,10,11|Repeated release trials and sweep|See report · a1b5a31|
|T13|1–12|CI presets, demo, review and report|See report and EXTENSIONS.md|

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
1307 events, build/audit/ipc-regression2). Subsequent guest synchronization and acceptance are recorded below.

## Verification and repairs

Evidence paths are relative to build/audit unless specified. Commands and
setup are in [the demo guide](host-guest.md). All GitHub actions were reads.

- T03. Vagrant up returned zero (up). Host GCC 15.2 and guest GCC 13.3,
  same Java and pinned dependency manifest. Repeated guest refresh passed
  (refresh3, refresh4). Management and data NICs are separate.
- T04–T05. HFT_TOPOLOGY=host-guest bash infra/vagrant/acceptance.sh
  with all seven scenarios passed (happy, scenarios, per-scenario logs).
  The merged workload 22 yield 64 case passed (final-acceptance). Preserved
  both original shell workflows using separate session and workload cases.
  Power and cloud operations remain outside the browser.
- T04. lifecycle1 and lifecycle2 show explicit stop, post-stop shows a fresh
  happy run. SSH and driver failure stubs exercised startup cleanup. Forced
  service exits used pidfds checked against the test run and executable.
  After early exit detection was added, recheck-results captured both failures.
  Reproduction harnesses in build/audit are local evidence only.
- T06, T09, T11. build/sessions/hft-gb3j3iaj contains the full event stream,
  host and guest resource series, state and workload evidence. Bounded replay
  trims earlier events at the browser. Guest stages reconcile at 6649
  dispatches and matches, 13573 publications. The saved viewer retains
  last active RSS. The launcher rejects missing demo telemetry.
- T07–T08. Synthetic publication boundaries, repeated and partial fill
  tests, histogram round trip and allocation checks passed. Added new
  histograms alongside the original scheduled-cohort distributions.
- T10–T12. Initial campaign 9ecfa6b (results, campaign-1_r31gj_) preceded
  fill instrumentation. Reported campaign uses a1b5a31, with the dashboard
  disabled. See the report for quantiles and paired diagnostics.
- T13. ASan initially used an older binary with the 13-histogram launcher,
  failing four workload tests and diagnosis smoke. Rebuilt the three presets
  and reran ctest --preset PRESET -j3 (review-asan, review-debug,
  review-release). 78/78 passed on each before adding session API tests.
  No tests were loosened.

## Final checkpoint

The guest release build ran ipc_market_data, ipc_market_data_consumer and
md_recovery_capture. All three passed (guest-md). Host browser verification
at 4e361f2 used session hft-ltje7sm4. verified-ui and saved-ui captured
both widths. Process fault logs are under exit-host, exit-guest, recheck-host
and recheck-guest. Reproduction and per-trial results are in
[the report](../report-2026-12-18.md). T13 architecture review is in
[EXTENSIONS.md](../EXTENSIONS.md). No extension is approved for implementation.

Release, debug and ASan each passed 79/79 at 4e361f2. The seven
host-to-guest acceptance scenarios passed again at that revision.
Evidence is in build/audit/verified-* and build/audit/last-udp.
The guest remains running with the tested source revision. No task
exchange, tap reader or native driver remained active at closeout.
