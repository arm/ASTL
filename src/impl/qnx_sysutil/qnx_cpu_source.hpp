// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef QNX_CPU_SOURCE_HPP_
#define QNX_CPU_SOURCE_HPP_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "astl/astl_errors.h"
#include "astl_cxx_compat.hpp"

namespace astl {
// Each idle clock is paired with the midpoint of its own monotonic read window.
// Both counters are cumulative nanoseconds. Frames contain online CPU IDs in ascending order;
// offline CPUs are absent, and the remaining CPUs are never renumbered.
struct QnxCpuSnapshot {
  size_t   cpu;
  uint64_t idle_nanoseconds;
  uint64_t monotonic_nanoseconds;
};
using QnxCpuSnapshots      = std::vector<QnxCpuSnapshot>;
using QnxCpuSnapshotReader = std::function<astl::compat::expected<QnxCpuSnapshots, astl_status_code>()>;

// Empty values represent warm-up, counter discontinuities, or inconsistent reads, never idle.
auto CalculateQnxCpuUtilization(const QnxCpuSnapshot& previous, const QnxCpuSnapshot& current)
    -> astl::compat::optional<double>;
auto CalculateQnxTotalCpuUtilization(std::span<const QnxCpuSnapshot> previous, std::span<const QnxCpuSnapshot> current)
    -> astl::compat::optional<double>;

#ifdef ASTL_INCLUDE_QNX_SYSUTIL
auto ReadQnxCpuSnapshots() -> astl::compat::expected<QnxCpuSnapshots, astl_status_code>;
#endif
}  // namespace astl
#endif
