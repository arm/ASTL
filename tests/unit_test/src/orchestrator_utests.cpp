// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "../../mock_classes.hpp"
#include "../../orchestrator_lifecycle_test_utils.hpp"
#include "../../test_includes.hpp"  // include before catch2
#include "../../test_utilities.hpp"
#include "astl/astl.h"
#include "astl/astl_errors.h"
#include "astl/astl_test_hooks.h"
#include "astl_cxx_compat.hpp"
#include "astl_internal_status.hpp"
#include "common/capabilities.hpp"
#include "common/clock_correlation.hpp"
#include "common/i_raw_sample_sink.hpp"
#include "common/metric_config.hpp"
#include "common/system_info.hpp"
#include "metric/delta_metric.hpp"
#include "metric/metric_manager.hpp"
#include "metric/sampled_value_metric.hpp"
#include "operation/operation_builder.hpp"
#include "orchestrator/orchestrator.hpp"
#include "scmi/scmi_target.hpp"
#include "serdes/archive_utils.hpp"
#include "serdes/protobuf_serdes.hpp"
#include "target.hpp"
#include "topology/topology_manager.hpp"

using Catch::Matchers::ContainsSubstring;
using trompeloeil::_;

TEST_CASE("Orchestrator ctor", "[Orchestrator]") {
  // configure managers
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, ProcessRawSamples(_)).RETURN(ASTL_STATUS_COLLECTION_ALREADY_STOPPED);
  auto output_manager   = std::make_unique<MockOutputManager>();
  auto topology_manager = std::make_unique<MockTopologyManager>();

  SECTION("All nullptrs") {
    REQUIRE_THROWS_MATCHES(astl::Orchestrator(nullptr, nullptr, nullptr, nullptr, ""), std::invalid_argument,
                           MessageMatches(ContainsSubstring("requires non-null")));
  }

  SECTION("null topology_manager") {
    REQUIRE_THROWS_MATCHES(
        // since the 'SECTION' macros break the test case up into independent runs,
        // we're not _actually_ moving the same variables like collector-manager multiple times,
        // even though it looks like that syntactically. cppcheck can't properly expand the `SECTION` macro,
        // so we'll suppress the (moving a moved-from variable) warning here.
        // cppcheck-suppress accessMoved
        astl::Orchestrator(nullptr, std::move(collector_manager), std::move(metric_manager), std::move(output_manager),
                           ""),
        std::invalid_argument, MessageMatches(ContainsSubstring("requires non-null")));
  }
  // cppcheck-suppress-begin accessMoved
  SECTION("null collector_manager") {
    REQUIRE_THROWS_MATCHES(astl::Orchestrator(std::move(topology_manager), nullptr, std::move(metric_manager),
                                              std::move(output_manager), ""),
                           std::invalid_argument, MessageMatches(ContainsSubstring("requires non-null")));
  }

  SECTION("null metric_manager") {
    REQUIRE_THROWS_MATCHES(astl::Orchestrator(std::move(topology_manager), std::move(collector_manager), nullptr,
                                              std::move(output_manager), ""),
                           std::invalid_argument, MessageMatches(ContainsSubstring("requires non-null")));
  }

  SECTION("null output_manager") {
    REQUIRE_THROWS_MATCHES(astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                              std::move(metric_manager), nullptr, ""),
                           std::invalid_argument, MessageMatches(ContainsSubstring("requires non-null")));
  }
  // cppcheck-suppress-end accessMoved
}

