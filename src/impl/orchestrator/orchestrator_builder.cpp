// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "orchestrator/orchestrator_builder.hpp"

#include <atomic>
#include <chrono>
#include <memory>

#include "astl/astl_errors.h"
#include "astl_scope_exit.hpp"
#include "collector/collector_builder.hpp"
#include "common/system_info.hpp"
#include "config/astl_configuration.hpp"
#include "metric/metric_builder.hpp"
#include "orchestrator/orchestrator.hpp"
#include "output/output_builder.hpp"
#include "topology/topology_builder.hpp"

namespace fs = std::filesystem;

namespace {
auto MakeUniqueCacheDirPath(const fs::path& root) -> fs::path {
  static std::atomic<uint64_t> unique_suffix{0};
  const auto now_nanos = static_cast<uint64_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto suffix    = unique_suffix.fetch_add(1, std::memory_order_relaxed);
  return (root.empty() ? fs::temp_directory_path() : root) /
         ("astl-" + std::to_string(now_nanos) + "-" + std::to_string(suffix));
}

auto BuildRuntimeManagers(const astl::AstlConfiguration& configuration, const fs::path& cache_dir_path)
    -> astl::compat::expected<std::unique_ptr<astl::Orchestrator>, astl_status_code> {
  const auto backends         = astl::BuiltinCollectorBackends();
  auto       topology_manager = astl::BuildTopologyManager(configuration, cache_dir_path, backends);
  if (!topology_manager) {
    return astl::compat::unexpected(topology_manager.error());
  }

  // TODO(ASTL-279) - Once state machine is in place, we can skip building collector manager if loading from file
  auto collector_manager = astl::BuildCollectorManager(topology_manager.value()->GetTargets(), configuration, backends);
  if (!collector_manager) {
    return astl::compat::unexpected(collector_manager.error());
  }

  auto metric_manager =
      astl::BuildMetricManager(topology_manager.value()->GetTargets(), configuration, cache_dir_path, backends);
  if (!metric_manager) {
    return astl::compat::unexpected(metric_manager.error());
  }

  auto output_manager = astl::BuildOutputManager();
  if (!output_manager) {
    return astl::compat::unexpected(output_manager.error());
  }

  return std::make_unique<astl::Orchestrator>(std::move(*topology_manager), std::move(*collector_manager),
                                              std::move(*metric_manager), std::move(*output_manager), cache_dir_path);
}
}  // namespace

/** @brief Re-initializes all internal components of the library, setting up collectors, metrics, etc.
 */
auto BuildOrchestrator(const astl::AstlConfiguration& configuration)
    -> astl::compat::expected<std::unique_ptr<astl::Orchestrator>, astl_status_code> {
  const fs::path cache_dir_path = MakeUniqueCacheDirPath(configuration.temp_dir);
  if (!fs::create_directory(cache_dir_path)) {
    return astl::compat::unexpected(ASTL_STATUS_FILE_ERROR);
  }
  astl::compat::scope_exit cleanup([&] {
    std::error_code error;
    fs::remove_all(cache_dir_path, error);
  });
  if (configuration.load_file_path) {
    auto status = astl::Orchestrator::LoadFromFile(*configuration.load_file_path, cache_dir_path);
    if (status != ASTL_STATUS_SUCCESS) {
      ASTL_LOG_ERROR("Orchestrator::GetInstance failed to load state from ASTL file '{}'",
                     configuration.load_file_path->string());
      return astl::compat::unexpected(status);
    }
  }

  auto runtime = BuildRuntimeManagers(configuration, cache_dir_path);
  if (!runtime) {
    return runtime;
  }
  (*runtime)->SetConfiguration(configuration);
  // Publish session metadata only after every manager and sink is ready.
  if (configuration.load_file_path) {
    const auto status = astl::LoadPlatformInfoFromCacheDir(cache_dir_path);
    if (status != ASTL_STATUS_SUCCESS) {
      return astl::compat::unexpected(status);
    }
  } else {
    astl::CaptureSessionWallClockCorrelation();
    astl::ClearLoadedPlatformInfo();
  }
  cleanup.release();
  return runtime;
}
