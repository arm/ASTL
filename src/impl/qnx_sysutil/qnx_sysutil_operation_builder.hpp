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
// No CPU index selects the whole-system total, normalized to 0..100 percent.
struct QnxCpuReadOperation : Operation {
  astl::compat::optional<size_t> cpu;
  explicit QnxCpuReadOperation(astl::compat::optional<size_t> selected_cpu) : cpu(selected_cpu) {}
};
class QnxCpuOperationBuilder {
 public:
  explicit QnxCpuOperationBuilder(astl::compat::optional<size_t> cpu) : _cpu(cpu) {}
  auto BuildOperations(const ITarget* target) const -> astl::compat::expected<OperationSequence, astl_status_code> {
    if (target == nullptr || target->GetCollectorType() != CollectorType::QNX_SYSUTIL) {
      return astl::compat::unexpected(ASTL_STATUS_BAD_ARGUMENT);
    }
    OperationSequence operations;
    operations.push_back(std::make_unique<QnxCpuReadOperation>(_cpu));
    return operations;
  }

 private:
  astl::compat::optional<size_t> _cpu;
};
}  // namespace astl
#endif