TEST_CASE("Orchestrator-Collection", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  // ALLOW_CALL(*topology_manager, SetTargets(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();
  auto orchestrator   = astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                           std::move(metric_manager), std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  const std::string    mock_target_name{"mock_target"};
  ALLOW_CALL(*mock_target, Name()).RETURN(mock_target_name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  ALLOW_CALL(*mock_target, GetProperties(_))
      .SIDE_EFFECT(_1->handle = mock_target_handle; _1->name = mock_target_name.c_str())
      .RETURN(ASTL_STATUS_SUCCESS);
  std::vector<std::unique_ptr<astl::ITarget>> mock_targets;
  mock_targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(mock_targets)) == ASTL_STATUS_SUCCESS);

  auto unexpected_target = std::make_unique<MockTarget>();

  SECTION("PauseCollection", "[invalid-parameters]") {
    REQUIRE(orchestrator.PauseCollection(nullptr) == ASTL_STATUS_INVALID_TARGET_HANDLE);
    REQUIRE(orchestrator.PauseCollection(unexpected_target.get()) == ASTL_STATUS_INVALID_TARGET_HANDLE);
  }

  SECTION("Pause/Resume lifecycle") {
    // Acquire target
    const auto& targets = orchestrator.GetTargets();
    REQUIRE(targets.size() == 1);
    auto* target = targets[0].get();

    // Unconfigured collections reject every lifecycle operation consistently.
    REQUIRE(orchestrator.PauseCollection(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
    REQUIRE(orchestrator.ResumeCollection(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);

    // Not wiring a full re-init; rely on existing mock expectations if any
    // Start should fail if not configured; expect COLLECTION_NOT_CONFIGURED
    REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
  }

  SECTION("ResumeCollection", "[invalid-parameters]") {
    REQUIRE(orchestrator.ResumeCollection(nullptr) == ASTL_STATUS_INVALID_TARGET_HANDLE);
    REQUIRE(orchestrator.ResumeCollection(unexpected_target.get()) == ASTL_STATUS_INVALID_TARGET_HANDLE);
  }

  SECTION("StopCollection", "[invalid-parameters]") {
    REQUIRE(orchestrator.StopCollection(nullptr) == ASTL_STATUS_INVALID_TARGET_HANDLE);
    REQUIRE(orchestrator.StopCollection(unexpected_target.get()) == ASTL_STATUS_INVALID_TARGET_HANDLE);
  }
}

TEST_CASE("Orchestrator-BulkStateQuery", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  // Lifecycle operations expectations
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StartOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, PauseOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ResumeOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  // Insert a single target
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  std::vector<std::unique_ptr<astl::ITarget>> mock_targets;
  mock_targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(mock_targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  // Initial state snapshot
  auto states = orchestrator.GetAllTargetCollectionStates();
  REQUIRE(states.size() == 1);
  auto it = states.find(target);
  REQUIRE(it != states.end());
  REQUIRE(it->second == astl::Orchestrator::TargetCollectionState::UNCONFIGURED);

  // Configure metric collection (will transition to CONFIGURED)
  // Provide minimal dummy configuration inputs
  // NOTE: Configuration path not yet producing CONFIGURED state via public metric API in tests.
  // Since ConfigureMetricCollection currently performs validation without real metrics, force state change manually
  // by emulating collector configuration success path via direct map update through public API call we have.
  // Use ConfigureMetricCollection with empty metrics; expect METRIC_NOT_SUPPORTED or INTERNAL errors -> we cannot rely.
  // Instead, simulate configuration by calling StartCollection (will fail) is not enough; directly test states after
  // manual insertion not possible. So skip to start attempt which should yield COLLECTION_NOT_CONFIGURED and leave
  // state UNCONFIGURED.
  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);

  // Manually emulate configuration via internal map is not exposed; so we limit test to validating snapshot updates
  // after pause/resume attempts yield no transitions.
  states = orchestrator.GetAllTargetCollectionStates();
  it     = states.find(target);
  REQUIRE(it != states.end());
  REQUIRE(it->second == astl::Orchestrator::TargetCollectionState::UNCONFIGURED);

  // Force pause should return NOT_CONFIGURED and not change state
  REQUIRE(orchestrator.PauseCollection(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
  states = orchestrator.GetAllTargetCollectionStates();
  it     = states.find(target);
  REQUIRE(it != states.end());
  REQUIRE(it->second == astl::Orchestrator::TargetCollectionState::UNCONFIGURED);

  // Force resume should return NOT_CONFIGURED and not change state
  REQUIRE(orchestrator.ResumeCollection(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
  states = orchestrator.GetAllTargetCollectionStates();
  it     = states.find(target);
  REQUIRE(it != states.end());
  REQUIRE(it->second == astl::Orchestrator::TargetCollectionState::UNCONFIGURED);
}

TEST_CASE("Orchestrator-TargetCollectionStateToString", "[Orchestrator]") {
  using astl::Orchestrator;
  REQUIRE(std::string(Orchestrator::TargetCollectionStateToString(Orchestrator::TargetCollectionState::UNCONFIGURED)) ==
          "UNCONFIGURED");
  REQUIRE(std::string(Orchestrator::TargetCollectionStateToString(Orchestrator::TargetCollectionState::CONFIGURED)) ==
          "CONFIGURED");
  REQUIRE(std::string(Orchestrator::TargetCollectionStateToString(Orchestrator::TargetCollectionState::STARTING)) ==
          "STARTING");
  REQUIRE(std::string(Orchestrator::TargetCollectionStateToString(Orchestrator::TargetCollectionState::STARTED)) ==
          "STARTED");
  REQUIRE(std::string(Orchestrator::TargetCollectionStateToString(Orchestrator::TargetCollectionState::PAUSED)) ==
          "PAUSED");
  REQUIRE(std::string(Orchestrator::TargetCollectionStateToString(Orchestrator::TargetCollectionState::STOPPED)) ==
          "STOPPED");
}

TEST_CASE("Orchestrator-StopCollection", "[Orchestrator]") {
  //  start up targets
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  const std::string    mock_target_name{"mock_target"};
  ALLOW_CALL(*mock_target, Name()).RETURN(mock_target_name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  ALLOW_CALL(*mock_target, GetProperties(_))
      .SIDE_EFFECT(_1->handle = mock_target_handle; _1->name = mock_target_name.c_str())
      .RETURN(ASTL_STATUS_SUCCESS);
  static const std::string name = "mock_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(name);
  std::vector<std::unique_ptr<astl::ITarget>> mock_targets;
  mock_targets.push_back(std::move(mock_target));

  // configure managers
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_COLLECTION_ALREADY_STOPPED);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, ProcessRawSamples(_)).RETURN(ASTL_STATUS_COLLECTION_ALREADY_STOPPED);

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();

  auto topology_manager = std::make_unique<MockTopologyManager>();
  REQUIRE(topology_manager->SetTargets(std::move(mock_targets)) == ASTL_STATUS_SUCCESS);
  REQUIRE(topology_manager->GetTargets().size() == 1);

  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  const auto&        target_ptr = orchestrator.GetTargets()[0];
  REQUIRE(orchestrator.StopCollection(target_ptr.get()) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
}

TEST_CASE("Orchestrator::ReadImmediate delegates to CollectorManager", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*collector_manager, ReadImmediateOnTarget(_)).RETURN(ASTL_STATUS_INTERNAL_ERROR);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  TestTargetBase target{"immediate-target"};
  REQUIRE(orchestrator.ReadImmediate(&target) == ASTL_STATUS_INTERNAL_ERROR);
}

TEST_CASE("Orchestrator::VisitProcessedMetricSampleBatches validates inputs and uses fast path", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                                        target_uptr = std::make_unique<TestTargetBase>("processed-target");
  auto*                                       target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  TestMetricBase                                metric{"processed-metric"};
  const std::vector<astl::ProcessedSampledData> processed_samples{
      {astl::AstlValue{uint64_t{9}}, astl::ProcessedSampleTimestamp{}}
  };

  const auto consumer = [](std::span<const astl::ProcessedSampledData>) { return ASTL_STATUS_SUCCESS; };
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(nullptr, target, consumer) == ASTL_STATUS_BAD_ARGUMENT);
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(&metric, nullptr, consumer) == ASTL_STATUS_BAD_ARGUMENT);

  REQUIRE(orchestrator.SinkProcessedSamples(target, &metric, processed_samples) == ASTL_STATUS_SUCCESS);

  std::vector<astl::ProcessedSampledData> visited_samples;
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(
              &metric, target, [&](std::span<const astl::ProcessedSampledData> batch) {
                visited_samples.insert(visited_samples.end(), batch.begin(), batch.end());
                return ASTL_STATUS_SUCCESS;
              }) == ASTL_STATUS_SUCCESS);
  REQUIRE(visited_samples.size() == 1);
  REQUIRE(visited_samples.front().value == astl::AstlValue{uint64_t{9}});
}

TEST_CASE("Orchestrator validates ASTL_SAMPLE_BATCH_SIZE for in-memory batch visits", "[Orchestrator][batch]") {
  std::string              configured_value;
  std::vector<std::size_t> expected_batch_sizes;
  SECTION("valid override") {
    configured_value     = "2";
    expected_batch_sizes = {2, 2, 1};
  }
  SECTION("unset uses default") {
    configured_value     = "";
    expected_batch_sizes = {5};
  }
  SECTION("zero uses default") {
    configured_value     = "0";
    expected_batch_sizes = {5};
  }
  SECTION("malformed value uses default") {
    configured_value     = "invalid";
    expected_batch_sizes = {5};
  }
  SECTION("excessive value uses default") {
    configured_value     = "1048577";
    expected_batch_sizes = {5};
  }
  EnvVarGuard batch_size_guard{astl::EnvVar::ASTL_SAMPLE_BATCH_SIZE, configured_value};

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  auto output_manager = std::make_unique<MockOutputManager>();

  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  auto               target_uptr = std::make_unique<TestTargetBase>("configured-batch-target");
  auto*              target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  TestMetricBase                          metric{"configured-batch-metric"};
  std::vector<astl::ProcessedSampledData> samples;
  for (uint64_t value = 0; value < 5; ++value) {
    samples.push_back({astl::AstlValue{value}, astl::ProcessedSampleTimestamp{}});
  }
  REQUIRE(orchestrator.SinkProcessedSamples(target, &metric, samples) == ASTL_STATUS_SUCCESS);

  std::vector<std::size_t> visited_batch_sizes;
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(&metric, target,
                                                         [&](std::span<const astl::ProcessedSampledData> batch) {
                                                           visited_batch_sizes.push_back(batch.size());
                                                           return ASTL_STATUS_SUCCESS;
                                                         }) == ASTL_STATUS_SUCCESS);
  REQUIRE(visited_batch_sizes == expected_batch_sizes);
}

TEST_CASE("Orchestrator::ConsumeProcessedMetricSamplesIfUncached only consumes no-cache targets", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  astl::MetricConfig                config{"consumable-metric",
                            "",
                            ASTL_UNITS_CELSIUS,
                            ASTL_VALUE_UINT64,
                            ASTL_METRIC_IDENTIFIER_UNKNOWN,
                            ASTL_METRIC_VALUE,
                            astl::CollectorType::UNKNOWN,
                            astl::NullOperationBuilder{}};
  astl::SampledValueMetric          metric{&config, nullptr, nullptr};
  const astl::IMetric*              metric_view = &metric;
  std::vector<astl_metric_handle_t> available_metrics{&metric};
  auto                              metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                                        target_uptr = std::make_unique<TestTargetBase>("consume-target");
  auto*                                       target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  astl_collection_params_t params{};
  params.size            = sizeof(params);
  params.collection_mode = ASTL_COLLECTION_MODE_IMMEDIATE;
  std::array<astl_metric_handle_t, 1> metrics{&metric};

  const std::vector<astl::ProcessedSampledData> processed_samples{
      {astl::AstlValue{uint64_t{13}}, astl::ProcessedSampleTimestamp{}}
  };

  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(metric.ReceiveRawSample(astl::NormalizedSampledData{1, astl::AstlValue{uint64_t{13}}}) ==
          ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.SinkProcessedSamples(target, &metric, processed_samples) == ASTL_STATUS_SUCCESS);
  orchestrator.ConsumeProcessedMetricSamplesIfUncached(metric_view, target);
  std::size_t cached_count{0};
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(&metric, target,
                                                         [&](std::span<const astl::ProcessedSampledData> batch) {
                                                           cached_count += batch.size();
                                                           return ASTL_STATUS_SUCCESS;
                                                         }) == ASTL_STATUS_SUCCESS);
  REQUIRE(cached_count == 1);
  REQUIRE(metric.Summarize() == ASTL_STATUS_SUCCESS);
  REQUIRE(metric.GetSummaryData().avg == astl::AstlValue{uint64_t{13}});

  params.flags = ASTL_NO_CACHING;
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.SinkProcessedSamples(target, &metric, processed_samples) == ASTL_STATUS_SUCCESS);
  orchestrator.ConsumeProcessedMetricSamplesIfUncached(metric_view, target);
  std::size_t consumed_count{0};
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(&metric, target,
                                                         [&](std::span<const astl::ProcessedSampledData> batch) {
                                                           consumed_count += batch.size();
                                                           return ASTL_STATUS_SUCCESS;
                                                         }) == ASTL_STATUS_SUCCESS);
  REQUIRE(consumed_count == 0);
  REQUIRE(metric.Summarize() == ASTL_STATUS_SUCCESS);
  REQUIRE(metric.GetSummaryData().min == astl::AstlValue{uint64_t{13}});
  REQUIRE(metric.GetSummaryData().max == astl::AstlValue{uint64_t{13}});
  REQUIRE(metric.GetSummaryData().avg == astl::AstlValue{uint64_t{13}});

  // Consuming the retrieval buffer must preserve accumulated statistics across batches.
  uint64_t sum   = 13;
  uint64_t count = 1;
  for (uint64_t value : {uint64_t{27}, uint64_t{41}, uint64_t{55}}) {
    sum += value;
    ++count;
    REQUIRE(metric.ReceiveRawSample(astl::NormalizedSampledData{1, astl::AstlValue{value}}) == ASTL_STATUS_SUCCESS);
    REQUIRE(metric.Summarize() == ASTL_STATUS_SUCCESS);
    REQUIRE(metric.GetSummaryData().avg == astl::AstlValue{sum / count});
    const std::vector<astl::ProcessedSampledData> next_samples{
        {astl::AstlValue{value}, astl::ProcessedSampleTimestamp{}}
    };
    REQUIRE(orchestrator.SinkProcessedSamples(target, &metric, next_samples) == ASTL_STATUS_SUCCESS);
    orchestrator.ConsumeProcessedMetricSamplesIfUncached(metric_view, target);
  }
}

TEST_CASE("Orchestrator::VisitProcessedMetricSampleBatches returns empty when cache is absent", "[Orchestrator]") {
  const auto      cache_dir = std::filesystem::temp_directory_path() / "astl_missing_processed_cache";
  std::error_code remove_error_code;
  std::filesystem::remove_all(cache_dir, remove_error_code);

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), cache_dir);

  auto                                        target_uptr = std::make_unique<TestTargetBase>("missing-cache-target");
  auto*                                       target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  TestMetricBase metric{"missing-cache-metric"};
  std::size_t    visited_count{0};
  const auto     status = orchestrator.VisitProcessedMetricSampleBatches(
      &metric, target, [&](std::span<const astl::ProcessedSampledData> batch) {
        visited_count += batch.size();
        return ASTL_STATUS_SUCCESS;
      });
  REQUIRE(status == ASTL_STATUS_SUCCESS);
  REQUIRE(visited_count == 0);
}

TEST_CASE("Orchestrator::VisitProcessedMetricSampleBatches returns error when raw cache cannot be read",
          "[Orchestrator]") {
  const auto      cache_dir = std::filesystem::temp_directory_path() / "astl_unreadable_processed_cache";
  TempFileGuard   cache_guard(cache_dir);
  std::error_code create_error_code;
  std::filesystem::create_directories(cache_dir, create_error_code);
  REQUIRE_FALSE(create_error_code);

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), cache_dir);

  auto                                        target_uptr = std::make_unique<TestTargetBase>("unreadable-cache-target");
  auto*                                       target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  const auto cache_file_path = cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension);
  std::filesystem::create_directories(cache_file_path, create_error_code);
  REQUIRE_FALSE(create_error_code);

  TestMetricBase metric{"unreadable-cache-metric"};
  const auto     status = orchestrator.VisitProcessedMetricSampleBatches(
      &metric, target, [](std::span<const astl::ProcessedSampledData>) { return ASTL_STATUS_SUCCESS; });
  REQUIRE(status == ASTL_STATUS_INTERNAL_ERROR);
}

