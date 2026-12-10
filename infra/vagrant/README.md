# Local UDP testbed

The verified host is native Ubuntu 26.04.1 LTS on x86-64 with KVM and system
libvirt. Install Vagrant 2.4.9, vagrant-libvirt 0.12.2, the OpenSSH client,
rsync, and iproute2. On this host the QEMU package is `qemu-system-x86`.
The user running Vagrant needs read/write access to `/dev/kvm` and access to
`qemu:///system`. Check with `virsh -c qemu:///system domcapabilities --virttype kvm`.

Allow 4 logical CPUs and 8 GiB RAM plus host headroom. Each Ubuntu 24.04
guest gets 2 vCPUs, 4096 MiB RAM, and a disk with 40 GiB virtual capacity.
Allow storage for both disks and the shared base image. Each guest builds
with two parallel jobs. ARM, WSL2, and other providers remain unverified.
Obtain explicit authorization before host installation, box download, or
VM provisioning.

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

## Verified run on December 10, 2026

On Ubuntu 26.04.1, libvirt 12.0.0 and QEMU 10.2.1 booted both guests from
box version `202611.14.0`. The testbed used revision `2180e86` with the
two netem commands updated for Ubuntu 24.04. Its version of `tc` rejected
the original `seed` argument before the exchange started.

All seven scenarios passed. The 10% random loss run recorded three dropped
packets and completed the trading fixture. The reorder run received the eight
probe packets in order `0 2 4 6 1 3 5 7` and completed the fixture. Drop
counts and arrival order can vary. Both guests reported NTP synchronization
during the impairment runs. The cross-guest clock offset was not measured.

After teardown, both guests provisioned again and the happy scenario passed
with exchange, trader, and stop statuses all zero. Final inventory showed
no guest domains or guest disks. The default network and cached base image
remained.
