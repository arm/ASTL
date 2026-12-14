// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef ASTL_GLOBAL_COLLECTION_TEST_FIXTURE_HPP_
#define ASTL_GLOBAL_COLLECTION_TEST_FIXTURE_HPP_

#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../test_includes.hpp"
#include "../../test_utilities.hpp"
#include "collector/i_collector_manager.hpp"
#include "common/metric_config.hpp"
#include "metric/metric_manager.hpp"
#include "output/output_manager.hpp"
#include "topology/topology_manager.hpp"

namespace astl::test {

enum class CollectionApi { COUNTERS, METRICS, METRIC_GROUPS };

struct TestOperationBuilder {
  static auto BuildOperations(const astl::ITarget* /*target*/)
      -> astl::compat::expected<astl::OperationSequence, astl_status_code> {
    astl::OperationSequence operations;
    operations.push_back(std::make_unique<astl::Operation>());
    return operations;
  }
};

// Keep target discovery, handle validation, operation routing and sample processing real.
// Only the collector boundary supplies deterministic samples and injected backend failures.
struct TestCollectionBackend : public astl::ICollectorManager {
  std::unordered_map<const astl::ITarget*, std::vector<astl::OperationId>> configured;
  std::unordered_map<const astl::ITarget*, astl_collection_params_t>       parameters;
  std::vector<const astl::ITarget*>                                        configure_calls;
  std::unordered_set<const astl::ITarget*>                                 active;
  std::unordered_map<const astl::ITarget*, astl_status_code>               configure_failures;
  std::unordered_map<const astl::ITarget*, astl_status_code>               clock_failures;
  std::vector<const astl::ITarget*>                                        cleared_targets;
  astl_status_code                                                         reset_status{ASTL_STATUS_SUCCESS};
  unsigned                                                                 reset_count{0};

  auto ReportCollectionCapabilities() const
      -> std::unordered_map<const astl::ITarget*, std::vector<astl::CollectorCapability>> override {
    return {};
  }
  auto RegisterRawSampleSink(astl::IRawSampleSink* sink) -> astl_status_code override {
    sink_ = sink;
    return ASTL_STATUS_SUCCESS;
  }
  auto UnregisterRawSampleSink(astl::IRawSampleSink* /*sink*/) -> astl_status_code override {
    sink_ = nullptr;
    return ASTL_STATUS_SUCCESS;
  }
  auto ConfigureCollectionOnTarget(const astl::ITarget* target, const astl_collection_params_t& params,
                                   astl::CollectionOperations&& operations) -> astl_status_code override {
    const auto configuration = std::move(operations);
    configure_calls.push_back(target);
    if (const auto failure = configure_failures.find(target); failure != configure_failures.end()) {
      return failure->second;
    }
    auto& ids = configured[target];
    ids.clear();
    for (const auto& operation : configuration.operationsOnSample) {
      ids.push_back(operation->GetId());
    }
    parameters[target] = params;
    return ASTL_STATUS_SUCCESS;
  }
  auto ClearConfiguredCollections() -> astl_status_code override {
    ++reset_count;
    if (reset_status == ASTL_STATUS_SUCCESS) {
      configured.clear();
      parameters.clear();
    }
    return reset_status;
  }
  auto ClearConfiguredCollectionOnTarget(const astl::ITarget* target) -> astl_status_code override {
    cleared_targets.push_back(target);
    configured.erase(target);
    parameters.erase(target);
    return ASTL_STATUS_SUCCESS;
  }
  auto StartOnTarget(const astl::ITarget* target) -> astl_status_code override {
    active.insert(target);
    return ASTL_STATUS_SUCCESS;
  }
  auto GetNativeClockSnapshot(const astl::ITarget* target)
      -> astl::compat::expected<astl::ClockCorrelationMap, astl_status_code> override {
    if (const auto failure = clock_failures.find(target); failure != clock_failures.end()) {
      ASTL_LOG_ERROR("Clock snapshot failed on {}: {}", target->Name(), astlStatusString(failure->second));
      return astl::compat::unexpected{failure->second};
    }
    astl::ClockCorrelationMap clocks;
    for (const auto id : configured.at(target)) {
      clocks.emplace(id, astl::OperationClockCorrelation{
                             astl::ProcessedSampleTimestamp{},
                             0, astl::NativeToMonotonicRawRatio{1, 1}
      });
    }
    return clocks;
  }
  auto PauseOnTarget(const astl::ITarget* /*target*/) -> astl_status_code override { return ASTL_STATUS_SUCCESS; }
  auto ResumeOnTarget(const astl::ITarget* /*target*/) -> astl_status_code override { return ASTL_STATUS_SUCCESS; }
  auto ReadImmediateOnTarget(const astl::ITarget* target) -> astl_status_code override {
    std::vector<astl::RawSampledData> samples;
    for (const auto id : configured.at(target)) {
      samples.emplace_back(id, astl::AstlValue{uint64_t{42}}, ++tick_);
    }
    return sink_->SinkRawSamples(target, samples);
  }
  auto StopOnTarget(const astl::ITarget* target) -> astl_status_code override {
    active.erase(target);
    return ASTL_STATUS_SUCCESS;
  }
  auto IsAnyTargetBeingCollected() const -> bool override { return !active.empty(); }

