# Command index

Run commands from the project root. The examples that use `build/release` assume a [Release build](../docs/development/build.md). Start with the [offline viewer](../viewer/index.html) to inspect a recorded trade without a build.

| Task | Starting command or guide | Related tools |
|---|---|---|
| Build and format | [Ubuntu setup](../docs/development/dependencies.md) · `bash scripts/format.sh --check` | `local_cmake.sh`, `docker_test.sh` |
| Check transport | `bash scripts/ipc_smoke.sh build/release` | `trading_ipc.sh`, `market_data_ipc.sh` |
| Run the exchange | `bash scripts/local_trading.sh build/release` · [Trading routes](../docs/operations/local-trading.md) | `local_trading_concurrent.sh`, `local_trading_udp_faults.sh`, `local_udp_channels.sh` (sourced helper) |
| Measure workloads | [Measurement guide](../docs/experiments/measurement.md) · [Paired comparisons](../optimizer/README.md) | `local_workload.sh`, `run_baseline.sh`, `baseline_report.py` |
| Capture and replay | [Recording and playback](../docs/operations/replay-demo.md) · [Live relay](../docs/operations/live-replay.md) | `event_tap.sh`, `replay_contract.py`, `replay_package.py`, `replay_live.py`, `md_recovery_package.py` |
| Inspect a session | [Monitoring](../monitoring/README.md) · [Host and guest](../docs/operations/host-guest.md) | `host_session.py`, `session_sample.py` |
| Run guest experiments | [VM setup](../infra/vagrant/README.md) · [Research campaigns](../docs/experiments/research.md) | `host_campaign.py` |

For historical results, run `python3 report/verify.py` from the project root. See the [evidence guide](../research/study/report.md) for the underlying data.
