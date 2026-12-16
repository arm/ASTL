// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "collector/collector_backend.hpp"
#include "collector/i_collector.hpp"
#include "config/astl_configuration.hpp"
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
#  include "qnx_sysutil/qnx_sysutil_collector.hpp"
#  include "qnx_sysutil/qnx_sysutil_metric_builder.hpp"
#endif

namespace astl {
namespace {
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
auto DiscoverQnxSysutil(const AstlConfiguration& /*configuration*/)
    -> astl::compat::expected<BackendTargets, astl_status_code> {
  const auto snapshot = ReadQnxCpuSnapshots();
  if (!snapshot) {
    return astl::compat::unexpected(snapshot.error());
  }
  BackendTargets      targets;
  std::vector<size_t> processors;
  processors.reserve(snapshot->size());
  for (const auto& cpu : *snapshot) {
    processors.push_back(cpu.cpu);
  }
  targets.push_back(std::make_unique<QnxSysutilTarget>(std::move(processors)));
  return targets;
}
#endif

auto BuildQnxSysutilCollector(const ITarget& target, const AstlConfiguration& configuration)
    -> astl::compat::expected<std::unique_ptr<ICollector>, astl_status_code> {
  // Saved percentage samples use the ordinary metric/replay path on every OS.
  if (configuration.load_file_path) {
    return nullptr;
  }
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
  const auto* qnx = dynamic_cast<const QnxSysutilTarget*>(&target);
  if (qnx == nullptr || qnx->Processors().empty()) {
    return astl::compat::unexpected(ASTL_STATUS_BAD_CONFIGURATION);
  }
  return std::make_unique<QnxSysutilCollector>(qnx->Processors(), &ReadQnxCpuSnapshots);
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