  astl::IRawSampleSink* sink_{nullptr};
  uint64_t              tick_{100};
};

struct GlobalCollectionFixture {
  ScopedOption<std::string> perfetto_guard{astl::RuntimeOptions().perfetto_path, ""};
  ScopedOption<std::string> interval_guard{astl::RuntimeOptions().interval_csv_path, ""};
  EnvVarGuard               summary_guard{astl::EnvVar::ASTL_OUTPUT_SUMMARY_CSV, ""};
  TempFileGuard             cache_guard{
      std::filesystem::temp_directory_path() /
      ("astl-global-collection-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
  std::vector<const astl::ITarget*>         targets;
  astl::Target                              detached_target{"detached", "", astl::CollectorType::SCMI};
  TestCollectionBackend*                    backend{};
  astl::MetricManager*                      manager{};
  astl::Orchestrator*                       orchestrator{};
  astl_collection_params_t                  params{sizeof(astl_collection_params_t), ASTL_NO_CACHING, 37,
                                  ASTL_COLLECTION_MODE_IMMEDIATE};
  CollectionApi                             api;
  unsigned                                  next_name{0};
  std::unique_ptr<TestOrchestratorInjector> injector;

  explicit GlobalCollectionFixture(bool use_counters, unsigned target_count = 3)
      : GlobalCollectionFixture(use_counters ? CollectionApi::COUNTERS : CollectionApi::METRICS, target_count) {}

  explicit GlobalCollectionFixture(CollectionApi selected_api, unsigned target_count = 3) : api(selected_api) {
    std::vector<std::unique_ptr<astl::ITarget>> owned_targets;
    for (unsigned index = 0; index < target_count; ++index) {
      owned_targets.push_back(
          std::make_unique<astl::Target>("global-" + std::to_string(index), "", astl::CollectorType::SCMI));
      targets.push_back(owned_targets.back().get());
    }
    auto topology   = std::make_unique<astl::TopologyManager>(std::move(owned_targets));
    auto collectors = std::make_unique<TestCollectionBackend>();
    backend         = collectors.get();
    astl::Capabilities capabilities{{astl::CollectorCapability{astl::CollectorType::SCMI}}, {}};
    auto               metrics =
        std::make_unique<astl::MetricManager>(capabilities, astl::MetricManager::MetricGroupDescriptionMap{
                                                                {"global-test", "Global collection fixture"}
    });
    manager = metrics.get();
    std::filesystem::create_directories(cache_guard.path);
    auto owned   = std::make_unique<astl::Orchestrator>(std::move(topology), std::move(collectors), std::move(metrics),
                                                        std::make_unique<astl::OutputManager>(), cache_guard.path);
    orchestrator = owned.get();
    injector     = std::make_unique<TestOrchestratorInjector>(std::move(owned));
  }

  auto AddOn(bool as_counter, const std::vector<const astl::ITarget*>& supported_targets) -> const void* {
    auto config = std::make_unique<astl::MetricConfig>(
        "value-" + std::to_string(next_name++), "", ASTL_UNITS_COUNT, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
        ASTL_METRIC_VALUE, astl::CollectorType::SCMI, TestOperationBuilder{}, astl::IdentityFormula{},
        ASTL_VALUE_UNKNOWN,
        api == CollectionApi::METRIC_GROUPS ? std::vector<std::string>{"global-test"} : std::vector<std::string>{});
    const auto status = as_counter ? manager->RegisterCounter(std::move(config), supported_targets)
                                   : manager->RegisterMetric(std::move(config), supported_targets);
    REQUIRE(status == ASTL_STATUS_SUCCESS);
    const auto handles = as_counter ? manager->GetAvailableCounters(supported_targets.front())
                                    : manager->GetAvailableMetrics(supported_targets.front());
    REQUIRE(handles.has_value());
    return handles->back();
  }

  auto Add(const std::vector<const astl::ITarget*>& supported_targets) -> const void* {
    return AddOn(api == CollectionApi::COUNTERS, supported_targets);
  }

  auto SelectionHandle(const void* handle) const -> const void* {
    if (api != CollectionApi::METRIC_GROUPS) {
      return handle;
    }
    const auto groups = manager->GetMetricGroups();
    REQUIRE(groups.size() == 1);
    return groups.front();
  }

  auto Configure(std::span<const void* const> handles) const -> astl_status_code {
    if (api == CollectionApi::METRIC_GROUPS) {
      return ConfigureMetricGroupCollection(&params, handles.data(), static_cast<uint32_t>(handles.size()));
    }
    return api == CollectionApi::COUNTERS
               ? ConfigureCounterCollection(&params, handles.data(), static_cast<uint32_t>(handles.size()))
               : ConfigureMetricCollection(&params, handles.data(), static_cast<uint32_t>(handles.size()));
  }

  auto ConfigureOnTarget(const astl::ITarget* target, std::span<const void* const> handles) const -> astl_status_code {
    if (api == CollectionApi::METRIC_GROUPS) {
      return ConfigureMetricGroupCollectionOnTarget(target, &params, handles.data(),
                                                    static_cast<uint32_t>(handles.size()));
    }
    return api == CollectionApi::COUNTERS ? ConfigureCounterCollectionOnTarget(target, &params, handles.data(),
                                                                               static_cast<uint32_t>(handles.size()))
                                          : ConfigureMetricCollectionOnTarget(target, &params, handles.data(),
                                                                              static_cast<uint32_t>(handles.size()));
  }

  void ExpectSamples(const astl::ITarget* target, const void* handle, uint32_t expected) const {
    std::array<astl_sample_t, 8> samples{};
    uint32_t                     count  = static_cast<uint32_t>(samples.size());
    const auto                   status = api == CollectionApi::COUNTERS
                                              ? GetCounterSamplesOnTarget(target, handle, samples.data(), &count)
                                              : GetMetricSamplesOnTarget(target, handle, samples.data(), &count);
    REQUIRE(status ==
            (expected == 0 && api != CollectionApi::COUNTERS ? ASTL_STATUS_NO_DATA_COLLECTED : ASTL_STATUS_SUCCESS));
    REQUIRE(count == expected);
    for (uint32_t index = 0; index < count; ++index) {
      CHECK(samples.at(index).value.ui64 == 42);
    }
  }
};
}  // namespace astl::test

#endif  // ASTL_GLOBAL_COLLECTION_TEST_FIXTURE_HPP_
