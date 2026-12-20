# Contributing

Use the [build guide](docs/development/build.md) from the repository root. Keep price ticks and quantities integral. Matching must be independent of transport and clocks. Edit the schemas and regenerate codecs in the build tree. Preserve dependency pins and update the [dependency guide](docs/development/dependencies.md) when changing them.

Run these checks after a Debug build on a Linux host with socket access.

```bash
bash scripts/format.sh --check
python3 -B -m unittest discover -s tests -p 'test_*.py'
ctest --preset debug --output-on-failure
```

Repeat relevant tests in Release and ASan. Include the workload, build identity, evidence and any skipped checks when proposing performance changes. Keep raw runs under build/ and publish only reviewed study extracts.
