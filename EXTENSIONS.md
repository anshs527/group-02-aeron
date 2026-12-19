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

**Proposed · Medium priority · Medium complexity**

Interface bytes and application totals cannot identify transport lag.
Associate driver counters with a single session, channel and stream before
reporting publisher versus subscriber positions. Read the pinned driver's
counter metadata out of band, validate session identity and report unavailable
when either side is missing. Reuse the one-second role sampler and versioned
session payload. Validate rollover, counter reuse, peer restart and retransmit
cases with the fault scenarios. The principal risk is subtracting unrelated
positions. This proposal depends on stable counter identities in Aeron 1.48.0.

## Independent-host timing

**Deferred · Low priority · High complexity**

The laptop shares CPU and memory with the guest. A second physical machine
would allow independent scheduling measurements. Reuse the SSH adapter,
private endpoints and workload hashes. Record clock uncertainty and restrict
one-way metrics to runs with a verified synchronization bound. Require two
authorized hosts and a controlled network. Clock drift and heterogeneous
CPU power settings can dominate comparisons. Revisit when that hardware
and a separate validation scope are available.
