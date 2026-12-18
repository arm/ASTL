// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef QNX_SYSUTIL_OPERATION_BUILDER_HPP_
#define QNX_SYSUTIL_OPERATION_BUILDER_HPP_

#include <cstddef>

#include "astl_cxx_compat.hpp"
#include "operation/operation.hpp"
#include "target.hpp"

namespace astl {
enum class QnxSysutilField { CPU_UTILIZATION, MEMORY_TOTAL, MEMORY_USED, MEMORY_UTILIZATION };

struct QnxSysutilReadOperation : Operation {
  QnxSysutilField field;
  // An absent CPU index selects the aggregate for CPU_UTILIZATION.
  astl::compat::optional<size_t> cpu;
  explicit QnxSysutilReadOperation(QnxSysutilField selected_field, astl::compat::optional<size_t> selected_cpu = {})
      : field(selected_field), cpu(selected_cpu) {}
};

class QnxSysutilOperationBuilder {
 public:
  explicit QnxSysutilOperationBuilder(QnxSysutilField field, astl::compat::optional<size_t> cpu = {})
      : _field(field), _cpu(cpu) {}
  auto BuildOperations(const ITarget* target) const -> astl::compat::expected<OperationSequence, astl_status_code> {
    if (target == nullptr || target->GetCollectorType() != CollectorType::QNX_SYSUTIL) {
      return astl::compat::unexpected(ASTL_STATUS_BAD_ARGUMENT);
    }
    OperationSequence operations;
    operations.push_back(std::make_unique<QnxSysutilReadOperation>(_field, _cpu));
    return operations;
  }

 private:
  QnxSysutilField                _field;
  astl::compat::optional<size_t> _cpu;
};
}  // namespace astl
#endif
