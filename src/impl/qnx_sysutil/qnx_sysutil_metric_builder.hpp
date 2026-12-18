// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef QNX_SYSUTIL_METRIC_BUILDER_HPP_
#define QNX_SYSUTIL_METRIC_BUILDER_HPP_

#include "collector/collector_backend.hpp"
#include "config/astl_configuration.hpp"
#include "metric/i_metric_manager.hpp"
#include "target.hpp"

namespace astl {
class QnxSysutilTarget : public Target {
 public:
  QnxSysutilTarget(std::vector<size_t> processors, bool has_memory)
      : Target("sysutil", "QNX native system utilization", CollectorType::QNX_SYSUTIL),
        _processors(std::move(processors)),
        _has_memory(has_memory) {}
  auto HasMemory() const -> bool { return _has_memory; }
  auto Processors() const -> const std::vector<size_t>& { return _processors; }

 private:
  std::vector<size_t> _processors;
  bool                _has_memory;
};
auto RegisterQnxSysutilMetrics(const AstlConfiguration& configuration, const BackendTargetMap& targets,
                               IMetricManager* manager) -> astl_status_code;
}  // namespace astl
#endif