TEST_CASE("Orchestrator::VisitProcessedMetricSampleBatches replays raw cache in serialized batches", "[Orchestrator]") {
  const auto      cache_dir = std::filesystem::temp_directory_path() / "astl_batch_replay_processed_cache";
  TempFileGuard   cache_guard(cache_dir);
  std::error_code create_error_code;
  std::filesystem::create_directories(cache_dir, create_error_code);
  REQUIRE_FALSE(create_error_code);

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto  metric_manager     = std::make_unique<MockMetricManager>();
  auto* metric_manager_raw = metric_manager.get();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), cache_dir);

  auto                                        target_uptr = std::make_unique<TestTargetBase>("batch-replay-target");
  auto*                                       target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  const std::vector<astl::RawSampledData> batch1{
      astl::RawSampledData{astl::OperationId{1}, astl::AstlValue{uint64_t{10}}, uint64_t{100}},
      astl::RawSampledData{astl::OperationId{1}, astl::AstlValue{uint64_t{20}}, uint64_t{200}},
  };
  const std::vector<astl::RawSampledData> batch2{
      astl::RawSampledData{astl::OperationId{1}, astl::AstlValue{uint64_t{30}}, uint64_t{300}},
  };

  const auto    cache_file_path = cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension);
  std::ofstream cache_file(cache_file_path, std::ios::binary);
  REQUIRE(cache_file.good());
  REQUIRE(astl::ProtobufSerDes::Serialize(batch1, cache_file) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::ProtobufSerDes::Serialize(batch2, cache_file) == ASTL_STATUS_SUCCESS);
  cache_file.close();

  struct SummarizedMetric : TestMetricBase {
    using TestMetricBase::TestMetricBase;
    int  summaries{0};
    auto Summarize() -> astl_status_code override {
      ++summaries;
      return ASTL_STATUS_SUCCESS;
    }
  };
  std::vector<std::vector<astl::RawSampledData>> replayed_batches;
  SummarizedMetric                               metric{"batch-replay-metric"};
  const auto                                     record_replayed_batch = [&](astl::RawSamplesMap& raw_samples) {
    REQUIRE(raw_samples.size() == 1);
    const auto target_samples_it = raw_samples.find(target);
    REQUIRE(target_samples_it != raw_samples.end());
    replayed_batches.push_back(target_samples_it->second);
    std::vector<astl::ProcessedSampledData> processed;
    processed.reserve(target_samples_it->second.size());
    for (const auto& sample : target_samples_it->second) {
      processed.push_back({sample.value, astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{sample.raw_tick}}});
    }
    REQUIRE(orchestrator.SinkProcessedSamples(target, &metric, processed) == ASTL_STATUS_SUCCESS);
  };

  trompeloeil::sequence replay_sequence;
  REQUIRE_CALL(*metric_manager_raw, ResetMetricOnTarget(target, &metric))
      .IN_SEQUENCE(replay_sequence)
      .RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*metric_manager_raw, ProcessRawSamplesForMetric(_, &metric))
      .TIMES(2)
      .IN_SEQUENCE(replay_sequence)
      .LR_SIDE_EFFECT(record_replayed_batch(_1))
      .RETURN(ASTL_STATUS_SUCCESS);
  FORBID_CALL(*metric_manager_raw, SummarizeMetrics());

  std::vector<astl::ProcessedSampledData> first_visit;
  std::vector<astl::ProcessedSampledData> copy_visit;
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatchesTwice(
              &metric, target,
              [&](std::span<const astl::ProcessedSampledData> batch) {
                first_visit.insert(first_visit.end(), batch.begin(), batch.end());
                return ASTL_STATUS_SUCCESS;
              },
              [&](std::span<const astl::ProcessedSampledData> batch) {
                copy_visit.insert(copy_visit.end(), batch.begin(), batch.end());
                return ASTL_STATUS_SUCCESS;
              }) == ASTL_STATUS_SUCCESS);

  // A neighboring summary-style request for the same small metric reuses the bounded recent
  // replay instead of scanning and processing the target cache again.
  std::vector<astl::ProcessedSampledData> second_visit;
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(
              &metric, target, [&](std::span<const astl::ProcessedSampledData> batch) {
                second_visit.insert(second_visit.end(), batch.begin(), batch.end());
                return ASTL_STATUS_SUCCESS;
              }) == ASTL_STATUS_SUCCESS);

  REQUIRE(metric.summaries == 1);
  REQUIRE(replayed_batches.size() == 2);
  REQUIRE(replayed_batches[0].size() == 2);
  REQUIRE(replayed_batches[1].size() == 1);
  REQUIRE(replayed_batches[0][0].value == astl::AstlValue{uint64_t{10}});
  REQUIRE(replayed_batches[0][1].value == astl::AstlValue{uint64_t{20}});
  REQUIRE(replayed_batches[1][0].value == astl::AstlValue{uint64_t{30}});
  REQUIRE(copy_visit.size() == first_visit.size());
  REQUIRE(second_visit.size() == first_visit.size());
  for (std::size_t index = 0; index < first_visit.size(); ++index) {
    REQUIRE(copy_visit[index].value == first_visit[index].value);
    REQUIRE(copy_visit[index].timestamp == first_visit[index].timestamp);
    REQUIRE(second_visit[index].value == first_visit[index].value);
    REQUIRE(second_visit[index].timestamp == first_visit[index].timestamp);
  }
}

TEST_CASE("Orchestrator::VisitProcessedMetricSampleBatches computes delta across serialized raw cache batches",
          "[Orchestrator]") {
  constexpr auto  op_id     = astl::OperationId{17};
  const auto      cache_dir = std::filesystem::temp_directory_path() / "astl_delta_cross_batch_replay_processed_cache";
  TempFileGuard   cache_guard(cache_dir);
  std::error_code create_error_code;
  std::filesystem::create_directories(cache_dir, create_error_code);
  REQUIRE_FALSE(create_error_code);

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  astl::Capabilities caps{{astl::CollectorCapability{astl::CollectorType::SCMI}}, {astl::SystemCapability{}}};
  auto               metric_manager     = std::make_unique<astl::MetricManager>(caps);
  auto*              metric_manager_raw = metric_manager.get();

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), cache_dir);

  auto  target_uptr = std::make_unique<TestTargetBase>("delta-cross-batch-target");
  auto* target      = target_uptr.get();
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target_uptr));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  auto delta_config = std::make_unique<astl::MetricConfig>(
      "energy_delta", "Energy delta", ASTL_UNITS_JOULES, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
      ASTL_METRIC_DELTA, astl::CollectorType::SCMI, astl::NullOperationBuilder{});
  auto  delta_metric     = std::make_unique<astl::DeltaMetric>(delta_config.get(), target, metric_manager_raw);
  auto* delta_metric_raw = delta_metric.get();
  astl::MetricManagerTestAccessor::InjectMetric(*metric_manager_raw, std::move(delta_metric), std::move(delta_config),
                                                target);
  astl::MetricManagerTestAccessor::InjectOperation(*metric_manager_raw, target, op_id, delta_metric_raw);
  metric_manager_raw->SetClockCorrelations({
      {op_id,
       astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}},
                                       astl::HwClockTicks{0}, astl::MakeTickRatio<astl::SampleMicroseconds>()}}
  });

  const std::vector<astl::RawSampledData> batch1{
      astl::RawSampledData{op_id, astl::AstlValue{uint64_t{100}}, uint64_t{100}},
  };
  const std::vector<astl::RawSampledData> batch2{
      astl::RawSampledData{op_id, astl::AstlValue{uint64_t{175}}, uint64_t{200}},
  };

  const auto    cache_file_path = cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension);
  std::ofstream cache_file(cache_file_path, std::ios::binary);
  REQUIRE(cache_file.good());
  REQUIRE(astl::ProtobufSerDes::Serialize(batch1, cache_file) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::ProtobufSerDes::Serialize(batch2, cache_file) == ASTL_STATUS_SUCCESS);
  cache_file.close();

  std::vector<astl::ProcessedSampledData> initial_samples;
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(
              delta_metric_raw, target, [&](std::span<const astl::ProcessedSampledData> batch) {
                initial_samples.insert(initial_samples.end(), batch.begin(), batch.end());
                return ASTL_STATUS_SUCCESS;
              }) == ASTL_STATUS_SUCCESS);
  REQUIRE(initial_samples.size() == 1);
  REQUIRE(initial_samples.front().value == astl::AstlValue{uint64_t{75}});

  // A sample that has not reached the disk rollover threshold is part of the
  // same stable visit and keeps delta state from the preceding disk batch.
  std::vector<astl::RawSampledData> trailing_samples{
      astl::RawSampledData{op_id, astl::AstlValue{uint64_t{250}}, uint64_t{300}},
  };
  REQUIRE(orchestrator.SinkRawSamples(target, trailing_samples) == ASTL_STATUS_SUCCESS);

  std::vector<astl::ProcessedSampledData> visited_samples;
  REQUIRE(orchestrator.VisitProcessedMetricSampleBatches(
              delta_metric_raw, target, [&](std::span<const astl::ProcessedSampledData> batch) {
                visited_samples.insert(visited_samples.end(), batch.begin(), batch.end());
                return ASTL_STATUS_SUCCESS;
              }) == ASTL_STATUS_SUCCESS);
  REQUIRE(visited_samples.size() == 2);
  REQUIRE(visited_samples[0].value == astl::AstlValue{uint64_t{75}});
  REQUIRE(visited_samples[1].value == astl::AstlValue{uint64_t{75}});
  REQUIRE(visited_samples[0].timestamp < visited_samples[1].timestamp);
}

