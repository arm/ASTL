// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "qnx_sysutil/qnx_sysutil_metric_builder.hpp"

#include <algorithm>

#include "qnx_sysutil/qnx_sysutil_operation_builder.hpp"

namespace astl {
namespace {
auto RegisterQnxCpuMetric(const QnxSysutilTarget& target, IMetricManager& manager, astl::compat::optional<size_t> cpu)
    -> astl_status_code {
  const auto name   = "cpu." + (cpu ? std::to_string(*cpu) : "total") + ".utilization";
  auto       config = std::make_unique<MetricConfig>(
      name,
      cpu ? "Logical CPU non-idle percentage under QNX idle-thread accounting"
                : "Aggregate CPU non-idle percentage under QNX idle-thread accounting",
      ASTL_UNITS_PERCENT, ASTL_VALUE_FLOAT64, ASTL_METRIC_IDENTIFIER_UNKNOWN, ASTL_METRIC_VALUE,
      CollectorType::QNX_SYSUTIL, QnxCpuOperationBuilder{cpu}, IdentityFormula{}, ASTL_VALUE_UNKNOWN,
      std::vector<std::string>{"cpu"}, "qnx_sysutil::" + name);
  return manager.RegisterMetric(std::move(config), {&target});
}
}  // namespace

auto RegisterQnxSysutilMetrics(const AstlConfiguration& /*configuration*/, const BackendTargetMap& targets,
                               IMetricManager* manager) -> astl_status_code {
  if (manager == nullptr) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  const auto found = targets.find(CollectorType::QNX_SYSUTIL);
  if (found == targets.end()) {
    return ASTL_STATUS_SUCCESS;
  }
  for (const auto* target : found->second) {
    const auto* qnx = dynamic_cast<const QnxSysutilTarget*>(target);
    if (qnx == nullptr || qnx->Processors().empty() || !std::ranges::is_sorted(qnx->Processors()) ||
        std::adjacent_find(qnx->Processors().begin(), qnx->Processors().end()) != qnx->Processors().end()) {
      return ASTL_STATUS_BAD_CONFIGURATION;
    }
    auto status = RegisterQnxCpuMetric(*qnx, *manager, astl::compat::nullopt);
    if (status != ASTL_STATUS_SUCCESS) {
      return status;
    }
    for (const auto cpu : qnx->Processors()) {
      status = RegisterQnxCpuMetric(*qnx, *manager, cpu);
      if (status != ASTL_STATUS_SUCCESS) {
        return status;
      }
    }
  }
  return ASTL_STATUS_SUCCESS;
}
}  // namespace astl
