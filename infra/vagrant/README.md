# Local UDP testbed

The candidate host profile is native x86-64 Ubuntu Linux with KVM and system
libvirt. Use Vagrant 2.4.9 and vagrant-libvirt 0.12.2. Install the OpenSSH client, rsync, and iproute2 on the host. Allow 4 logical CPUs and
8 GiB RAM for the two guests, plus host headroom. Budget 24 GiB of storage per
guest plus the shared box cache. Each guest gets 2 vCPUs and 4096 MiB RAM. The
provider uses the box disk geometry and the build is limited to two jobs.
ARM, WSL2, and other providers have no validation in this setup.

The inspected Ubuntu 26.04.1 x86-64 environment has a readable and writable
`/dev/kvm`. Vagrant and `virsh` are absent, so the system libvirt connection,
box boot, and guest resource budget remain unverified. Obtain explicit
authorization before host installation, box download, or VM provisioning.

## Bring-up

Check free RAM and storage with `free -h` and `df -h` on the libvirt storage
filesystem. Check CPU availability with `nproc`. Inspect `ip -4 route` and
`virsh -c qemu:///system net-list --all` for use of 192.168.249.0/24.
From this directory on an authorized host, run:

```sh
bash prepare.sh
vagrant up --provider=libvirt
vagrant status
```

Preparation captures the checkout revision and status and stages tracked files
and nonignored untracked files, including local edits. Review `git status --short`
before staging. Both guests receive that snapshot via rsync. Provisioning
installs Ubuntu packages and builds the trading targets in each guest. Retry
guest provisioning with `vagrant provision exchange trader` after correcting a
guest setup failure. Start a new snapshot after tearing down the previous run
and removing the disposable `.vagrant/source` directory.

The private libvirt data network has forwarding disabled. The provider's
management interface serves SSH and package downloads. Aeron uses the private
addresses with each service binding its own address as the channel interface.

| Receiver | Address | UDP ports | Streams |
| --- | --- | --- | --- |
| exchange | 192.168.249.11 | 18001, 18003 | 2001, 2003 |
| trader | 192.168.249.12 | 18002, 18004 | 2002, 2004 |

Allow return UDP control traffic on the data NIC. Each run creates its own
`/dev/shm/hft-ROLE.*` driver directory. The guest logs record the exact path,
interfaces, resource settings, fixture hash, and clock synchronization status.

## Acceptance and teardown

```sh
for scenario in happy no-peer disconnect-after-command slow-consumer stalled-consumer loss reorder; do
  bash acceptance.sh "$scenario" || exit
done
```

Each acceptance command prints its host log directory. Preserve all seven
directories with the provider and box details. A deadline watchdog firing is
a test failure. The timeout assertions use guest-local elapsed time. Treat
cross-guest clock offset as unknown unless measured and avoid interpreting
these runs as one-way latency measurements.

The consumer checks run a test-only publication monitor on the exchange guest.
The host relays its window samples and the exchange's backpressure trace to the
trader over SSH on the management network. The trader consumes replies only
after the matching backpressure marker in the slow case. The stalled case
requires a timeout for the same command ID on both sides.

The impairment cases apply netem on exchange egress after verifying the route
uses the private data NIC. The loss case requires a positive queue drop count
and a passing trading fixture. The reorder case adds a UDP probe on port 18005
and requires all eight numbered datagrams to arrive with at least one change in
order, followed by a passing trading fixture. The guest records the queue statistics
and removes the test qdisc at exit.

Capture libvirt inventory before bring-up and after teardown. Use
`virsh -c qemu:///system list --all`, `net-list --all`, and `pool-list --all`.
Run `virsh -c qemu:///system vol-list <pool>` for the storage pool used by
the guests. Record the guest disk and network references while they exist with
`domblklist <domain>` and `domiflist <domain>` on the same connection.
After acceptance or a partial bring-up failure, destroy the two named guests:

```sh
vagrant destroy -f exchange trader
vagrant status
```

Compare the inventory before bring-up and after destruction.
Inspect any leftover resource and confirm project ownership before removing it.
Keep the shared box cache and management network if other Vagrant projects use
them. A fresh bring-up and repeated happy path are required for VM acceptance.

## Local verification

The Debug trading targets built and a fresh build directory generated both SBE
codec sets. Ten unit cases and all 38 Debug integration cases passed, including
five loopback UDP cases and nine `ipc_*` cases. A separate loopback run exercised the new
consumer monitor and trader modes with two Aeron drivers. The slow consumer
reconciled 769 replies and the stalled consumer matched the publication timeout
to command 769. The existing namespace netem runner recorded six drops in the
loss case and passed both trading oracles. The new reorder probe also passed
in an isolated loopback namespace. Formatting, shell syntax, Python
compilation, and `git diff --check` passed.

The workload unit target remains blocked because `BookSink` in
`tests/workload_test.cpp` lacks `CommandSink::replace`. Vagrant and system
libvirt are unavailable on the inspected host, and sudo requires interactive
authentication. VM boot, the SSH relay between guests, the private NIC netem
runs, and teardown still require verification on an authorized host.