TEST_CASE("Orchestrator::LoadFromFile short-circuits when instance already exists", "[Orchestrator][cache]") {
  namespace fs = std::filesystem;

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  auto output_manager = std::make_unique<MockOutputManager>();

  auto orchestrator = std::make_unique<astl::Orchestrator>(std::move(topology_manager), std::move(collector_manager),
                                                           std::move(metric_manager), std::move(output_manager), "");
  TestOrchestratorInjector injector(std::move(orchestrator));

  const fs::path bogus_file = fs::temp_directory_path() / "already_initialized.astl";
  const fs::path cache_dir  = fs::temp_directory_path() / "already_initialized_cache";

  REQUIRE(astl::Orchestrator::LoadFromFile(bogus_file, cache_dir) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Orchestrator-SinkRawSamples empty span no-op", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();
  auto orchestrator   = astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                           std::move(metric_manager), std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  const std::string    mock_target_name{"mock_target"};
  ALLOW_CALL(*mock_target, Name()).RETURN(mock_target_name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  ALLOW_CALL(*mock_target, GetProperties(_))
      .SIDE_EFFECT(_1->handle = mock_target_handle; _1->name = mock_target_name.c_str())
      .RETURN(ASTL_STATUS_SUCCESS);
  std::vector<std::unique_ptr<astl::ITarget>> mock_targets;
  mock_targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(mock_targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  std::vector<astl::RawSampledData> none;
  REQUIRE(orchestrator.SinkRawSamples(target, none) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Orchestrator-SinkRawSamples bulk growth then skip reserve", "[Orchestrator]") {
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  auto output_manager = std::make_unique<MockOutputManager>();
  auto orchestrator   = astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                           std::move(metric_manager), std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  const std::string    mock_target_name{"mock_target"};
  ALLOW_CALL(*mock_target, Name()).RETURN(mock_target_name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  ALLOW_CALL(*mock_target, GetProperties(_))
      .SIDE_EFFECT(_1->handle = mock_target_handle; _1->name = mock_target_name.c_str())
      .RETURN(ASTL_STATUS_SUCCESS);
  std::vector<std::unique_ptr<astl::ITarget>> mock_targets;
  mock_targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(mock_targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  // First insertion triggers growth branch
  std::vector<astl::RawSampledData> batch1;
  batch1.emplace_back(astl::kFirstAssignableOperationId, astl::AstlValue{uint64_t{42}});
  REQUIRE(orchestrator.SinkRawSamples(target, batch1) == ASTL_STATUS_SUCCESS);

  // Second insertion fits existing capacity (skip reserve)
  std::vector<astl::RawSampledData> batch2;
  batch2.emplace_back(static_cast<astl::OperationId>(1), astl::AstlValue{uint64_t{43}});
  batch2.emplace_back(static_cast<astl::OperationId>(2), astl::AstlValue{uint64_t{44}});
  REQUIRE(orchestrator.SinkRawSamples(target, batch2) == ASTL_STATUS_SUCCESS);

  // Third insertion exceeds capacity -> growth reserve again
  std::vector<astl::RawSampledData> batch3;
  for (int i = 3; i < 9; ++i) {
    auto sample_value = static_cast<uint64_t>(100 + static_cast<uint64_t>(i));
    batch3.emplace_back(static_cast<astl::OperationId>(i), astl::AstlValue{sample_value});
  }
  REQUIRE(orchestrator.SinkRawSamples(target, batch3) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Orchestrator-SinkRawSamples uses configured batch size and the stable target key", "[Orchestrator][cache]") {
  EnvVarGuard                 batch_size_guard{astl::EnvVar::ASTL_SAMPLE_BATCH_SIZE, "4"};
  const std::filesystem::path cache_dir = std::filesystem::temp_directory_path() / "astl_sink_raw_samples_stable_key";
  TempFileGuard               cache_guard(cache_dir);

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  auto output_manager = std::make_unique<MockOutputManager>();
  auto orchestrator   = astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                           std::move(metric_manager), std::move(output_manager), cache_dir);

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::make_unique<astl::Target>(
      "scmi-display-target", "", astl::CollectorType::SCMI, nullptr,
      astl::TargetMetadata{.uuid = astl::compat::nullopt, .collector_target_path = "tlm-0"}));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  std::vector<astl::RawSampledData> batch_at_threshold;
  batch_at_threshold.reserve(4);
  for (int i = 0; i < 4; ++i) {
    batch_at_threshold.emplace_back(static_cast<astl::OperationId>(i), astl::AstlValue{static_cast<uint64_t>(i)});
  }

  const std::filesystem::path stable_batch_file =
      cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension);
  std::filesystem::create_directories(stable_batch_file);
  REQUIRE(orchestrator.SinkRawSamples(target, batch_at_threshold) == ASTL_STATUS_INTERNAL_ERROR);
  REQUIRE(std::filesystem::remove(stable_batch_file));

  std::vector<astl::RawSampledData> rollover_sample{
      astl::RawSampledData{static_cast<astl::OperationId>(4), astl::AstlValue{uint64_t{4}}}
  };
  REQUIRE(orchestrator.SinkRawSamples(target, rollover_sample) == ASTL_STATUS_SUCCESS);

  const std::filesystem::path display_name_file = cache_dir / "scmi-display-target.astl";
  REQUIRE(std::filesystem::exists(stable_batch_file));
  REQUIRE_FALSE(std::filesystem::exists(display_name_file));
}

TEST_CASE("Orchestrator-ReadImmediate can process samples without caching raw samples", "[Orchestrator][cache]") {
  const std::filesystem::path cache_dir = std::filesystem::temp_directory_path() / "astl_read_immediate_no_cache";
  TempFileGuard               cache_guard(cache_dir);

  auto  topology_manager  = std::make_unique<MockTopologyManager>();
  auto  collector_manager = std::make_unique<MockCollectorManager>();
  auto* collector_ptr     = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto                               metric_manager        = std::make_unique<MockMetricManager>();
  auto*                              metric_ptr            = metric_manager.get();
  static int                         dummy_counter_storage = 0;
  astl_counter_handle_t              counter_handle        = &dummy_counter_storage;
  std::vector<astl_counter_handle_t> available_counters{counter_handle};
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableCounters(_))
      .RETURN(astl::compat::expected<std::span<const astl_counter_handle_t>, astl_status_code>{available_counters});
  ALLOW_CALL(*metric_manager, GetCounterRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  auto  output_manager       = std::make_unique<MockOutputManager>();
  auto* lifecycle_collectors = collector_manager.get();
  auto* lifecycle_metrics    = metric_manager.get();
  auto  orchestrator         = astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                                  std::move(metric_manager), std::move(output_manager), cache_dir);
  auto* orchestrator_ptr     = &orchestrator;

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::make_unique<astl::Target>(
      "no-cache-target", "", astl::CollectorType::SCMI, nullptr,
      astl::TargetMetadata{.uuid = astl::compat::nullopt, .collector_target_path = "tlm-0"}));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size            = sizeof(params);
  params.flags           = ASTL_NO_CACHING;
  params.collection_mode = ASTL_COLLECTION_MODE_IMMEDIATE;
  std::array<astl_counter_handle_t, 1> counters{counter_handle};
  REQUIRE(orchestrator.ConfigureCounterCollection(target, &params, counters) == ASTL_STATUS_SUCCESS);
  StartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics, target);

  auto processed_sample_count = std::make_shared<std::size_t>(0);
  REQUIRE_CALL(*metric_ptr, ProcessRawSamples(_))
      .SIDE_EFFECT(*processed_sample_count = _1.at(target).size())
      .RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*collector_ptr, ReadImmediateOnTarget(target))
      .SIDE_EFFECT({
        std::vector<astl::RawSampledData> samples{
            astl::RawSampledData{astl::kFirstAssignableOperationId, astl::AstlValue{uint64_t{7}}}
        };
        REQUIRE(orchestrator_ptr->SinkRawSamples(target, samples) == ASTL_STATUS_SUCCESS);
      })
      .RETURN(ASTL_STATUS_SUCCESS);

  REQUIRE(orchestrator.ReadImmediate(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(*processed_sample_count == 1U);
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE_FALSE(std::filesystem::exists(cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension)));
}

TEST_CASE("Orchestrator-ReadImmediate keeps default cached samples unavailable until stop", "[Orchestrator][cache]") {
  const std::filesystem::path cache_dir = std::filesystem::temp_directory_path() / "astl_read_immediate_cached";
  TempFileGuard               cache_guard(cache_dir);

  auto  topology_manager  = std::make_unique<MockTopologyManager>();
  auto  collector_manager = std::make_unique<MockCollectorManager>();
  auto* collector_ptr     = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto                               metric_manager        = std::make_unique<MockMetricManager>();
  static int                         dummy_counter_storage = 0;
  astl_counter_handle_t              counter_handle        = &dummy_counter_storage;
  std::vector<astl_counter_handle_t> available_counters{counter_handle};
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableCounters(_))
      .RETURN(astl::compat::expected<std::span<const astl_counter_handle_t>, astl_status_code>{available_counters});
  ALLOW_CALL(*metric_manager, GetCounterRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  auto  output_manager       = std::make_unique<MockOutputManager>();
  auto* lifecycle_collectors = collector_manager.get();
  auto* lifecycle_metrics    = metric_manager.get();
  auto  orchestrator         = astl::Orchestrator(std::move(topology_manager), std::move(collector_manager),
                                                  std::move(metric_manager), std::move(output_manager), cache_dir);
  auto* orchestrator_ptr     = &orchestrator;

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::make_unique<astl::Target>(
      "cached-target", "", astl::CollectorType::SCMI, nullptr,
      astl::TargetMetadata{.uuid = astl::compat::nullopt, .collector_target_path = "tlm-0"}));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size            = sizeof(params);
  params.flags           = 0;
  params.collection_mode = ASTL_COLLECTION_MODE_IMMEDIATE;
  std::array<astl_counter_handle_t, 1> counters{counter_handle};
  REQUIRE(orchestrator.ConfigureCounterCollection(target, &params, counters) == ASTL_STATUS_SUCCESS);
  StartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics, target);

  REQUIRE_CALL(*collector_ptr, ReadImmediateOnTarget(target))
      .SIDE_EFFECT({
        std::vector<astl::RawSampledData> samples{
            astl::RawSampledData{astl::kFirstAssignableOperationId, astl::AstlValue{uint64_t{11}}}
        };
        REQUIRE(orchestrator_ptr->SinkRawSamples(target, samples) == ASTL_STATUS_SUCCESS);
      })
      .RETURN(ASTL_STATUS_SUCCESS);

  REQUIRE(orchestrator.ReadImmediate(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(std::filesystem::exists(cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension)));
}

