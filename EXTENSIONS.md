# Architecture review · 18 December 2026

## Current system

The host controller dispatches the existing release workload launcher.
Its IPC and SSH paths share the same trader, spec, histograms and final
accounting checks. The guest owns the native driver and exchange, with
matching independent of transport. The private Aeron channels carry orders
and responses. The separate management interface carries the tap and
one-second resource samples. The browser reads the loopback SSE relay.
Status and stop use a local run directory and a lock. HTTP has no shell
or VM controls. The SSH pin uses trust on first use.

An early exchange exit previously left the trader waiting for its deadline.
The launcher now waits for either child and stops the remaining owned jobs.
Timed-out remote jobs also have a guest-side bound. The event tap and relay
are bounded. Browser history trims after 5,000 entries. Per-run files retain
the reader output. A sequence gap and a UI trim have distinct meanings.

## Aeron counter correlation

**Completed · Medium priority · Medium complexity**

The host and guest samplers read the pinned Aeron CnC counter metadata through
a separate executable. The session API pairs sender and receiver positions by
endpoint, stream and Aeron session. Missing, duplicate and stale matches yield
no position difference. A receiver ahead of the sampled sender also yields
an unavailable difference. The two samplers have independent phases, so a
positive difference is an approximate byte delta, not a synchronized queue
depth or a transport latency. Live validation observed all four streams and
fresh session identities after restart.

## Frontend architecture checkpoint

The Workbench keeps playback, trace correlation and market recovery in the
existing replay modules. The loopback session server exposes bounded saved
run summaries and distributions from validated run identifiers. The browser
reads evidence independently of SSE and retains the same playback position
when navigating between panels. Historical latency bars use log-spaced
buckets of recorded lower-equivalent values. Run comparison checks workload
identity before comparing accepted-order p99. The mobile layout keeps
horizontal scrolling inside wide data panels.

## Independent-host timing

**Deferred · Low priority · High complexity**

The laptop shares CPU and memory with the guest. A second physical machine
would allow independent scheduling measurements. Reuse the SSH adapter,
private endpoints and workload hashes. Record clock uncertainty and restrict
one-way metrics to runs with a verified synchronization bound. Require two
authorized hosts and a controlled network. Clock drift and heterogeneous
CPU power settings can dominate comparisons. Revisit when that hardware
and a separate validation scope are available.
