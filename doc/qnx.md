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

## CPU utilization

`ASTL_QNX_SYSUTIL` enables the native QNX system-utilization collector. It defaults
on for QNX builds and off elsewhere; explicitly enabling it on another OS is a
configuration error. To select only this backend before initializing ASTL, set:

```sh
export ASTL_COLLECTORS=qnx_sysutil
```

The collector exposes the `sysutil` target and the `cpu` metric group:

| Metric | Meaning |
| --- | --- |
| `cpu.total.utilization` | Aggregate busy percentage across online logical CPUs |
| `cpu.N.utilization` | Busy percentage of logical CPU N, preserving QNX CPU numbers |

Values are `FLOAT64` percentages from 0 to 100. One fully busy CPU on an otherwise
idle four-CPU system contributes approximately 25% to the total. Existing ATX
selectors `avg-cpu-utilization`, `cpu-utilization` and group `cpu` use these names
without QNX-specific aliases. This collector currently provides CPU metrics only.
A future QNX SCMI implementation is independent of `qnx_sysutil`.

### Native accounting and target requirements

The source reads each idle thread's cumulative runtime using `ClockId` and
`ClockTime`, pairing it with the midpoint of surrounding monotonic clock reads.
For each CPU, utilization is `100 * (elapsed - idle) / elapsed` over two valid
observations. Total utilization uses summed busy and elapsed time. These are QNX
scheduler-accounting values: interrupt work charged to an idle thread is included
in idle time, so the result need not match Linux's interrupt accounting.

Reading another process's CPU clocks requires `PROCMGR_AID_XPROCESS_QUERY`.
Discovery reports a failure if the native clock or processor-status APIs cannot
be read; it does not substitute zero utilization for unavailable data.

The initial target is Raspberry Pi 5 with QNX 8. The source assumes PID 1's idle
thread for logical CPU N has TID N+1. This mapping must be qualified on the exact
QNX image/BSP using thread inspection and a workload pinned to each CPU. It is
not a general guarantee for every QNX BSP; successful clock reads alone do not
prove that the mapping is correct.

### Sampling and replay

The first observation establishes a baseline and emits no value. Start/resume
and failed reads reset the baseline, preventing paused or unread intervals from
being reported as current CPU activity. Invalid or discontinuous counter
intervals are omitted. Interval and read-immediate collection use the existing
ASTL lifecycle; snapshot collection measures between its start and stop reads.

The online CPU set is fixed for a discovered target. Processor-status changes
are detected rather than silently renumbering CPUs or changing the total's
meaning. Reinitialize discovery after changing the online CPU set.

Saved percentage samples use ASTL's ordinary session format and can be replayed
on another OS without QNX APIs or a live QNX collector. The backend name and
metric identifier prefix are `qnx_sysutil`; no new C, Python or Go API functions
are needed.

For target qualification, verify idle, each CPU pinned busy, all CPUs busy,
pause/resume, CSV output and saved-session replay. Test access failures and CPU
set changes with the mocked source in the host unit suite; changing a production
target's CPU online state is not required for the normal smoke test.