// Refactored: individual test cases for each emission scenario reduce cognitive complexity
TEST_CASE("Orchestrator-StopCollection INTERVAL_CSV only emission", "[Orchestrator][outputs]") {
  using trompeloeil::_;
  auto          path = std::filesystem::temp_directory_path() / "orch_intervalcsv_only.csv";
  TempFileGuard interval_csv_guard(path);
  EnvVarGuard   perfetto_guard{astl::EnvVar::ASTL_OUTPUT_PERFETTO, ""};
  EnvVarGuard   interval_guard{astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, path.string()};

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();
  REQUIRE_CALL(*output_manager, OutputProcessedSamples(_, astl::OutputType::INTERVAL_CSV, _, _))
      .RETURN(ASTL_STATUS_SUCCESS);

  auto                 topology_manager   = std::make_unique<MockTopologyManager>();
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  static const std::string name = "mock_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(topology_manager->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  auto*              lifecycle_collectors = collector_manager.get();
  auto*              lifecycle_metrics    = metric_manager.get();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  ConfigureAndStartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics,
                                  orchestrator.GetTargets()[0].get());
  auto* target = orchestrator.GetTargets()[0].get();
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Orchestrator-StopCollection PERFETTO only emission", "[Orchestrator][outputs]") {
  using trompeloeil::_;
  auto          path = std::filesystem::temp_directory_path() / "orch_perfetto_only.json";
  TempFileGuard perfetto_file_guard(path);
  EnvVarGuard   interval_guard{astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, ""};
  EnvVarGuard   perfetto_guard{astl::EnvVar::ASTL_OUTPUT_PERFETTO, path.string()};

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);  // should be called after StopOnTarget

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();
  REQUIRE_CALL(*output_manager, OutputProcessedSamples(_, astl::OutputType::PERFETTO, _, _))
      .RETURN(ASTL_STATUS_SUCCESS);

  auto                 topology_manager   = std::make_unique<MockTopologyManager>();
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  static const std::string name = "mock_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(topology_manager->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  auto*              lifecycle_collectors = collector_manager.get();
  auto*              lifecycle_metrics    = metric_manager.get();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  ConfigureAndStartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics,
                                  orchestrator.GetTargets()[0].get());
  auto* target = orchestrator.GetTargets()[0].get();
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Orchestrator-StopCollection dual PERFETTO+INTERVAL_CSV ordered emission", "[Orchestrator][outputs]") {
  using trompeloeil::_;
  auto          perf_path = std::filesystem::temp_directory_path() / "orch_both_perfetto.json";
  auto          csv_path  = std::filesystem::temp_directory_path() / "orch_both_intervalcsv.csv";
  TempFileGuard perfetto_file_guard(perf_path);
  TempFileGuard interval_csv_file_guard(csv_path);
  EnvVarGuard   perfetto_guard{astl::EnvVar::ASTL_OUTPUT_PERFETTO, perf_path.string()};
  EnvVarGuard   interval_guard{astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, csv_path.string()};

  trompeloeil::sequence seq;  // enforce ordering

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();
  REQUIRE_CALL(*output_manager, OutputProcessedSamples(_, astl::OutputType::PERFETTO, _, _))
      .IN_SEQUENCE(seq)
      .RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*output_manager, OutputProcessedSamples(_, astl::OutputType::INTERVAL_CSV, _, _))
      .IN_SEQUENCE(seq)
      .RETURN(ASTL_STATUS_SUCCESS);

  auto                 topology_manager   = std::make_unique<MockTopologyManager>();
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  static const std::string name = "mock_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(topology_manager->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  auto*              lifecycle_collectors = collector_manager.get();
  auto*              lifecycle_metrics    = metric_manager.get();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  ConfigureAndStartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics,
                                  orchestrator.GetTargets()[0].get());
  auto* target = orchestrator.GetTargets()[0].get();
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Orchestrator-StopCollection INTERVAL_CSV idempotent emission", "[Orchestrator][outputs]") {
  using trompeloeil::_;
  auto          csv_path = std::filesystem::temp_directory_path() / "orch_intervalcsv_idempotent.csv";
  TempFileGuard interval_csv_file_guard(csv_path);
  EnvVarGuard   perfetto_guard{astl::EnvVar::ASTL_OUTPUT_PERFETTO, ""};
  EnvVarGuard   interval_guard{astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, csv_path.string()};

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();
  REQUIRE_CALL(*output_manager, OutputProcessedSamples(_, astl::OutputType::INTERVAL_CSV, _, _))
      .RETURN(ASTL_STATUS_SUCCESS);  // single emission

  auto                 topology_manager   = std::make_unique<MockTopologyManager>();
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  static const std::string name = "mock_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(topology_manager->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  auto*              lifecycle_collectors = collector_manager.get();
  auto*              lifecycle_metrics    = metric_manager.get();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  ConfigureAndStartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics,
                                  orchestrator.GetTargets()[0].get());
  auto* target = orchestrator.GetTargets()[0].get();
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_STOPPED);
}

TEST_CASE("Orchestrator-StopCollection PERFETTO emission is synchronized across concurrent stops",
          "[Orchestrator][outputs][threading]") {
  auto          path = std::filesystem::temp_directory_path() / "orch_perfetto_concurrent.json";
  TempFileGuard perfetto_file_guard(path);
  EnvVarGuard   interval_guard{astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, ""};
  EnvVarGuard   perfetto_guard{astl::EnvVar::ASTL_OUTPUT_PERFETTO, path.string()};

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  std::atomic<int>        stop_arrivals{0};
  std::mutex              stop_mutex;
  std::condition_variable stop_cv;
  const auto              synchronize_stop_threads = [&stop_arrivals, &stop_mutex, &stop_cv] {
    const auto       arrivals = stop_arrivals.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::unique_lock stop_lock(stop_mutex);
    if (arrivals == 2) {
      stop_cv.notify_all();
    } else {
      stop_cv.wait_for(stop_lock, std::chrono::seconds(1),
                                    [&stop_arrivals] { return stop_arrivals.load(std::memory_order_acquire) >= 2; });
    }
  };
  REQUIRE_CALL(*collector_manager, StopOnTarget(_))
      .TIMES(2)
      .LR_SIDE_EFFECT(synchronize_stop_threads())
      .RETURN(ASTL_STATUS_SUCCESS);

  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  std::atomic<int> perfetto_output_calls{0};
  auto             output_manager           = std::make_unique<MockOutputManager>();
  const auto       record_perfetto_emission = [&perfetto_output_calls] {
    perfetto_output_calls.fetch_add(1, std::memory_order_acq_rel);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  };
  REQUIRE_CALL(*output_manager, OutputProcessedSamples(_, astl::OutputType::PERFETTO, _, _))
      .TIMES(1)
      .LR_SIDE_EFFECT(record_perfetto_emission())
      .RETURN(ASTL_STATUS_SUCCESS);

  auto                 topology_manager   = std::make_unique<MockTopologyManager>();
  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  static const std::string name = "mock_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(name);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(topology_manager->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  auto*              lifecycle_collectors = collector_manager.get();
  auto*              lifecycle_metrics    = metric_manager.get();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  ConfigureAndStartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics,
                                  orchestrator.GetTargets()[0].get());
  auto* target = orchestrator.GetTargets()[0].get();

  std::array<astl_status_code, 2> stop_statuses{};
  std::thread                     stop_thread_1([&] { stop_statuses[0] = orchestrator.StopCollection(target); });
  std::thread                     stop_thread_2([&] { stop_statuses[1] = orchestrator.StopCollection(target); });
  stop_thread_1.join();
  stop_thread_2.join();

  REQUIRE(stop_statuses[0] == ASTL_STATUS_SUCCESS);
  REQUIRE(stop_statuses[1] == ASTL_STATUS_SUCCESS);
  REQUIRE(perfetto_output_calls.load(std::memory_order_acquire) == 1);
}

