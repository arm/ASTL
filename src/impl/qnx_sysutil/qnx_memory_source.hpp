// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef QNX_MEMORY_SOURCE_HPP_
#define QNX_MEMORY_SOURCE_HPP_

#include <cstdint>
#include <functional>

#include "astl/astl_errors.h"
#include "astl_cxx_compat.hpp"

namespace astl {
// Both byte counts come from the same memory-manager reply.
struct QnxMemorySnapshot {
  uint64_t total;
  uint64_t available;

  [[nodiscard]] auto IsValid() const -> bool { return total != 0 && available <= total; }
};
using QnxMemorySnapshotReader = std::function<astl::compat::expected<QnxMemorySnapshot, astl_status_code>()>;

#ifdef ASTL_INCLUDE_QNX_SYSUTIL
auto ReadQnxMemorySnapshot() -> astl::compat::expected<QnxMemorySnapshot, astl_status_code>;
#endif
}  // namespace astl
#endif
