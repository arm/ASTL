<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>

SPDX-License-Identifier: Apache-2.0
-->

# Building ASTL for QNX 8 AArch64

This configuration builds the ASTL library with QNX SDP 8's AArch64 compiler.

## Prerequisites

Use a development host with QNX SDP 8, CMake, Ninja and Python 3. Source the SDK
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
  -DASTL_WINDOWS_PDH=OFF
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
