// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "astl/astl_test_hooks.h"

#include "astl_internal_status.hpp"
#include "orchestrator/orchestrator.hpp"

// Swaps out the current orchestrator's raw pointer and replaces it with a new raw pointer.
// For use only in tests, mostly tests covering the C -> C++ wrapper layer
ASTL_API auto astlInjectTestOrchestrator(astl_test_orchestrator_t  new_orchestrator,
                                         astl_test_orchestrator_t* original_orchestrator) noexcept -> astl_status_code {
  astl::ClearLastStatusString();
  if (original_orchestrator == nullptr) {
    astl::SetLastStatusFallback(ASTL_STATUS_BAD_ARGUMENT);
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  std::unique_ptr<astl::Orchestrator> replacement{static_cast<astl::Orchestrator*>(new_orchestrator)};
  *original_orchestrator = astl::Orchestrator::SwapInstanceForTest(std::move(replacement)).release();
  astl::ClearLastStatusString();
  return ASTL_STATUS_SUCCESS;
}
