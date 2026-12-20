# Submission verification

December 20, 2026 · Linux x86-64 · Local submission snapshot based on ffacf5a with uncommitted research and release changes. The snapshot contained project sources and reviewed untracked files, with a fresh build directory. CMake used cached pinned sources and the SBE generator. This check did not exercise first-time dependency downloads.

| Check | Result |
|---|---|
| Debug, Release and ASan builds | All three built, including generated SBE codecs |
| Python test discovery | 83 passed before host-session integration. After integration, 89 of 90 passed locally. The host-session HTTP test could not open a socket. |
| C++ formatting | Passed with clang-format 18 |
| Reference replay packaging | 13 tests passed, including verification of the captured order sequence |
| Published evidence | Cohort statistics, supplemental observations and the four stored notebook plots checked by [verify.py](../../report/verify.py) |
| Debug and Release CTest before host-session integration | 31 of 78 passed in each build. 47 failed in each. |
| ASan CTest before host-session integration | 15 of 78 passed. 63 failed. A diagnostic repeat with leak detection disabled passed 31 of 78. |

## Outstanding checks

The sandbox denied socket creation. The native Aeron driver probes UDP socket buffers even for IPC. Failures included driver startup, live trading, market data, workloads and the replay relay. Chrome failed during startup and a Node contract check received EPERM while launching its child process. LeakSanitizer reported a fatal error under tracing. Disabling leak detection for diagnosis leaves leak coverage unresolved. The test configuration in this repository retains sanitizer defaults.

The full suites remain unverified on a socket-enabled host. A successful build and offline checks cannot establish live transport behavior. No new benchmark, VM provisioning, dashboard deployment or cloud operation was performed. The report uses the separately identified [historical study](../../research/README.md).

## Repeat

Use the [build guide](build.md) on a Linux host with socket access and a working browser. Run the following from the root with dependencies available.

```bash
set -e
bash scripts/format.sh --check
python3 -B -m unittest discover -s tests -p 'test_*.py'
python3 report/verify.py
for preset in debug release asan; do
  cmake --preset "$preset"
  cmake --build --preset "$preset"
  ctest --preset "$preset" --no-tests=error --output-on-failure
done
```

Record the source revision, toolchain, skipped checks and full failures when repeating. The bundled recording header identifies its original capture separately.
