# Submission verification

On December 20, 2026, the Release build passed **80 of 80 CTest cases** and Python discovery passed **90 of 90 tests**. These suites overlap. Python discovery runs some of the same tests separately.

The test tree contained the submission sources from `4b8616e` without Git history. The cleanup changed documentation and packaging. Tests ran on Ubuntu 26.04.1 LTS x86-64 with CMake 4.2.3, GNU 15.2.0, Java 17 and Python 3.14.4. Ubuntu 24.04 remains the reference platform.

| Check | Result |
|---|---|
| Handwritten C++ formatting | Passed with clang-format 18 |
| Release build | Generated SBE codecs and built all targets using cached [pinned dependencies](dependencies.md) |
| Release CTest | 31 unit and 49 integration tests passed, including native Aeron IPC, UDP faults, replay capture and the Chrome browser check |
| Python discovery | All 90 tests passed, including local HTTP session handling |
| Published evidence | [Verification script](../../report/verify.py) checked cohort statistics, supplemental observations and all four stored notebook plots |

## Environment and limits

The initial restricted run failed 48 of 80 Release tests and one Python test. The sandbox blocked socket creation, including the native driver's UDP buffer probe during IPC initialization, and restricted browser startup. The complete suites passed after rerunning with host access.

Earlier Debug and ASan builds compiled, but their test runs were incomplete under sandbox restrictions. LeakSanitizer also encountered a tracing limitation. This pass covered Release only. First-time dependency downloads, VM provisioning, dashboards and cloud deployment were outside this check.

The [published measurements](../../research/README.md) and the bundled recordings have separate provenance. Functional tests do not reproduce historical latency measurements.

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
