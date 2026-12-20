# Exchange Workbench redesign

The demo follows a real order from trader intent through exchange activity to
measured evidence. A presenter starts on the order flow. An investigator stays
in the same run while moving between replay, market state and performance.

## Issue FE-01 · Establish a visual system

Use an ink and ice palette with cyan for observed activity, warm amber for
degradation, and distinct bid and ask colors. Give the exchange map the largest
visual surface. Use a tabular type style for numeric data, consistent headings
and visible focus. At phone widths stack panels and keep wide data scroll local.
Acceptance requires readable desktop and phone screenshots and keyboard focus.

## Issue FE-02 · Add a guided demo path

Offer Flow, Market and Performance navigation. Keep session identity visible.
Start a bundled replay from the demo control and retain live streaming and file
import. Use the existing playback position across views. Preserve saved replay
links and the existing keyboard controls. Depends on FE-01.

## Issue FE-03 · Make the order investigation legible

Place the topology, timeline and event inspector within the flow. Preserve
selection, lifecycle links, pause, resume and seek. Explain when a trace is
incomplete and keep source labels for observed versus derived hops. Market
navigation exposes order book, trades and snapshot recovery when available.
Verify the same order can be followed through a partial fill and cancellation.
Depends on FE-02.

## Issue FE-04 · Give measurements their own reading order

Show accepted-order sample count and p50/p95/p99/p99.9 as a compact quantile
profile with consistent units. Show offered and achieved rates with timeout
and backpressure counts. Label guest stage timings and keep their scope distinct
from host RTT. Preserve per-role CPU history and metrics freshness. Demo, live,
completed and unavailable states should be identifiable from visible text.
Depends on FE-02 and the existing session summary.

## Issue FE-05 · Add run evidence and comparisons

Surface stored runs and provide comparisons with workload, rate, topology,
sample count, run validity and units. Plot raw histograms from the existing
evidence format where available, preserving compatibility with old sessions.
Prevent arbitrary file access and ensure missing measurements remain blank.
Depends on FE-04 and a bounded read-only evidence API.

## Issue FE-06 · Correlate Aeron counters

Read driver counter metadata out of band. Match by direction, channel, stream
and session before comparing publication and receive positions. Detect reuse,
disconnection and ambiguous matches. Show lag only for matched samples with
an explicit timestamp and byte unit. Verify normal traffic, restart and a
backpressured peer. Depends on FE-04 and the pinned Aeron driver interfaces.

## Issue FE-07 · Verify the full presentation

Run the replay model, browser, relay and session regression checks. Walk live
and saved sessions at desktop and phone widths, verify keyboard navigation,
and validate values against run artifacts. Record evidence in the Nocturnal
ledger and review the architecture in EXTENSIONS.md after the queue.
Depends on FE-01 through FE-06.

## Demo and verification

From this worktree, build the Release preset and refresh the existing guest
after a revision change. Run python3 scripts/host_session.py start and open
http://127.0.0.1:8072/. After completion, run python3 scripts/host_session.py
view. Open Performance to compare a saved run and inspect the acknowledgement
distribution. Flow and Market retain the same replay position. Aeron positions
are available during the live run; phase offset between samplers can affect
the byte difference. Verification results are in NOCTURNAL_LOG.md.
