# Dependencies and platform setup

## Required toolchain

- GCC 13+ or Clang 18+ with a C++20 standard library, C compiler, and pthreads.
- CMake **3.30+** (Aeron 1.48.0 requires this); the optional local bootstrap
  pins **3.31.6**.
- Ninja and Git.
- Java **17+** runtime for the SBE generator, not the native driver. Ubuntu
  setup selects OpenJDK 17; a JDK is not required.
- clang-format **18** for formatting checks.
- Bash and GNU coreutils, including `timeout`, `mktemp`, and `realpath`.
- curl, CA certificates, and internet access to GitHub and Maven Central on
  first configuration, or the dependency cache described under [offline builds](#offline-builds).

The UDP integration launcher uses Python 3 from the OS for ephemeral port
selection and `flock` from util-linux to coordinate runs. The optional fault
runner additionally uses `unshare`, iproute2 with `netem` support, and an
isolated network namespace. See [UDP private trading routes](../operations/local-trading.md#udp-private-trading-routes).
CTest also runs the experiment controller and diagnosis tests (#30–#32, #35)
with that same OS Python 3, standard library only (verified with 3.12.3); no
Python packages are installed.
The services and native driver have no Python runtime dependency. Native driver
optional BSD/UUID libraries are discovered by upstream and their fallbacks suffice.

Local live replay viewing (issue #72, [live-replay.md](../operations/live-replay.md)) adds no
pinned dependency. Its relay, `scripts/replay_live.py`, and its tests use only
the Python 3 standard library from the OS. CMake now finds a Python 3
interpreter when tests are enabled, to run the relay test. The viewer is plain
HTML and JavaScript that loads no external resources; any current browser
renders it. Its model test (`replay_viewer_model`) runs only when Node.js is
installed, uses only Node built-ins, and was run with Node 24.18.1. Node.js is
not required or installed by `requirements-ubuntu.txt`.

The packaged replay demo (issue #70, [replay-demo.md](../operations/replay-demo.md)) adds no
pinned dependency either. `scripts/replay_package.py` and its test use only the
Python 3 standard library. The optional real-browser check,
`tests/replay_browser_check.py` (`replay_browser`), runs only when CMake finds
an existing Chrome or Chromium; it was run with Google Chrome 158.0.8127.108 on
macOS. No browser is installed, pinned or required by this project, and
presenting the bundled recording needs only a browser.

The replay contract and playback controls (issues #64 and #66) add no
dependency. `scripts/replay_contract.py` uses only the Python 3 standard
library. The viewer's `replay_contract.js` and `replay_playback.js` are plain
scripts with no build step, so the offline demo still opens from `file://`.
Issue #66 asked for a TypeScript viewer. Instead, `replay_playback.js` carries
JSDoc types under `// @ts-check`, so TypeScript can check it
(`tsc --noEmit --allowJs --checkJs`) without compiling anything. TypeScript is
neither installed nor pinned, and that check has not been run.

## Platform setup

### Linux

The reference environment is **Ubuntu 24.04 LTS, Linux x86-64**. Other
distributions must supply equivalent tools and are not validated. Linux arm64
is an intended later validation target, not a verified platform.

From the repository root, install the shared local/CI package list,
[requirements-ubuntu.txt](../../requirements-ubuntu.txt):

```bash
sudo apt-get update
xargs -r -a requirements-ubuntu.txt sudo apt-get install -y --no-install-recommends
```

This is an apt package list, not a pip requirements file. These commands change
system packages and may prompt for your sudo password. The list selects Java 17
and clang-format 18 explicitly; Ubuntu supplies package patch updates.

### Windows (WSL2)

Use WSL2 with Ubuntu 24.04, then follow the Linux instructions inside WSL.
Keep the checkout in the Linux filesystem (for example, `~/src/`), not `/mnt/c/`.
Run configuration, builds, and tests in the WSL shell. Native Windows builds
are not supported by this foundation.

### macOS (Linux VM)

Use an Ubuntu 24.04 Linux VM and follow the Linux instructions in the guest.
Keep the checkout and run all build/test commands inside that VM. Native macOS
builds are not supported by this foundation; installing tools with Homebrew
alone does not establish compatibility.

Apple Silicon typically uses arm64 guests. Linux arm64 remains unverified;
Ubuntu x86-64 CI results do not validate arm64. Choose VM software compatible
with the host OS, CPU architecture, and hypervisor setup; VirtualBox is not
required.

### CMake setup inside Linux

Ubuntu 24.04's default CMake is below the project's minimum. If your installed
version is below 3.30, use the optional repository-local binary bootstrap
(no sudo), then set its path:

```bash
bash scripts/local_cmake.sh
export PATH="$PWD/.tools/cmake-3.31.6-linux-$(uname -m)/bin:$PATH"
```

## Verify the setup

Inside Linux, from the repository root:

```bash
ninja --version
java -version
cmake --version
bash scripts/format.sh --check
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure --no-tests=error
```

Repeat configure/build/test with `release` and `asan` for the full CI matrix.
CTest includes unit and native-driver IPC integration tests. CMake fetches the
pinned dependencies below and generates codecs in the build tree automatically;
do not install these libraries globally or hand-edit generated codecs. See the
[README](../../README.md#clean-checkout-build-and-tests) for additional build
commands and the [verification record](verification.md) for results and limits.

## Docker test toolchain

`docker/Dockerfile` packages the CI toolchain for hosts that lack it (x86-64
only). It holds tools, not sources: `scripts/docker_test.sh` builds the image,
mounts this checkout at `/src`, and runs the CI steps as the calling user.

```bash
bash scripts/docker_test.sh            # debug preset; also release or asan
bash scripts/docker_test.sh shell      # interactive shell with the tools
```

It runs the format check, configure with `HFT_REQUIRE_REPLAY_TESTS=ON`, build,
`ctest -L unit`, `ctest -L integration` and the Terraform checks, and writes to
`build/<preset>` in the checkout. The container uses `--shm-size=1g` because
several scripts place files in `/dev/shm`. Chrome runs through a wrapper with
`--no-sandbox`, because Docker's default seccomp profile blocks Chrome's
sandbox; the container is the isolation boundary. A container is not native
Ubuntu 24.04 hardware, and `scripts/local_trading_udp_faults.sh` (not in CTest)
needs user namespaces that this container does not grant.

| Component | Pin |
| --- | --- |
| Base image | `ubuntu:24.04@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391` |
| Packages | `requirements-ubuntu.txt`, plus Ubuntu 24.04 `nodejs` (18.19), `unzip`, `iproute2` |
| CMake | 3.31.6 via `scripts/local_cmake.sh` (release SHA-256 checked) |
| Chrome for Testing | 159.0.8154.59 linux64, SHA-256 `90a50ae501264dcba9ebacf3986475a8ca4fc42c455d06e431da85bea4cca423`; system libraries from its `deb.deps` |
| Terraform | 1.12.2 linux_amd64, SHA-256 `1eaed12ca41fcfe094da3d76a7e9aa0639ad3409c43be0103ee9f5a1ff4b7437` (from the official SHA256SUMS) |

Ubuntu packages are not pinned to versions; the base image digest fixes the
starting point, and `apt-get update` takes the archive at build time.

## Dependency pins and build sources

Inspected upstream build documentation and the pinned source files on 2026-10-27.
These are deliberate reproducible baseline versions, not claims to be the newest
releases. Updates require a separate review and rerun of all correctness checks.

| Dependency | Pin | Acquisition/source |
| --- | --- | --- |
| Aeron native C driver + C++ wrapper/C client | 1.48.0, commit `d800d60405738dc254eb47a6e0a14e4b86387981` | CMake FetchContent from https://github.com/aeron-io/aeron.git |
| GoogleTest | 1.16.0, commit `6910c9d9165801d8827d628cb72eb7ea9dd538c5` | CMake FetchContent from https://github.com/google/googletest.git |
| HdrHistogram_c (core-only) | 0.12.1, commit `30e9ce6ef5dcdc60f9270e1ca03c0966eaaf71d0` | CMake FetchContent from https://github.com/HdrHistogram/HdrHistogram_c.git |
| SBE generator | `uk.co.real-logic:sbe-all:1.35.0` | CMake downloads https://repo.maven.apache.org/maven2/uk/co/real-logic/sbe-all/1.35.0/sbe-all-1.35.0.jar |
| CMake optional local bootstrap | 3.31.6 | https://github.com/Kitware/CMake/releases/tag/v3.31.6; official binary archive and release SHA-256 list |
| Formatter | clang-format 18 | Ubuntu 24.04 `clang-format-18` package |
| CI checkout | v4.2.2, `11bd71901bbe5b1630ceea73d27597364c9af683` | https://github.com/actions/checkout |
| CI artifact upload | v4.6.2, `ea165f8d65b6e75b540449e92b4886f43607fa02` | https://github.com/actions/upload-artifact |
| CI Terraform setup | v4.0.1, `dfe3c3f87815947d99a8997f908cb6525fc44e9e`; installs Terraform 1.12.2 | https://github.com/hashicorp/setup-terraform |

One build dependency strategy: **CMake owns acquisition in the build tree**.
Source libraries use immutable Git commits. The Java generator uses its explicit
Maven release artifact over verified HTTPS, avoiding a Gradle build and its
additional build-time dependency graph. There are no moving branch references,
package-manager integrations, global library installs, or vendored generated
headers. The generator JAR is a build tool, not linked runtime code.

The SBE JAR pin is a versioned artifact, not an independently committed content
checksum. Its SHA-256 is recorded after acquisition in
`build/<preset>/dependency-manifest.txt`. This detects which bytes a run used;
it does not independently authenticate a first download or an offline override.
Review and lock an independently verified digest when the team establishes its
artifact mirror. Do not interpret that manifest as a supply-chain signature.
The local CMake bootstrap checks the matching official release checksum via TLS.
System compiler, JRE, Ninja and OS package patch levels are not frozen; record
actual versions with experimental results.

Aeron's C++ wrapper is header-only and links the C client (`aeron_static`), not
the deprecated standalone C++ implementation. `aeronmd_s` statically links the
native driver library (system libc/pthread/etc. remain native requirements).
Aeron tests, examples, docs, and Archive are disabled; no Java Media Driver or
Aeron Java/Gradle build is needed. Generated application codecs need Java 17+.
GoogleTest is acquired only when `BUILD_TESTING=ON`. Upstream targets are system
includes and excluded from the default build unless needed by our targets.

HdrHistogram_c is used by the open-loop workload trader (issue #23); see
[HdrHistogram](#hdrhistogram-issue-23). The Aeron ping smoke test still reports
only count/min/mean/max. Prometheus/Grafana, Vagrant/VirtualBox, Terraform/GCP and Python orchestration
versions will be chosen when those components are implemented. They are not
build prerequisites and no unverified version promises are made for them.

## Offline builds

On a connected machine, obtain the exact pinned source commits and the exact
SBE JAR; transfer them through a trusted local mechanism. Configure using:

```bash
cmake --preset debug \
  -DFETCHCONTENT_SOURCE_DIR_AERON_DEP=/absolute/path/to/aeron-at-pinned-commit \
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest-at-pinned-commit \
  -DFETCHCONTENT_SOURCE_DIR_HDR_HISTOGRAM_DEP=/absolute/path/to/hdrhistogram_c-at-pinned-commit \
  -DHFT_SBE_JAR=/absolute/path/to/sbe-all-1.35.0.jar
```

Source overrides bypass FetchContent checkout verification: verify each source's
`git rev-parse HEAD` against the table yourself. A populated normal build tree can
also reconfigure without network using `-DFETCHCONTENT_UPDATES_DISCONNECTED=ON`.
Do not set fully-disconnected mode on a fresh cache and expect dependencies to
appear. Generation remains mandatory; an offline JAR and Java are still needed.

## Upstream references used

- [Building Aeron](https://github.com/aeron-io/aeron/wiki/Building-Aeron)
- [Pinned Aeron CMake requirements](https://github.com/aeron-io/aeron/blob/1.48.0/CMakeLists.txt)
- [C++ wrapper target](https://github.com/aeron-io/aeron/blob/1.48.0/aeron-client/src/main/cpp_wrapper/CMakeLists.txt)
- [Native driver README](https://github.com/aeron-io/aeron/blob/1.48.0/aeron-driver/src/main/c/README.md)
- [Aeron 1.48 release and wrapper migration](https://github.com/aeron-io/aeron/releases/tag/1.48.0)
- [SBE tool guide](https://github.com/aeron-io/simple-binary-encoding/wiki/Sbe-Tool-Guide)
- [SBE 1.35.0 release](https://github.com/aeron-io/simple-binary-encoding/releases/tag/1.35.0)
- [Pinned C++ generator](https://github.com/aeron-io/simple-binary-encoding/blob/1.35.0/sbe-tool/src/main/java/uk/co/real_logic/sbe/generation/cpp/CppGenerator.java)

Aeron and SBE retain their upstream licenses; GoogleTest retains its upstream
license; HdrHistogram_c is released to the public domain (CC0 1.0) with a
BSD-2-Clause alternative, per its `LICENSE.txt` and `COPYING.txt`. These do not choose a license for the team's own code.

## Trading loop and market-data contract (issues #16 and #19)

These additions reuse the pins above without adding dependencies. CMake generates
schema 421 trading codecs and schema 422 market-data codecs separately under
`build/<preset>/generated`; handwritten market-data adapters link through
`hft_market_data`. Both generators use the pinned SBE 1.35.0 JAR. Never edit the
generated headers. Native-driver loop tests use the existing Aeron build and
Bash/coreutils requirements. See [local trading](../operations/local-trading.md) and
[market data](../architecture/market-data.md) for usage and protocol semantics.

## Market-data publisher

The publisher adds no third-party dependencies or pin changes. Publication uses
the existing pinned Aeron 1.48.0 C++ wrapper/native driver, schema 422 uses the
existing SBE 1.35.0 generator, and tests use pinned GoogleTest. Persistent session
reservation uses Linux/POSIX flock, open/read/write, fsync, and rename on a local
persistent filesystem; no package installation or cloud service is required.

## Local UDP VM testbed

The verified x86-64 KVM host configuration uses Vagrant 2.4.9 and
vagrant-libvirt 0.12.2. The libvirt/amd64 CloudSOE Ubuntu 24.04 box is pinned
to version `202611.14.0`. Its [publisher metadata](https://boxes.cloudsoe.com/cloudsoe/ubuntu-24.04.json)
advertises SHA-256
`dfe50d105b6d4de06c4151aeadc7e5ee1d1cd902a120ede77c27bab0279fdd0d`.
Guest OS packages follow the Ubuntu 24.04 repositories. The host runtime
versions and guest resource settings belong in each acceptance result.
See [the VM runbook](../../infra/vagrant/README.md).

## HdrHistogram (issue #23)

- **Pin.** HdrHistogram_c **0.12.1**, commit
  `30e9ce6ef5dcdc60f9270e1ca03c0966eaaf71d0` (release commit, 2026-10-16),
  the C port maintained by the HdrHistogram project. On 2026-12-10 the tag was
  checked with `git ls-remote` and the pinned `CMakeLists.txt` and
  `hdr_histogram.h` were read. It is a lightweight tag, so the tag hash is the
  commit. CMake fetches it with FetchContent in the build tree like Aeron and
  GoogleTest (`SYSTEM EXCLUDE_FROM_ALL`). It is recorded in
  `build/<preset>/dependency-manifest.txt` and in each workload run's metadata
  (`dependency.hdrHistogram`).
- **Core-only build.** `HDR_HISTOGRAM_CORE_ONLY=ON` builds only the static
  record/percentile library `hdr_histogram_core_static` (`hdr_histogram.c`),
  which needs only libc and libm. No zlib, threads, upstream tests or examples
  are built, and no system package is added. It is a third-party target, so it
  is not built with this project's `-Werror` or sanitizer flags. Our wrapper
  `hft_latency` links it privately; no HdrHistogram type appears in our headers.
- **Why 0.12.1.** It is the first release with the core-only option. 0.11.x
  would need `HDR_LOG_REQUIRED=DISABLED` and would still build the interval
  recorder and thread code.
- **Raw histogram format.** The standard HdrHistogram interchange format,
  the `.hlog` log of V2-encoded histograms, compresses each histogram with
  zlib (`hdr_histogram_log.c`). zlib development headers are not in
  `requirements-ubuntu.txt` and were not installed on the verification host,
  and the core-only build excludes the log code. Raw histograms are therefore
  saved as a lossless text dump (`histograms.txt`: one
  `<lowestEquivalentValueNs> <count>` line per non-empty bucket, with the
  configuration in a header; docs/experiments/workload.md section 8.3). Replaying it with
  `hdr_record_values` into the same configuration rebuilds identical counts.
  The `.hgrm` percentile files are standard HdrHistogram output.
- **Switching to `.hlog`** would need:
  - `zlib1g-dev` (Ubuntu) added to `requirements-ubuntu.txt` and CI,
    a system package change that needs team approval;
  - `HDR_HISTOGRAM_CORE_ONLY=OFF` with `HDR_LOG_REQUIRED=ON`, linking
    `hdr_histogram_static` (which also pulls in Threads);
  - writing with `hdr_log_write_header` and `hdr_log_write` after the run;
  - updating the dependency manifest, this section and docs/experiments/workload.md 8.3.

  The text dump could be kept next to it for review without tools.

## Compute Engine UDP experiments

Use HashiCorp Terraform 1.12.2 and registry.terraform.io/hashicorp/google
6.45.0 with the signed distribution checksums in infra/terraform/.terraform.lock.hcl.
Both x86-64 guests use ubuntu-os-cloud/ubuntu-2404-noble-amd64-v20261024.
Review all three pins together with the mock plan before upgrading.

## Service metrics

The in-tree `metrics_export` executable writes Prometheus text exposition using
C++20 and existing Linux tmpfs, mmap, and file-lock facilities. This adds no
third-party build or runtime dependency and changes no dependency pins. An
existing node_exporter textfile collector can ingest its output as described in
[Local trading](../operations/local-trading.md#service-metrics).

## Local monitoring

The optional Compose stack pins Prometheus 3.5.0, node_exporter 1.9.1, and
Grafana 12.0.3 by tag and registry digest in `monitoring/compose.yaml`.
The host collector uses the Python 3 standard library. See
[monitoring setup](../../monitoring/README.md).