TEST_CASE("Orchestrator-FullLifecyclePositive", "[Orchestrator][lifecycle]") {
  // Clear output env vars so that emission tests that ran before us don't pollute this test.
  (void)astl::SetEnvVar(astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, "");
  (void)astl::SetEnvVar(astl::EnvVar::ASTL_OUTPUT_PERFETTO, "");

  using State            = astl::Orchestrator::TargetCollectionState;
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, StartOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, PauseOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ResumeOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "lifecycle_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  auto state0 = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state0);
  REQUIRE(state0.value() == State::UNCONFIGURED);

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  auto state1 = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state1);
  REQUIRE(state1.value() == State::CONFIGURED);

  // Unsupported metric path (bogus pointer) should not alter state
  static int                          unsupported_metric_storage = 0;
  std::array<astl_metric_handle_t, 1> bad_metrics{&unsupported_metric_storage};
  (void)orchestrator.ConfigureMetricCollection(target, &params, bad_metrics);
  auto state1b = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state1b);
  REQUIRE(state1b.value() == State::CONFIGURED);

  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_SUCCESS);
  auto state2 = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state2);
  REQUIRE(state2.value() == State::STARTED);
  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_RUNNING);

  REQUIRE(orchestrator.PauseCollection(target) == ASTL_STATUS_SUCCESS);
  auto state3 = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state3);
  REQUIRE(state3.value() == State::PAUSED);
  REQUIRE(orchestrator.PauseCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_PAUSED);
  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_INVALID_STATE_TRANSITION);

  REQUIRE(orchestrator.ResumeCollection(target) == ASTL_STATUS_SUCCESS);
  auto state4 = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state4);
  REQUIRE(state4.value() == State::STARTED);
  REQUIRE(orchestrator.ResumeCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_RUNNING);

  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
  auto state5 = orchestrator.GetTargetCollectionState(target);
  REQUIRE(state5);
  REQUIRE(state5.value() == State::STOPPED);
  // Repeated stop is recoverable but no longer reports success.
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_STOPPED);
  REQUIRE(orchestrator.PauseCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_STOPPED);
  REQUIRE(orchestrator.ResumeCollection(target) == ASTL_STATUS_COLLECTION_ALREADY_STOPPED);
  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_INVALID_STATE_TRANSITION);
}

TEST_CASE("Orchestrator-ConfigureCounterCollection transitions target to configured lifecycle",
          "[Orchestrator][lifecycle]") {
  using State = astl::Orchestrator::TargetCollectionState;
  // Suppress output-emission paths so StopCollection does not invoke un-mocked OutputManager methods.
  EnvVarGuard perfetto_guard(astl::EnvVar::ASTL_OUTPUT_PERFETTO, "");
  EnvVarGuard interval_guard(astl::EnvVar::ASTL_OUTPUT_INTERVAL_CSV, "");
  EnvVarGuard summary_guard(astl::EnvVar::ASTL_OUTPUT_SUMMARY_CSV, "");
  auto        topology_manager      = std::make_unique<MockTopologyManager>();
  auto        collector_manager     = std::make_unique<MockCollectorManager>();
  auto*       collector_manager_ptr = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StartOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto                               metric_manager        = std::make_unique<MockMetricManager>();
  static int                         dummy_counter_storage = 0;
  astl_counter_handle_t              counter_handle        = &dummy_counter_storage;
  std::vector<astl_counter_handle_t> available_counters{counter_handle};

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, GetAvailableCounters(_))
      .RETURN(astl::compat::expected<std::span<const astl_counter_handle_t>, astl_status_code>{available_counters});
  ALLOW_CALL(*metric_manager, GetCounterRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "counter_lifecycle_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_counter_handle_t, 1> counters{counter_handle};
  REQUIRE(orchestrator.ConfigureCounterCollection(target, &params, counters) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);

  REQUIRE_CALL(*collector_manager_ptr, ReadImmediateOnTarget(target)).RETURN(ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.ReadImmediate(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);

  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::STARTED);

  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::STOPPED);
}
TEST_CASE("Orchestrator-ConfigureMetricCollection resets global cached artifacts at a clean boundary",
          "[Orchestrator][lifecycle]") {
  namespace fs = std::filesystem;

  const fs::path cache_dir = fs::temp_directory_path() / "astl_orchestrator_target_reset_test";
  TempFileGuard  cache_guard(cache_dir);

  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};
  auto                              mock_metric     = std::make_unique<MockMetric>();
  auto*                             mock_metric_ptr = mock_metric.get();
  static const std::string          metric_name     = "cached_metric";

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_metric, Name()).RETURN(metric_name);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), cache_dir);

  static const std::string target_name       = "scmi-display-target";
  static const std::string other_target_name = "scmi-core-target";
  auto*                    target_raw =
      new astl::Target(target_name, "", astl::CollectorType::SCMI, nullptr,
                       astl::TargetMetadata{.uuid = astl::compat::nullopt, .collector_target_path = "tlm-0"});
  auto* other_target_raw =
      new astl::Target(other_target_name, "", astl::CollectorType::SCMI, nullptr,
                       astl::TargetMetadata{.uuid = astl::compat::nullopt, .collector_target_path = "tlm-1"});
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.emplace_back(target_raw);
  targets.emplace_back(other_target_raw);
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target       = orchestrator.GetTargets()[0].get();
  auto* other_target = orchestrator.GetTargets()[1].get();

  const astl::ProcessedSampledData existing_sample{astl::AstlValue{uint64_t{7}}, astl::ProcessedSampleTimestamp{}};
  REQUIRE(orchestrator.SinkProcessedSamples(target, mock_metric_ptr, {&existing_sample, 1}) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.SinkProcessedSamples(other_target, mock_metric_ptr, {&existing_sample, 1}) ==
          ASTL_STATUS_SUCCESS);

  fs::create_directories(cache_dir);
  const fs::path cached_sample_file = cache_dir / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension);
  const fs::path other_cached_sample_file =
      cache_dir / (astl::GetStableTargetKey(*other_target) + astl::kAstlFileExtension);
  std::ofstream cached_file(cached_sample_file, std::ios::binary);
  REQUIRE(cached_file.good());
  cached_file << "stale";
  cached_file.close();
  std::ofstream other_cached_file(other_cached_sample_file, std::ios::binary);
  REQUIRE(other_cached_file.good());
  other_cached_file << "stale";
  other_cached_file.close();
  REQUIRE(fs::exists(cached_sample_file));
  REQUIRE(fs::exists(other_cached_sample_file));

  auto before_reset = orchestrator.GetProcessedSamplesSnapshot();
  REQUIRE(before_reset.contains(target));
  REQUIRE(before_reset.at(target).contains(mock_metric_ptr));
  REQUIRE(before_reset.contains(other_target));
  REQUIRE(before_reset.at(other_target).contains(mock_metric_ptr));

  astl_collection_params_t params{};
  params.size            = sizeof(params);
  params.collection_mode = ASTL_COLLECTION_MODE_SNAPSHOT;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};

  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE_FALSE(fs::exists(cached_sample_file));
  REQUIRE_FALSE(fs::exists(other_cached_sample_file));

  auto after_reset = orchestrator.GetProcessedSamplesSnapshot();
  REQUIRE_FALSE(after_reset.contains(target));
  REQUIRE_FALSE(after_reset.contains(other_target));
}

TEST_CASE("Orchestrator-StartCollectionPaused transitions directly to paused", "[Orchestrator][lifecycle]") {
  using State            = astl::Orchestrator::TargetCollectionState;
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, StartOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, PauseOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ResumeOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "paused_start_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);

  REQUIRE(orchestrator.StartCollectionPaused(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::PAUSED);
  REQUIRE(orchestrator.ResumeCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::STARTED);
}

TEST_CASE("Orchestrator-StartCollectionPaused rolls back when pause is unsupported", "[Orchestrator][lifecycle]") {
  using State            = astl::Orchestrator::TargetCollectionState;
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, StartOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, PauseOnTarget(_)).RETURN(astl::kInternalNotImplemented);
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "paused_start_unsupported_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);

  REQUIRE(orchestrator.StartCollectionPaused(target) == ASTL_STATUS_PAUSE_UNSUPPORTED);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);
}

TEST_CASE("Orchestrator-StartFailureDoesNotStickStartedState", "[Orchestrator][lifecycle]") {
  using State            = astl::Orchestrator::TargetCollectionState;
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, StartOnTarget(_)).RETURN(ASTL_STATUS_INTERNAL_ERROR);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "start_failure_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);

  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_INTERNAL_ERROR);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);

  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_INTERNAL_ERROR);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);
}

TEST_CASE("Orchestrator-StartSetsStartingStateDuringCollectorStart", "[Orchestrator][lifecycle]") {
  using State            = astl::Orchestrator::TargetCollectionState;
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();

  auto starting_state_observer_orchestrator       = std::make_shared<astl::Orchestrator*>(nullptr);
  auto observed_starting_state_in_start_on_target = std::make_shared<bool>(false);
  ALLOW_CALL(*collector_manager, StartOnTarget(_))
      .SIDE_EFFECT({
        auto state_or_error = (*starting_state_observer_orchestrator)->GetTargetCollectionState(_1);
        *observed_starting_state_in_start_on_target =
            state_or_error.has_value() && state_or_error.value() == State::STARTING;
      })
      .RETURN(ASTL_STATUS_INTERNAL_ERROR);

  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  *starting_state_observer_orchestrator = &orchestrator;

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "start_in_progress_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);

  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_INTERNAL_ERROR);
  REQUIRE(*observed_starting_state_in_start_on_target);
  *starting_state_observer_orchestrator = nullptr;
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);
}

TEST_CASE("Orchestrator-StopDuringStartingReturnsInvalidStateTransition", "[Orchestrator][lifecycle]") {
  // Verify that a StopCollection call that arrives while StartOnTarget() is in flight (state==STARTING)
  // is rejected with INVALID_STATE_TRANSITION, and that the final state after the start completes
  // is correctly STARTED (i.e., the guard in StartCollection does not observe the transient stop).
  using State            = astl::Orchestrator::TargetCollectionState;
  auto topology_manager  = std::make_unique<MockTopologyManager>();
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, GetNativeClockSnapshot(_))
      .RETURN(astl::compat::expected<astl::ClockCorrelationMap, astl_status_code>{astl::ClockCorrelationMap{}});
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, SetClockCorrelations(_));
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  ALLOW_CALL(*metric_manager, GetLifecycleEventMetricOnTarget(_)).RETURN(nullptr);
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RegisterMetric(_, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto output_manager = std::make_unique<MockOutputManager>();

  auto stop_during_start_result             = std::make_shared<astl_status_code>(ASTL_STATUS_SUCCESS);
  auto starting_state_observer_orchestrator = std::make_shared<astl::Orchestrator*>(nullptr);
  // During StartOnTarget, simulate a concurrent StopCollection arriving while state is STARTING.
  ALLOW_CALL(*collector_manager, StartOnTarget(_))
      .SIDE_EFFECT({ *stop_during_start_result = (*starting_state_observer_orchestrator)->StopCollection(_1); })
      .RETURN(ASTL_STATUS_SUCCESS);

  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");
  *starting_state_observer_orchestrator = &orchestrator;

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "stop_during_starting_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};
  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);

  // StartCollection succeeds; the simulated concurrent stop is rejected.
  REQUIRE(orchestrator.StartCollection(target) == ASTL_STATUS_SUCCESS);
  *starting_state_observer_orchestrator = nullptr;

  // The concurrent StopCollection must have been rejected while state was STARTING.
  REQUIRE(*stop_during_start_result == ASTL_STATUS_INVALID_STATE_TRANSITION);
  // StartCollection correctly set the final state to STARTED.
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::STARTED);
}

