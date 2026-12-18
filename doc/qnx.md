<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>

SPDX-License-Identifier: Apache-2.0
-->

# Building ASTL for QNX 8 AArch64

This configuration builds the ASTL library with QNX SDP 8's AArch64 compiler.

## Prerequisites

Use a development host with QNX SDP 8, CMake, Ninja and Python >= 3.9 Source the SDK
environment before configuring. The toolchain selects `qcc` / `q++` with
`gcc_ntoaarch64le` / `gcc_ntoaarch64le_cxx`, uses `QNX_TARGET` as the sysroot,
and defines `_QNX_SOURCE`. The configuration below selects C++20.

Prepare a separate prefix containing QNX AArch64 dependencies and their CMake
package files: protobuf, spdlog, miniz, nlohmann-json, magic-enum, tl-expected,
tl-optional and the BS thread-pool headers. Include transitive dependencies
such as Abseil, utf8-range and fmt when required by those package builds.
Build C++ dependencies with the same QNX SDK and C++ runtime; static libraries
linked into ASTL's shared library must be position-independent.

This recipe does not build or bootstrap those dependencies. The repository's
`vcpkg.json` pins a dependency baseline, but its default manifest also includes
tools and tests that are disabled here. Do not substitute host libraries for
QNX target libraries.

Provide a host-executable `protoc` matching the target protobuf version. It runs
on the development host to generate C++ sources; the target protobuf library
is linked into ASTL. Python also runs on the host to embed configuration files.

## Configure and build

Run from the ASTL source root, using a fresh build directory:

```sh
export QNX_SDP_ROOT=/path/to/qnx800
. "$QNX_SDP_ROOT/qnxsdp-env.sh"
QNX_DEPS_PREFIX=/path/to/qnx-aarch64-dependencies
HOST_PROTOC=/path/to/host/bin/protoc

cmake -S . -B build/qnx8-aarch64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/qnx8-aarch64.cmake \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 \
  -DCMAKE_PREFIX_PATH="$QNX_DEPS_PREFIX" \
  -DCMAKE_FIND_ROOT_PATH="$QNX_DEPS_PREFIX" \
  -DCMAKE_FIND_PACKAGE_PREFER_CONFIG=ON \
  -DProtobuf_PROTOC_EXECUTABLE="$HOST_PROTOC" \
  -DCMAKE_SHARED_LINKER_FLAGS=-Wl,--no-undefined \
  -DASTL_USE_VCPKG=OFF -DASTL_OUTPUT_ARCHITECTURE=arm64 \
  -DASTL_BUILD_SHARED=ON -DASTL_BUILD_TESTING=OFF -DBUILD_TESTING=OFF \
  -DASTL_BUILD_TOOLS=OFF -DASTL_BUILD_SAMPLES=OFF \
  -DASTL_PROCFS=OFF -DASTL_NUMA=OFF -DASTL_LIBSENSORS=OFF \
  -DASTL_WINDOWS_PDH=OFF -DASTL_QNX_SYSUTIL=ON
cmake --build build/qnx8-aarch64 --target astl
```

The toolchain preserves `CMAKE_FIND_ROOT_PATH` and appends the SDK sysroot.
Target libraries, headers and packages are searched within these roots; host
programs such as Python and `protoc` are not. Prefer package configuration files
to preserve transitive dependencies such as protobuf's Abseil and utf8-range
libraries. Cross-build source generation uses the explicitly configured host
`protoc`. The shared-library output is
`build/qnx8-aarch64/arm64/lib/libastl-0.so`.

## Validation scope

CMake's C++ feature check compiles and links with the selected target toolchain;
it does not execute target code. Building `astl` with `--no-undefined` checks the
shared-library link. A minimal target smoke application can link the public
C API and call `astlVersion()`, `astlVersionString()` and
`astlStatusString(ASTL_STATUS_SUCCESS)` without requesting telemetry discovery.

Execution requires a QNX 8 AArch64 target with the matching QNX loader and C++
runtime. Verify its installed runtime against the SDK build before copying
additional runtime libraries. A successful build or version/status smoke test
does not establish telemetry availability or validate other QNX functionality.

## Platform properties

`astlGetSystemInfo()` captures QNX host properties once per process, including
when `ASTL_QNX_SYSUTIL=OFF`. A loaded session uses the recorded platform.
Request `ASTL_SYSTEM_INFO_FLAG_HOST` in the platform properties to query the
current host during replay.

- `uname()` supplies the board name, host, OS and kernel identity. QNX reports
  the board in `machine`. `confstr()` supplies the instruction set architecture
  and hardware provider separately.
- The system page supplies configured CPU count, distinct processor names,
  common feature flags and cache descriptions. The cache summary lists distinct
  types and sizes reported by the board support package. It does not infer
  levels or total capacity. A single data cache line size is reported only
  when the available data cache descriptors agree.
