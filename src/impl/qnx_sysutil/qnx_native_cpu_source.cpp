// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "qnx_sysutil/qnx_cpu_source.hpp"

#ifdef ASTL_INCLUDE_QNX_SYSUTIL
#  include <sched.h>
#  include <sys/neutrino.h>
#  include <sys/syspage.h>

#  include <cerrno>
#  include <cstring>
#  include <iterator>
#  include <limits>
#  include <type_traits>

#  include "astl_logger.hpp"

namespace astl {
namespace {
auto QnxClockReadError(const char* operation, size_t cpu) -> astl_status_code {
  const auto error = errno;
  ASTL_LOG_ERROR(
      "QNX system utilization: {} failed for CPU {}: errno {} ({}). "
      "Reading another process's CPU clocks requires PROCMGR_AID_XPROCESS_QUERY.",
      operation, cpu, error, std::strerror(error));
  return ASTL_STATUS_INTERNAL_ERROR;
}

auto ReadProcessorStatus() -> astl::compat::expected<_sched_processors_status, astl_status_code> {
  _sched_processors_status status{};
  // This is a query only: the collector never changes CPU online state or scheduling policy.
  if (SchedCtl(SCHED_PROCESSORS_STATUS, &status, sizeof(status)) == -1) {
    const auto error = errno;
    ASTL_LOG_ERROR("QNX system utilization: cannot query online CPUs: errno {} ({})", error, std::strerror(error));
    return astl::compat::unexpected(error == ENOSYS ? ASTL_STATUS_NOT_SUPPORTED : ASTL_STATUS_INTERNAL_ERROR);
  }
  using MaskWord      = std::remove_cvref_t<decltype(status.processors_online[0])>;
  constexpr auto bits = std::numeric_limits<MaskWord>::digits;
  if (status.num_processors == 0 || status.num_processors != _syspage_ptr->num_cpu ||
      status.num_processors > std::size(status.processors_online) * bits || status.num_processors_online == 0 ||
      status.num_processors_online > status.num_processors) {
    ASTL_LOG_ERROR("QNX system utilization: unsupported or inconsistent CPU status");
    return astl::compat::unexpected(ASTL_STATUS_BAD_CONFIGURATION);
  }
  return status;
}

auto OnlineProcessors(const _sched_processors_status& status) -> std::vector<size_t> {
  using MaskWord           = std::remove_cvref_t<decltype(status.processors_online[0])>;
  constexpr auto      bits = std::numeric_limits<MaskWord>::digits;
  std::vector<size_t> processors;
  processors.reserve(status.num_processors_online);
  for (size_t cpu = 0; cpu < status.num_processors; ++cpu) {
    if ((status.processors_online[cpu / bits] & (MaskWord{1} << (cpu % bits))) != 0) {
      processors.push_back(cpu);
    }
  }
  return processors;
}
}  // namespace

auto ReadQnxCpuSnapshots() -> astl::compat::expected<QnxCpuSnapshots, astl_status_code> {
  const auto before_status = ReadProcessorStatus();
  if (!before_status) {
    return astl::compat::unexpected(before_status.error());
  }
  const auto processors = OnlineProcessors(*before_status);
  if (processors.size() != before_status->num_processors_online) {
    return astl::compat::unexpected(ASTL_STATUS_BAD_CONFIGURATION);
  }
  QnxCpuSnapshots snapshots;
  snapshots.reserve(processors.size());
  for (const auto cpu : processors) {
    // Supported bring-up target: QNX 8 Raspberry Pi 5 BSP, where procnto PID 1 has
    // idle_cpu_N at TID N+1. This mapping is BSP-validated, not a portable QNX ABI guarantee.
    // Interrupt time charged to the idle thread follows QNX accounting and remains idle here.
    const auto idle_clock = ClockId(1, static_cast<int>(cpu + 1));
    if (idle_clock == static_cast<clockid_t>(-1)) {
      return astl::compat::unexpected(QnxClockReadError("ClockId", cpu));
    }
    uint64_t before{}, idle{}, after{};
    if (ClockTime(CLOCK_MONOTONIC, nullptr, &before) == -1 || ClockTime(idle_clock, nullptr, &idle) == -1 ||
        ClockTime(CLOCK_MONOTONIC, nullptr, &after) == -1) {
      return astl::compat::unexpected(QnxClockReadError("ClockTime", cpu));
    }
    if (after < before) {
      return astl::compat::unexpected(ASTL_STATUS_BAD_CONFIGURATION);
    }
    snapshots.push_back({cpu, idle, before + (after - before) / 2});
  }
  const auto after_status = ReadProcessorStatus();
  if (!after_status) {
    return astl::compat::unexpected(after_status.error());
  }
  if (after_status->num_processors != before_status->num_processors ||
      after_status->num_processors_online != before_status->num_processors_online ||
      OnlineProcessors(*after_status) != processors) {
    ASTL_LOG_ERROR("QNX system utilization: CPU online state changed during acquisition");
    return astl::compat::unexpected(ASTL_STATUS_BAD_CONFIGURATION);
  }
  return snapshots;
}
}  // namespace astl

#endif  // ASTL_INCLUDE_QNX_SYSUTIL