TEST_CASE("Orchestrator::ConfigureMetricCollection preserves state on operation-build and collector failures",
          "[Orchestrator][lifecycle]") {
  using State                 = astl::Orchestrator::TargetCollectionState;
  auto  topology_manager      = std::make_unique<MockTopologyManager>();
  auto  collector_manager     = std::make_unique<MockCollectorManager>();
  auto* collector_manager_raw = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  auto*                             metric_manager_raw   = metric_manager.get();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "configure_metric_failure_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};

  SECTION("GetRequiredOperations failure maps to INTERNAL_ERROR") {
    REQUIRE_CALL(*metric_manager_raw, GetRequiredOperations(_, _))
        .RETURN(astl::compat::unexpected(ASTL_STATUS_BAD_ARGUMENT));

    REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_INTERNAL_ERROR);
    REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::UNCONFIGURED);
  }

  SECTION("collector configuration failure is propagated") {
    REQUIRE_CALL(*metric_manager_raw, GetRequiredOperations(_, _))
        .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
            astl::CollectionOperations{
                                       {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
    });
    REQUIRE_CALL(*collector_manager_raw, ConfigureCollectionOnTarget(_, _, _))
        .RETURN(ASTL_STATUS_COLLECTION_ALREADY_RUNNING);

    REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_COLLECTION_ALREADY_RUNNING);
    REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::UNCONFIGURED);
  }
}

TEST_CASE("Orchestrator::ConfigureCounterCollection propagates collector errors", "[Orchestrator][lifecycle]") {
  auto  topology_manager      = std::make_unique<MockTopologyManager>();
  auto  collector_manager     = std::make_unique<MockCollectorManager>();
  auto* collector_manager_raw = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  auto                               metric_manager        = std::make_unique<MockMetricManager>();
  static int                         dummy_counter_storage = 0;
  astl_counter_handle_t              counter_handle        = &dummy_counter_storage;
  std::vector<astl_counter_handle_t> available_counters{counter_handle};
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, GetAvailableCounters(_))
      .RETURN(astl::compat::expected<std::span<const astl_counter_handle_t>, astl_status_code>{available_counters});
  ALLOW_CALL(*metric_manager, GetCounterRequiredOperations(_, _))
      .RETURN(astl::compat::expected<astl::CollectionOperations, astl_status_code>{
          astl::CollectionOperations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}}
  });
  REQUIRE_CALL(*collector_manager_raw, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_BAD_ARGUMENT);

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "configure_counter_failure_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_counter_handle_t, 1> counters{counter_handle};

  REQUIRE(orchestrator.ConfigureCounterCollection(target, &params, counters) == ASTL_STATUS_BAD_ARGUMENT);
}

TEST_CASE("Orchestrator::ConfigureMetricCollection resets OperationIds only at a global clean boundary",
          "[Orchestrator][lifecycle]") {
  using State = astl::Orchestrator::TargetCollectionState;
  astl::Operation::ResetOperationIdAllocator();

  struct TrackingCollectorManager : MockCollectorManager {
    auto ClearConfiguredCollections() -> astl_status_code override {
      ++clear_configured_collection_calls;
      return clear_configured_collection_status;
    }

    int              clear_configured_collection_calls{0};
    astl_status_code clear_configured_collection_status{ASTL_STATUS_SUCCESS};
  };

  auto  topology_manager      = std::make_unique<MockTopologyManager>();
  auto  collector_manager     = std::make_unique<TrackingCollectorManager>();
  auto* collector_manager_ptr = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, StopOnTarget(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, IsAnyTargetBeingCollected()).RETURN(false);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};
  std::vector<astl::OperationId>    configured_operation_ids;
  auto                              make_operations = [&configured_operation_ids]() {
    astl::CollectionOperations operations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}};
    operations.operationsOnSample.push_back(std::make_unique<astl::Operation>());
    configured_operation_ids.push_back(operations.operationsOnSample.back()->GetId());
    return astl::compat::expected<astl::CollectionOperations, astl_status_code>{std::move(operations)};
  };

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _)).LR_RETURN(make_operations());

  auto               output_manager       = std::make_unique<MockOutputManager>();
  auto*              lifecycle_collectors = collector_manager.get();
  auto*              lifecycle_metrics    = metric_manager.get();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto                 mock_target        = std::make_unique<MockTarget>();
  astl_target_handle_t mock_target_handle = mock_target.get();
  ALLOW_CALL(*mock_target, GetProperties(_)).SIDE_EFFECT(_1->handle = mock_target_handle).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*mock_target, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target_name = "operation_id_reset_target";
  ALLOW_CALL(*mock_target, Name()).RETURN(target_name);
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(mock_target));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target = orchestrator.GetTargets()[0].get();

  astl_collection_params_t params{};
  params.size  = sizeof(params);
  params.flags = ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY;
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};

  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::CONFIGURED);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 1);
  REQUIRE(configured_operation_ids == std::vector<astl::OperationId>{astl::kFirstAssignableOperationId});

  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 2);
  REQUIRE(configured_operation_ids ==
          std::vector<astl::OperationId>{astl::kFirstAssignableOperationId, astl::kFirstAssignableOperationId});

  StartTestCollection(orchestrator, *lifecycle_collectors, *lifecycle_metrics, target);
  REQUIRE(orchestrator.StopCollection(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.GetTargetCollectionState(target).value() == State::STOPPED);

  REQUIRE(orchestrator.ConfigureMetricCollection(target, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 3);
  REQUIRE(configured_operation_ids == std::vector<astl::OperationId>{astl::kFirstAssignableOperationId,
                                                                     astl::kFirstAssignableOperationId,
                                                                     astl::kFirstAssignableOperationId});
}

TEST_CASE("Orchestrator::ConfigureMetricCollection does not reset again while configuring another target",
          "[Orchestrator][lifecycle]") {
  astl::Operation::ResetOperationIdAllocator();

  struct TrackingCollectorManager : MockCollectorManager {
    auto ClearConfiguredCollections() -> astl_status_code override {
      ++clear_configured_collection_calls;
      return ASTL_STATUS_SUCCESS;
    }

    int clear_configured_collection_calls{0};
  };

  auto  topology_manager      = std::make_unique<MockTopologyManager>();
  auto  collector_manager     = std::make_unique<TrackingCollectorManager>();
  auto* collector_manager_ptr = collector_manager.get();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, ConfigureCollectionOnTarget(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);

  auto                              metric_manager       = std::make_unique<MockMetricManager>();
  static int                        dummy_metric_storage = 0;
  astl_metric_handle_t              metric_handle        = &dummy_metric_storage;
  std::vector<astl_metric_handle_t> available_metrics{metric_handle};
  std::vector<astl::OperationId>    configured_operation_ids;
  auto                              make_operations = [&configured_operation_ids]() {
    astl::CollectionOperations operations{
                                     {}, {}, {}, {}, astl::SamplingInterval{0}, astl::CollectorCapability{astl::CollectorType::UNKNOWN}};
    operations.operationsOnSample.push_back(std::make_unique<astl::Operation>());
    configured_operation_ids.push_back(operations.operationsOnSample.back()->GetId());
    return astl::compat::expected<astl::CollectionOperations, astl_status_code>{std::move(operations)};
  };

  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, GetAvailableMetrics(_))
      .RETURN(astl::compat::expected<std::span<const astl_metric_handle_t>, astl_status_code>{available_metrics});
  ALLOW_CALL(*metric_manager, GetRequiredOperations(_, _)).LR_RETURN(make_operations());

  auto               output_manager = std::make_unique<MockOutputManager>();
  astl::Orchestrator orchestrator(std::move(topology_manager), std::move(collector_manager), std::move(metric_manager),
                                  std::move(output_manager), "");

  auto  target0     = std::make_unique<MockTarget>();
  auto  target1     = std::make_unique<MockTarget>();
  auto* target0_raw = target0.get();
  auto* target1_raw = target1.get();
  ALLOW_CALL(*target0, GetProperties(_)).SIDE_EFFECT(_1->handle = target0_raw).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*target1, GetProperties(_)).SIDE_EFFECT(_1->handle = target1_raw).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*target0, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  ALLOW_CALL(*target1, GetCollectorType()).RETURN(astl::CollectorType::UNKNOWN);
  static const std::string target0_name = "operation_id_reset_target_0";
  static const std::string target1_name = "operation_id_reset_target_1";
  ALLOW_CALL(*target0, Name()).RETURN(target0_name);
  ALLOW_CALL(*target1, Name()).RETURN(target1_name);

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::move(target0));
  targets.push_back(std::move(target1));
  REQUIRE(orchestrator.SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  auto* target0_ptr = orchestrator.GetTargets()[0].get();
  auto* target1_ptr = orchestrator.GetTargets()[1].get();

  astl_collection_params_t params{};
  params.size = sizeof(params);
  std::array<astl_metric_handle_t, 1> metrics{metric_handle};

  REQUIRE(orchestrator.ConfigureMetricCollection(target0_ptr, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 1);
  REQUIRE(configured_operation_ids == std::vector<astl::OperationId>{astl::kFirstAssignableOperationId});

  const auto reference = astl::GetActiveWallClockCorrelation();
  REQUIRE(reference);
  REQUIRE(orchestrator.ConfigureMetricCollection(target1_ptr, &params, metrics) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::GetActiveWallClockCorrelation() == reference);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 1);
  REQUIRE(configured_operation_ids ==
          std::vector<astl::OperationId>{astl::kFirstAssignableOperationId, astl::kFirstAssignableOperationId + 1});

  REQUIRE(orchestrator.ResetCollectionStateForCleanConfigure() == ASTL_STATUS_SUCCESS);
  const auto next_reference = astl::GetActiveWallClockCorrelation();
  REQUIRE(next_reference);
  REQUIRE(next_reference->raw_ns >= reference->raw_ns);
  REQUIRE(orchestrator.GetTargetCollectionState(target0_ptr).value() ==
          astl::Orchestrator::TargetCollectionState::UNCONFIGURED);
  REQUIRE(orchestrator.GetTargetCollectionState(target1_ptr).value() ==
          astl::Orchestrator::TargetCollectionState::UNCONFIGURED);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 2);

  REQUIRE(orchestrator.ConfigureMetricCollection(target0_ptr, &params, metrics,
                                                 astl::Orchestrator::CollectionConfigureResetPolicy::ALREADY_RESET) ==
          ASTL_STATUS_SUCCESS);
  REQUIRE(orchestrator.ConfigureMetricCollection(target1_ptr, &params, metrics,
                                                 astl::Orchestrator::CollectionConfigureResetPolicy::ALREADY_RESET) ==
          ASTL_STATUS_SUCCESS);
  REQUIRE(astl::GetActiveWallClockCorrelation() == next_reference);
  REQUIRE(collector_manager_ptr->clear_configured_collection_calls == 2);
  REQUIRE(configured_operation_ids ==
          std::vector<astl::OperationId>{astl::kFirstAssignableOperationId, astl::kFirstAssignableOperationId + 1,
                                         astl::kFirstAssignableOperationId, astl::kFirstAssignableOperationId + 1});
}