- An `fdt` address-space entry indicates a device-tree boot environment.
- Total memory uses the same memory-manager query as `memory.total`. The API
  reports bytes, which may differ from installed RAM.

Missing fields retain the public API's unknown values. In particular, CPU
counts do not establish NUMA or socket topology. The QNX release does not
identify a specific C library or firmware build. Linux huge page settings
are unavailable.

To check live CPU and memory sampling and compare the platform properties
with QNX, enable `ASTL_BUILD_SYSUTIL_SMOKE=ON` with the shared library and
`ASTL_QNX_SYSUTIL=ON`. Build the `sysutil_smoke` target, copy the executable
and matching library to the device, and run it with
`ASTL_COLLECTORS=qnx_sysutil` and the library on the loader search path.

## CPU and memory utilization

`ASTL_QNX_SYSUTIL` enables the native QNX system-utilization collector. It defaults
on for QNX builds and off elsewhere; explicitly enabling it on another OS is a
configuration error. To select only this backend before initializing ASTL, set:

```sh
export ASTL_COLLECTORS=qnx_sysutil
```

The `sysutil` target uses the same metric names, groups and units as Linux
and Windows. Discovery probes the two groups independently. If only one source
is accessible, ASTL exposes that group. If both fail, discovery returns an
error. Reinitialize ASTL after changing access permissions.

| Group    | Metric                  | Type and unit   | Meaning                                                  |
| -------- | ----------------------- | --------------- | -------------------------------------------------------- |
| `cpu`    | `cpu.total.utilization` | FLOAT64 percent | Aggregate busy time across online logical CPUs           |
| `cpu`    | `cpu.N.utilization`     | FLOAT64 percent | Busy time of logical CPU N, preserving QNX CPU numbers   |
| `memory` | `memory.total`          | UINT64 bytes    | Total physical memory reported by the QNX memory manager |
| `memory` | `memory.used`           | UINT64 bytes    | Total minus available physical memory                    |
| `memory` | `memory.utilization`    | FLOAT64 percent | `100 × used / total`                                     |

### Physical memory

The first read returns memory values immediately, even while the CPU counters
warm up. Each batch that includes memory uses one
[QNX memory manager query](https://support.qnx.com/knowledge/article?id=000002150)
(`_MEM_INFO` with `NOFD`). All requested metrics in the batch share a timestamp.
The QNX definition of available RAM can differ from Linux `MemAvailable` and
Windows available physical memory.

A memory-only collection does not read CPU clocks after discovery. A CPU-only
collection skips memory queries. If a selected source fails during collection,
the batch returns an error and the next CPU read establishes a fresh baseline.
A zero total or available memory greater than the total is invalid. Zero
available bytes is valid and yields 100% utilization.

### CPU accounting and target requirements

One fully busy CPU on an otherwise idle four-CPU system contributes approximately
25% to the total.

The source reads each idle thread's cumulative runtime using `ClockId` and
`ClockTime`, pairing it with the midpoint of surrounding monotonic clock reads.
For each CPU, utilization is `100 * (elapsed - idle) / elapsed` over two valid
observations. Total utilization uses summed busy and elapsed time. These are QNX
scheduler-accounting values: interrupt work charged to an idle thread is included
in idle time, so the result need not match Linux's interrupt accounting.

Reading another process's CPU clocks requires `PROCMGR_AID_XPROCESS_QUERY`.
Without access to CPU clocks or processor status, the memory group remains
available if the memory query succeeds.

The initial target is Raspberry Pi 5 with QNX 8. The source assumes PID 1's idle
thread for logical CPU N has TID N+1. This mapping must be qualified on the exact
QNX image/BSP using thread inspection and a workload pinned to each CPU. It is
not a general guarantee for every QNX BSP; successful clock reads alone do not
prove that the mapping is correct.

### Sampling and replay

The first CPU observation establishes a baseline and emits no CPU value.
ASTL resets the baseline on start, on resume and after failed reads. It
omits invalid or discontinuous CPU intervals. Snapshot collection reports
memory at start and stop. It measures CPU utilization since the last start
or resume and primes only the CPU counters on resume.

The online CPU set is fixed for a discovered target. Processor-status changes
are detected rather than silently renumbering CPUs or changing the total's
meaning. Reinitialize discovery after changing the online CPU set.

ASTL can replay saved CPU and memory samples on another OS without QNX APIs
or a live QNX collector. The backend name and
metric identifier prefix are `qnx_sysutil`. Applications use the existing C,
Python or Go API functions.

For target qualification, verify idle, each CPU pinned busy, all CPUs busy,
pause/resume, CSV output and saved-session replay. Check that allocating and
touching a known block of RAM increases `memory.used` and that releasing the
block reduces usage. Compare `memory.total - memory.used` with the available
bytes reported by `ls -ld /proc` at about the same time.

Use the mocked source in the host unit suite to test access failures and CPU
set changes. The normal smoke test leaves the target's online CPU set unchanged.
