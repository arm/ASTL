// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "collector/collector_backend.hpp"
#include "collector/i_collector.hpp"
#include "config/astl_configuration.hpp"
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
#  include "astl_logger.hpp"
#  include "qnx_sysutil/qnx_sysutil_collector.hpp"
#  include "qnx_sysutil/qnx_sysutil_metric_builder.hpp"
#endif

namespace astl {
namespace {
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
auto DiscoverQnxSysutil(const AstlConfiguration& /*configuration*/)
    -> astl::compat::expected<BackendTargets, astl_status_code> {
  // A restricted process may be able to query RAM but not the idle-thread clocks.
  const auto snapshot   = ReadQnxCpuSnapshots();
  const auto memory     = ReadQnxMemorySnapshot();
  const bool has_memory = memory && memory->IsValid();
  if (!snapshot && !has_memory) {
    return astl::compat::unexpected(snapshot.error());
  }
  BackendTargets      targets;
  std::vector<size_t> processors;
  if (snapshot) {
    processors.reserve(snapshot->size());
    for (const auto& cpu : *snapshot) {
      processors.push_back(cpu.cpu);
    }
  } else {
    ASTL_LOG_WARNING("QNX system utilization: CPU clocks unavailable, exposing only memory metrics");
  }
  if (!has_memory) {
    ASTL_LOG_WARNING("QNX system utilization: memory accounting unavailable, exposing only CPU metrics");
  }
  targets.push_back(std::make_unique<QnxSysutilTarget>(std::move(processors), has_memory));
  return targets;
}
#endif

auto BuildQnxSysutilCollector(const ITarget& target, const AstlConfiguration& configuration)
    -> astl::compat::expected<std::unique_ptr<ICollector>, astl_status_code> {
  // Saved samples use the ordinary metric/replay path on every OS.
  if (configuration.load_file_path) {
    return nullptr;
  }
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
  const auto* qnx = dynamic_cast<const QnxSysutilTarget*>(&target);
  if (qnx == nullptr || (qnx->Processors().empty() && !qnx->HasMemory())) {
    return astl::compat::unexpected(ASTL_STATUS_BAD_CONFIGURATION);
  }
  return std::make_unique<QnxSysutilCollector>(qnx->Processors(), &ReadQnxCpuSnapshots,
                                               qnx->HasMemory() ? &ReadQnxMemorySnapshot : nullptr);
#else
  (void)target;
  return astl::compat::unexpected(ASTL_STATUS_NOT_SUPPORTED);
#endif
}
}  // namespace
extern const CollectorBackend kQnxSysutilBackend{CollectorType::QNX_SYSUTIL, "qnx_sysutil",
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
                                                 DiscoverQnxSysutil, BuildQnxSysutilCollector, RegisterQnxSysutilMetrics
#else
                                                 nullptr, BuildQnxSysutilCollector, nullptr
#endif
};
}  // namespace astl