/******************************************************************************
 *  SaveToFile / SaveStateToCacheDir / LoadFromFile tests                     *
 ******************************************************************************/

auto MakeMinimalOrchestratorForSave(std::filesystem::path cache_dir)
    -> std::pair<std::unique_ptr<astl::Orchestrator>, std::vector<std::unique_ptr<trompeloeil::expectation>>> {
  auto                                                   topology_manager  = std::make_unique<MockTopologyManager>();
  auto                                                   collector_manager = std::make_unique<MockCollectorManager>();
  std::vector<std::unique_ptr<trompeloeil::expectation>> expectations;
  expectations.push_back(NAMED_ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS));
  expectations.push_back(NAMED_ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS));
  auto metric_manager = std::make_unique<MockMetricManager>();
  expectations.push_back(
      NAMED_ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS));
  expectations.push_back(NAMED_ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS));
  expectations.push_back(NAMED_ALLOW_CALL(*metric_manager, RemoveAllMetrics()));
  auto output_manager = std::make_unique<MockOutputManager>();
  return {std::make_unique<astl::Orchestrator>(std::move(topology_manager), std::move(collector_manager),
                                               std::move(metric_manager), std::move(output_manager), cache_dir),
          std::move(expectations)};
}

TEST_CASE("Orchestrator::SaveToFile round-trip", "[Orchestrator][cache]") {
  namespace fs = std::filesystem;

  const fs::path cache_dir = fs::temp_directory_path() / "astl_orch_save_to_file_test";
  const fs::path save_file = fs::temp_directory_path() / "astl_orch_save_to_file_test.astl";
  TempFileGuard  cache_guard(cache_dir);
  TempFileGuard  save_guard(save_file);

  // Build a concrete orchestrator with a real TopologyManager so serialization succeeds.
  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  auto metric_manager = std::make_unique<MockMetricManager>();
  ALLOW_CALL(*metric_manager, RegisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, UnregisterProcessedSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*metric_manager, RemoveAllMetrics());
  ALLOW_CALL(*metric_manager, InjectLifecycleEvent(_, _, _)).RETURN(ASTL_STATUS_SUCCESS);
  auto output_manager = std::make_unique<MockOutputManager>();

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::make_unique<astl::ScmiTarget>("tlm-0", "", "tlm-0"));
  auto topology_manager = std::make_unique<astl::TopologyManager>(std::move(targets));

  auto orchestrator =
      std::make_unique<astl::Orchestrator>(std::move(topology_manager), std::move(collector_manager),
                                           std::move(metric_manager), std::move(output_manager), cache_dir);
  TestOrchestratorInjector injector(std::move(orchestrator));

  // SaveToFile exercises SaveStateToCacheDir (L607+) then ZipDirectory (L604)
  // MockMetricManager makes Serialize fail with BAD_ARGUMENT on the metric manager path,
  // but topology serialization succeeds (concrete TopologyManager). The overall status
  // from SaveStateToCacheDir returns that failure.
  auto status = astl::Orchestrator::SaveToFile(save_file);
  // With a mock metric manager serialization will fail.
  REQUIRE(status == ASTL_STATUS_BAD_ARGUMENT);
}

TEST_CASE("Orchestrator::SaveStateToCacheDir serialises topology + metric manager", "[Orchestrator][cache]") {
  namespace fs = std::filesystem;

  const fs::path cache_dir = fs::temp_directory_path() / "astl_save_state_cache_test";
  TempFileGuard  cache_guard(cache_dir);

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  // Use a concrete MetricManager so serialization actually succeeds end-to-end.
  std::vector<astl::CollectorCapability> collector_caps;
  collector_caps.emplace_back(astl::CollectorType::SCMI);
  std::vector<astl::SystemCapability> system_caps;
  system_caps.emplace_back();
  astl::Capabilities caps{std::move(collector_caps), std::move(system_caps)};
  auto               concrete_metric_manager = std::make_unique<astl::MetricManager>(caps);

  auto output_manager = std::make_unique<MockOutputManager>();

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::make_unique<astl::ScmiTarget>("tlm-0", "", "tlm-0"));
  auto topology_manager = std::make_unique<astl::TopologyManager>(std::move(targets));

  auto orchestrator =
      std::make_unique<astl::Orchestrator>(std::move(topology_manager), std::move(collector_manager),
                                           std::move(concrete_metric_manager), std::move(output_manager), cache_dir);
  TestOrchestratorInjector injector(std::move(orchestrator));

  REQUIRE(astl::Orchestrator::SaveStateToCacheDir() == ASTL_STATUS_SUCCESS);

  // Verify topology and metric manager files were created in the cache dir.
  REQUIRE(fs::exists(cache_dir / astl::kTopologyManagerFileName));
  REQUIRE(fs::exists(cache_dir / astl::kMetricManagerFileName));
}

TEST_CASE("Orchestrator::LoadFromFile fails for non-existent file", "[Orchestrator][cache]") {
  namespace fs = std::filesystem;

  const fs::path bad_file  = "/tmp/astl_nonexistent_load_test_12345.astl";
  const fs::path cache_dir = fs::temp_directory_path() / "astl_load_fail_cache";
  TempFileGuard  cache_guard(cache_dir);

  // Ensure singleton is clear so we don't short-circuit with the "already initialized" path.
  astl::Orchestrator::ResetInstance();
  auto status = astl::Orchestrator::LoadFromFile(bad_file, cache_dir);
  REQUIRE(status != ASTL_STATUS_SUCCESS);

  // Restore a minimal orchestrator to leave the singleton in a valid state.
  auto [orchestrator, expectations] = MakeMinimalOrchestratorForSave("");
  TestOrchestratorInjector injector(std::move(orchestrator));
}

TEST_CASE("Orchestrator::SaveToFile creates a valid .astl archive", "[Orchestrator][cache]") {
  namespace fs = std::filesystem;

  const fs::path cache_dir = fs::temp_directory_path() / "astl_save_file_roundtrip_cache";
  const fs::path save_file = fs::temp_directory_path() / "astl_save_file_roundtrip.astl";
  const fs::path load_dir  = fs::temp_directory_path() / "astl_save_file_roundtrip_load";
  TempFileGuard  cache_guard(cache_dir);
  TempFileGuard  save_guard(save_file);
  TempFileGuard  load_guard(load_dir);

  auto collector_manager = std::make_unique<MockCollectorManager>();
  ALLOW_CALL(*collector_manager, RegisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);
  ALLOW_CALL(*collector_manager, UnregisterRawSampleSink(_)).RETURN(ASTL_STATUS_SUCCESS);

  std::vector<astl::CollectorCapability> collector_caps;
  collector_caps.emplace_back(astl::CollectorType::SCMI);
  std::vector<astl::SystemCapability> system_caps;
  system_caps.emplace_back();
  astl::Capabilities caps{std::move(collector_caps), std::move(system_caps)};
  auto               concrete_metric_manager = std::make_unique<astl::MetricManager>(caps);

  auto output_manager = std::make_unique<MockOutputManager>();

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(std::make_unique<astl::ScmiTarget>("tlm-0", "", "tlm-0"));
  auto topology_manager = std::make_unique<astl::TopologyManager>(std::move(targets));

  auto orchestrator =
      std::make_unique<astl::Orchestrator>(std::move(topology_manager), std::move(collector_manager),
                                           std::move(concrete_metric_manager), std::move(output_manager), cache_dir);
  TestOrchestratorInjector injector(std::move(orchestrator));

  REQUIRE(astl::Orchestrator::SaveToFile(save_file) == ASTL_STATUS_SUCCESS);

  // Verify the archive is a valid zip containing the expected files.
  REQUIRE(fs::exists(save_file));
  REQUIRE(astl::mz::UnzipDirectory(save_file, load_dir) == ASTL_STATUS_SUCCESS);
  REQUIRE(fs::exists(load_dir / astl::kTopologyManagerFileName));
  REQUIRE(fs::exists(load_dir / astl::kMetricManagerFileName));
}
