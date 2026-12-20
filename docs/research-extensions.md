# Architecture review

The December 19 research path keeps workload generation and timing in the
trader, matching in the local exchange, and orchestration and validation in
Python. It preserves format-2 results and the legacy comparison controller.
Optional stage counters are preallocated and written at exchange shutdown.
Resource and Aeron counters are sampled out of process and remain separate
from client RTT and replay. Same-host IPC has a verified Release path.
The current guest is on the separate December 18 revision.

## Synchronize the distributed experiment backend

**Status** Proposed. **Priority** P1. **Complexity** L.

Bring the reviewed December 18 launch and SSH lifecycle onto the research
baseline after reconciling the existing local infrastructure changes. Reuse
the frozen plan and validated output with topology-specific manifests,
separate clock domains, and build pin checks. Qualify guest provisioning and
run deterministic UDP acceptance before collecting performance evidence.
Replay and cloud provisioning remain separate. Validate interrupted SSH
cleanup and same-revision reproducibility before comparing topologies.

## Capture bounded time windows for burst recovery

**Status** Proposed. **Priority** P1. **Complexity** M.

Collect preallocated client-local offered, published and answered counts with
a bounded time-window mechanism. Anchor the output to the actual start and
drain markers, and verify accounting against the whole-run totals. Use paired
overhead measurements before enabling it for campaigns. The current procfs
and CnC telemetry cannot resolve recovery from a 20 ms burst. Validate
recovery censoring and stress outcomes before exporting recovery figures.
