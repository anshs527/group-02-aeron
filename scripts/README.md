# Operational commands

These launchers keep their existing paths for CTest, CI, Vagrant and earlier experiment commands. Run them from the repository root.

| Task | Entry point | Guide |
|---|---|---|
| Build tools and formatting | local_cmake.sh, format.sh | [Setup](../docs/development/dependencies.md) |
| Exchange checks | local_trading.sh, ipc_smoke.sh, trading_ipc.sh, market_data_ipc.sh | [Local trading](../docs/operations/local-trading.md) |
| Transport and faults | local_trading_concurrent.sh, local_trading_udp_faults.sh | [UDP routes](../docs/operations/local-trading.md#udp-private-trading-routes) |
| Timed workloads | local_workload.sh, run_baseline.sh, baseline_report.py | [Measurement](../docs/experiments/measurement.md) |
| Capture and replay | event_tap.sh, replay_live.py, replay_contract.py, replay_package.py, md_recovery_package.py | [Replay](../docs/operations/replay-demo.md) |

Use the [optimizer](../optimizer/README.md) for paired comparisons and the [research package](../research/README.md) for study campaigns. The loopback channel helper is sourced by the workload launcher.
