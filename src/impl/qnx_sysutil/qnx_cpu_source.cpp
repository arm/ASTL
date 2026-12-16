// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "qnx_sysutil/qnx_cpu_source.hpp"

namespace astl {
namespace {
auto ValidQnxCpuInterval(const QnxCpuSnapshot& previous, const QnxCpuSnapshot& current) -> bool {
  return current.cpu == previous.cpu && current.monotonic_nanoseconds > previous.monotonic_nanoseconds &&
         current.idle_nanoseconds >= previous.idle_nanoseconds &&
         current.idle_nanoseconds - previous.idle_nanoseconds <=
             current.monotonic_nanoseconds - previous.monotonic_nanoseconds;
}
}  // namespace

auto CalculateQnxCpuUtilization(const QnxCpuSnapshot& previous, const QnxCpuSnapshot& current)
    -> astl::compat::optional<double> {
  if (!ValidQnxCpuInterval(previous, current)) {
    return astl::compat::nullopt;
  }
  const auto elapsed = current.monotonic_nanoseconds - previous.monotonic_nanoseconds;
  const auto idle    = current.idle_nanoseconds - previous.idle_nanoseconds;
  return 100.0 * (static_cast<double>(elapsed - idle) / static_cast<double>(elapsed));
}

auto CalculateQnxTotalCpuUtilization(std::span<const QnxCpuSnapshot> previous, std::span<const QnxCpuSnapshot> current)
    -> astl::compat::optional<double> {
  if (previous.empty() || previous.size() != current.size()) {
    return astl::compat::nullopt;
  }
  // Sum in floating point to avoid overflowing a uint64 accumulator on large systems.
  double busy    = 0.0;
  double elapsed = 0.0;
  for (size_t cpu = 0; cpu < current.size(); ++cpu) {
    if (!ValidQnxCpuInterval(previous[cpu], current[cpu])) {
      return astl::compat::nullopt;
    }
    const auto cpu_elapsed = current[cpu].monotonic_nanoseconds - previous[cpu].monotonic_nanoseconds;
    const auto cpu_idle    = current[cpu].idle_nanoseconds - previous[cpu].idle_nanoseconds;
    elapsed += static_cast<double>(cpu_elapsed);
    busy += static_cast<double>(cpu_elapsed - cpu_idle);
  }
  return 100.0 * (busy / elapsed);
}
}  // namespace astl
