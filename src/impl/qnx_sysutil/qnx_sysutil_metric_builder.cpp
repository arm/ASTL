// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "qnx_sysutil/qnx_sysutil_metric_builder.hpp"

#include <algorithm>
#include <array>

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
      CollectorType::QNX_SYSUTIL, QnxSysutilOperationBuilder{QnxSysutilField::CPU_UTILIZATION, cpu}, IdentityFormula{},
      ASTL_VALUE_UNKNOWN, std::vector<std::string>{"cpu"}, "qnx_sysutil::" + name);
  return manager.RegisterMetric(std::move(config), {&target});
}

auto RegisterQnxMemoryMetrics(const QnxSysutilTarget& target, IMetricManager& manager) -> astl_status_code {
  struct Definition {
    const char*     name;
    const char*     description;
    QnxSysutilField field;
  };
  constexpr std::array metrics{
      Definition{"memory.total",       "Total physical memory reported by QNX", QnxSysutilField::MEMORY_TOTAL      },
      Definition{"memory.used",        "Total minus available physical memory", QnxSysutilField::MEMORY_USED       },
      Definition{"memory.utilization", "Percentage of physical memory in use",  QnxSysutilField::MEMORY_UTILIZATION}
  };
  for (const auto& [name, description, field] : metrics) {
    const bool percent = field == QnxSysutilField::MEMORY_UTILIZATION;
    auto       config  = std::make_unique<MetricConfig>(
        name, description, percent ? ASTL_UNITS_PERCENT : ASTL_UNITS_BYTES,
        percent ? ASTL_VALUE_FLOAT64 : ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN, ASTL_METRIC_VALUE,
        CollectorType::QNX_SYSUTIL, QnxSysutilOperationBuilder{field}, IdentityFormula{}, ASTL_VALUE_UNKNOWN,
        std::vector<std::string>{"memory"}, std::string{"qnx_sysutil::"} + name);
    if (const auto status = manager.RegisterMetric(std::move(config), {&target}); status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  return ASTL_STATUS_SUCCESS;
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
    if (qnx == nullptr || (qnx->Processors().empty() && !qnx->HasMemory()) ||
        !std::ranges::is_sorted(qnx->Processors()) ||
        std::adjacent_find(qnx->Processors().begin(), qnx->Processors().end()) != qnx->Processors().end()) {
      return ASTL_STATUS_BAD_CONFIGURATION;
    }
    if (qnx->HasMemory()) {
      if (const auto status = RegisterQnxMemoryMetrics(*qnx, *manager); status != ASTL_STATUS_SUCCESS) {
        return status;
      }
    }
    if (qnx->Processors().empty()) {
      continue;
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
