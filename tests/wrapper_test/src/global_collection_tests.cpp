// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <catch2/generators/catch_generators.hpp>
#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_set>

#include "astl_internal_status.hpp"
#include "global_collection_test_fixture.hpp"

namespace {
using astl::test::CollectionApi;
using astl::test::GlobalCollectionFixture;
using State = astl::Orchestrator::TargetCollectionState;

enum class FailureStage { BACKEND, CLOCK };
}  // namespace

TEST_CASE("Global collection configures distinct applicable subsets and preserves routes",
          "[global_collection][wrapper]") {
  const bool              counters = GENERATE(false, true);
  const bool              uncached = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  fixture.params.flags         = uncached ? static_cast<uint32_t>(ASTL_NO_CACHING) : 0U;
  const auto* const shared     = fixture.Add({fixture.targets[0], fixture.targets[1]});
  const auto* const first_only = fixture.Add({fixture.targets[0]});
  const std::array  handles{shared, first_only, shared, first_only};

  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_SUCCESS);
  REQUIRE(std::string(astlGetLastStatusString()).empty());
  REQUIRE(fixture.backend->reset_count == 1);
  REQUIRE(fixture.backend->configure_calls == std::vector{fixture.targets[0], fixture.targets[1]});
  REQUIRE(fixture.backend->configured.at(fixture.targets[0]).size() == 2);
  REQUIRE(fixture.backend->configured.at(fixture.targets[1]).size() == 1);
  const auto& first_ids = fixture.backend->configured.at(fixture.targets[0]);
  const auto  second_id = fixture.backend->configured.at(fixture.targets[1]).front();
  CHECK(std::find(first_ids.begin(), first_ids.end(), second_id) == first_ids.end());
  for (const auto* target : {fixture.targets[0], fixture.targets[1]}) {
    CHECK(fixture.orchestrator->GetTargetCollectionState(target).value() == State::CONFIGURED);
    CHECK(fixture.backend->parameters.at(target).sampling_interval == fixture.params.sampling_interval);
    CHECK(fixture.backend->parameters.at(target).flags == fixture.params.flags);
    CHECK(fixture.backend->parameters.at(target).collection_mode == fixture.params.collection_mode);
    REQUIRE(ReadImmediateOnTarget(target) == ASTL_STATUS_SUCCESS);
    fixture.ExpectSamples(target, shared, 1);
  }
  fixture.ExpectSamples(fixture.targets[0], first_only, 1);
  CHECK(fixture.orchestrator->GetTargetCollectionState(fixture.targets[2]).value() == State::UNCONFIGURED);
}

TEST_CASE("Global collection validates every handle before resetting an existing session",
          "[global_collection][wrapper]") {
  const bool              counters = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  fixture.params.flags    = 0;
  const auto* const valid = fixture.Add({fixture.targets[0]});
  const std::array  initial{valid};
  REQUIRE(fixture.Configure(initial) == ASTL_STATUS_SUCCESS);
  REQUIRE(ReadImmediateOnTarget(fixture.targets[0]) == ASTL_STATUS_SUCCESS);
  fixture.ExpectSamples(fixture.targets[0], valid, 1);
  const auto       original_ids    = fixture.backend->configured;
  const unsigned   original_resets = fixture.backend->reset_count;
  const void*      invalid{};
  int              unknown_token{};
  astl_status_code expected = counters ? ASTL_STATUS_BAD_ARGUMENT : ASTL_STATUS_INVALID_METRIC_HANDLE;
  SECTION("null handle") { expected = ASTL_STATUS_BAD_ARGUMENT; }
  SECTION("unknown handle") { invalid = &unknown_token; }
  SECTION("wrong handle kind") { invalid = fixture.AddOn(!counters, {fixture.targets[0]}); }
  SECTION("target handle used as a metric or counter") { invalid = fixture.targets[0]; }
  const std::array handles{valid, invalid};

  REQUIRE(fixture.Configure(handles) == expected);
  CHECK(fixture.backend->reset_count == original_resets);
  CHECK(fixture.backend->configured == original_ids);
  CHECK(fixture.backend->configure_calls.size() == 1);
  CHECK(fixture.orchestrator->GetTargetCollectionState(fixture.targets[0]).value() == State::CONFIGURED);
  fixture.ExpectSamples(fixture.targets[0], valid, 1);
  REQUIRE(ReadImmediateOnTarget(fixture.targets[0]) == ASTL_STATUS_SUCCESS);
  fixture.ExpectSamples(fixture.targets[0], valid, 2);
}

TEST_CASE("Global collection rejects stale handles without configuring targets", "[global_collection][wrapper]") {
  const bool  counters = GENERATE(false, true);
  const void* stale{};
  {
    GlobalCollectionFixture previous_session{counters};
    stale = previous_session.Add({previous_session.targets[0]});
  }
  // No new handles are allocated, so an old handle cannot alias a new registration.
  GlobalCollectionFixture fixture{counters};
  const std::array        handles{stale};
  REQUIRE(fixture.Configure(handles) == (counters ? ASTL_STATUS_BAD_ARGUMENT : ASTL_STATUS_INVALID_METRIC_HANDLE));
  CHECK(fixture.backend->reset_count == 0);
  CHECK(fixture.backend->configure_calls.empty());
}

TEST_CASE("Global collection handles empty topology and unsupported selections", "[global_collection][wrapper]") {
  const bool counters = GENERATE(false, true);
  SECTION("no discovered targets") {
    GlobalCollectionFixture fixture{counters, 0};
    const auto* const       handle = fixture.Add({&fixture.detached_target});
    const std::array        handles{handle};
    REQUIRE(fixture.Configure(handles) == ASTL_STATUS_NO_TARGET_FOUND);
    CHECK(fixture.backend->reset_count == 0);
  }
  SECTION("registered handle has no applicable discovered target") {
    GlobalCollectionFixture fixture{counters};
    const auto* const       unsupported = fixture.Add({&fixture.detached_target});
    const std::array        handles{unsupported};
    REQUIRE(fixture.Configure(handles) ==
            (counters ? ASTL_STATUS_COUNTER_NOT_SUPPORTED_ON_TARGET : ASTL_STATUS_METRIC_NOT_SUPPORTED_ON_TARGET));
    CHECK(fixture.backend->reset_count == 0);
    CHECK(fixture.backend->configure_calls.empty());
  }
  SECTION("known unsupported handles do not prevent applicable collection") {
    GlobalCollectionFixture fixture{counters};
    const auto* const       supported   = fixture.Add({fixture.targets[1]});
    const auto* const       unsupported = fixture.Add({&fixture.detached_target});
    const std::array        handles{unsupported, supported};
    REQUIRE(fixture.Configure(handles) == ASTL_STATUS_SUCCESS);
    REQUIRE(fixture.backend->configure_calls == std::vector{fixture.targets[1]});
  }
}

TEST_CASE("Global collection refuses to replace running or paused sessions",
          "[global_collection][global_collection_logging][wrapper]") {
  const bool              counters = GENERATE(false, true);
  const bool              paused   = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  const auto* const       existing    = fixture.Add({fixture.targets[2]});
  const auto* const       replacement = fixture.Add({fixture.targets[0], fixture.targets[1]});
  const std::array        initial{existing};
  REQUIRE(fixture.Configure(initial) == ASTL_STATUS_SUCCESS);
  REQUIRE(StartCollectionOnTarget(fixture.targets[2]) == ASTL_STATUS_SUCCESS);
  if (paused) {
    REQUIRE(PauseCollectionOnTarget(fixture.targets[2]) == ASTL_STATUS_SUCCESS);
  }
  CHECK(astlInitialize(nullptr) == ASTL_STATUS_COLLECTION_NOT_STOPPED);
  ASTL_INIT_STRUCT(astl_load_params_t, load, .flags = 0, .input_file_path = "unused.astl", .chunk_size_bytes = 0);
  CHECK(astlLoadCollection(&load) == ASTL_STATUS_COLLECTION_NOT_STOPPED);
  const auto       original_ids = fixture.backend->configured;
  const std::array handles{replacement};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_COLLECTION_ALREADY_RUNNING);
  CHECK(std::string(astlGetLastStatusString()) == "COLLECTION_ALREADY_RUNNING");
  CHECK(fixture.backend->reset_count == 1);
  CHECK(fixture.backend->configure_calls.size() == 1);
  CHECK(fixture.backend->configured == original_ids);
  CHECK(fixture.orchestrator->GetTargetCollectionState(fixture.targets[2]).value() ==
        (paused ? State::PAUSED : State::STARTED));
  REQUIRE(StopCollectionOnTarget(fixture.targets[2]) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Global collection replaces a stopped session once across all selected targets",
          "[global_collection][wrapper]") {
  const bool              counters = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  fixture.params.flags          = 0;
  const auto* const previous    = fixture.Add({fixture.targets[2]});
  const auto* const replacement = fixture.Add({fixture.targets[0], fixture.targets[1]});
  const std::array  initial{previous};
  REQUIRE(fixture.Configure(initial) == ASTL_STATUS_SUCCESS);
  REQUIRE(StartCollectionOnTarget(fixture.targets[2]) == ASTL_STATUS_SUCCESS);
  REQUIRE(ReadImmediateOnTarget(fixture.targets[2]) == ASTL_STATUS_SUCCESS);
  REQUIRE(StopCollectionOnTarget(fixture.targets[2]) == ASTL_STATUS_SUCCESS);
  fixture.ExpectSamples(fixture.targets[2], previous, 1);
  const std::array handles{replacement};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_SUCCESS);
  CHECK(fixture.backend->reset_count == 2);
  CHECK(fixture.orchestrator->GetTargetCollectionState(fixture.targets[2]).value() == State::UNCONFIGURED);
  CHECK_FALSE(fixture.backend->configured.contains(fixture.targets[2]));
  fixture.ExpectSamples(fixture.targets[2], previous, 0);
  for (const auto* target : {fixture.targets[0], fixture.targets[1]}) {
    REQUIRE(StartCollectionOnTarget(target) == ASTL_STATUS_SUCCESS);
    REQUIRE(ReadImmediateOnTarget(target) == ASTL_STATUS_SUCCESS);
    REQUIRE(StopCollectionOnTarget(target) == ASTL_STATUS_SUCCESS);
    fixture.ExpectSamples(target, replacement, 1);
  }
}

TEST_CASE("Global collection attempts all applicable targets and preserves every successful configuration",
          "[global_collection][wrapper]") {
  const auto api           = GENERATE(CollectionApi::COUNTERS, CollectionApi::METRICS, CollectionApi::METRIC_GROUPS);
  const auto failure_stage = GENERATE(FailureStage::BACKEND, FailureStage::CLOCK);
  const auto failure_mask  = GENERATE(1U, 2U, 4U, 5U, 7U);
  const bool uncached      = GENERATE(false, true);
  CAPTURE(api, failure_stage, failure_mask, uncached);
  GlobalCollectionFixture fixture{api};
  fixture.params.flags     = uncached ? static_cast<uint32_t>(ASTL_NO_CACHING) : 0U;
  const auto* const shared = fixture.Add(fixture.targets);
  auto&             failures =
      failure_stage == FailureStage::BACKEND ? fixture.backend->configure_failures : fixture.backend->clock_failures;
  for (size_t index = 0; index < fixture.targets.size(); ++index) {
    if ((failure_mask & (1U << index)) != 0U) {
      failures.emplace(fixture.targets[index], ASTL_STATUS_BAD_CONFIGURATION);
    }
  }
  const std::array handles{fixture.SelectionHandle(shared)};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_BAD_CONFIGURATION);
  CHECK(std::string(astlGetLastStatusString()).find("BAD_CONFIGURATION") != std::string::npos);
  CHECK(fixture.backend->reset_count == 1);
  REQUIRE(fixture.backend->configure_calls == fixture.targets);

  std::unordered_set<astl::OperationId> operation_ids;
  for (const auto* target : fixture.targets) {
    const bool failed = failures.contains(target);
    CHECK(fixture.orchestrator->GetTargetCollectionState(target).value() ==
          (failed ? State::UNCONFIGURED : State::CONFIGURED));
    CHECK(fixture.backend->configured.contains(target) == !failed);
    if (failed) {
      CHECK(ReadImmediateOnTarget(target) == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
      continue;
    }
    for (const auto id : fixture.backend->configured.at(target)) {
      CHECK(operation_ids.insert(id).second);
    }
    REQUIRE(ReadImmediateOnTarget(target) == ASTL_STATUS_SUCCESS);
    fixture.ExpectSamples(target, shared, 1);
  }
  if (failure_stage == FailureStage::CLOCK) {
    CHECK(fixture.backend->cleared_targets.size() == failures.size());
  }
  if (failures.size() == fixture.targets.size()) {
    CHECK(StartCollection() == ASTL_STATUS_COLLECTION_NOT_CONFIGURED);
    return;
  }

  REQUIRE(StartCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(ReadImmediate() == ASTL_STATUS_SUCCESS);
  for (const auto* target : fixture.targets) {
    if (!failures.contains(target)) {
      fixture.ExpectSamples(target, shared, 1);
    }
  }
  REQUIRE(ReadImmediate() == ASTL_STATUS_SUCCESS);
  for (const auto* target : fixture.targets) {
    if (!failures.contains(target)) {
      fixture.ExpectSamples(target, shared, uncached ? 1U : 2U);
      REQUIRE(StopCollectionOnTarget(target) == ASTL_STATUS_SUCCESS);
    }
  }
  CHECK(fixture.backend->active.empty());
}

TEST_CASE("Global collection retains the first error and diagnostic after later attempts",
          "[global_collection][global_collection_logging][wrapper]") {
  const auto api           = GENERATE(CollectionApi::COUNTERS, CollectionApi::METRICS, CollectionApi::METRIC_GROUPS);
  const auto first_status  = GENERATE(ASTL_STATUS_BAD_CONFIGURATION, astl::kInternalNotImplemented);
  const auto failure_stage = GENERATE(FailureStage::BACKEND, FailureStage::CLOCK);
  CAPTURE(api, first_status, failure_stage);
  GlobalCollectionFixture fixture{api};
  const auto* const       shared = fixture.Add(fixture.targets);
  auto&                   failures =
      failure_stage == FailureStage::BACKEND ? fixture.backend->configure_failures : fixture.backend->clock_failures;
  failures.emplace(fixture.targets[0], first_status);
  failures.emplace(fixture.targets[2], ASTL_STATUS_FILE_ERROR);
  const std::array handles{fixture.SelectionHandle(shared)};

  REQUIRE(fixture.Configure(handles) ==
          (astl::IsInternalStatus(first_status) ? ASTL_STATUS_INTERNAL_ERROR : first_status));
  const std::string diagnostic = astlGetLastStatusString();
  CHECK(diagnostic.find(astlStatusString(first_status)) != std::string::npos);
  CHECK(diagnostic.find("FILE_ERROR") == std::string::npos);
  CHECK(diagnostic.find("global-2") == std::string::npos);
  CHECK(fixture.backend->reset_count == 1);
  REQUIRE(fixture.backend->configure_calls == fixture.targets);
  CHECK(fixture.orchestrator->GetTargetCollectionState(fixture.targets[1]).value() == State::CONFIGURED);
  REQUIRE(ReadImmediateOnTarget(fixture.targets[1]) == ASTL_STATUS_SUCCESS);
  fixture.ExpectSamples(fixture.targets[1], shared, 1);
}

TEST_CASE("Global collection recovers from all-target failure without leaking reset state",
          "[global_collection][wrapper]") {
  const auto api             = GENERATE(CollectionApi::COUNTERS, CollectionApi::METRICS, CollectionApi::METRIC_GROUPS);
  const bool target_specific = GENERATE(false, true);
  CAPTURE(api, target_specific);
  GlobalCollectionFixture fixture{api};
  const auto* const       shared = fixture.Add(fixture.targets);
  for (const auto* target : fixture.targets) {
    fixture.backend->configure_failures.emplace(target, ASTL_STATUS_BAD_CONFIGURATION);
  }
  const std::array handles{fixture.SelectionHandle(shared)};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_BAD_CONFIGURATION);
  REQUIRE(fixture.backend->reset_count == 1);
  REQUIRE(fixture.backend->configure_calls == fixture.targets);
  fixture.backend->configure_failures.clear();
  fixture.backend->configure_calls.clear();

  if (target_specific) {
    for (const auto* target : fixture.targets) {
      REQUIRE(fixture.ConfigureOnTarget(target, handles) == ASTL_STATUS_SUCCESS);
    }
  } else {
    REQUIRE(fixture.Configure(handles) == ASTL_STATUS_SUCCESS);
  }
  CHECK(std::string(astlGetLastStatusString()).empty());
  CHECK(fixture.backend->reset_count == 2);
  REQUIRE(fixture.backend->configure_calls == fixture.targets);
  CHECK(fixture.backend->configured.at(fixture.targets.front()).front() == astl::kFirstAssignableOperationId);
  REQUIRE(StartCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(ReadImmediate() == ASTL_STATUS_SUCCESS);
  for (const auto* target : fixture.targets) {
    fixture.ExpectSamples(target, shared, 1);
    REQUIRE(StopCollectionOnTarget(target) == ASTL_STATUS_SUCCESS);
  }
}

TEST_CASE("Already-reset internal configuration still rejects running and paused sessions",
          "[global_collection][wrapper]") {
  const bool              counters = GENERATE(false, true);
  const bool              paused   = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  const auto* const       shared = fixture.Add(fixture.targets);
  const std::array        handles{shared};
  REQUIRE(fixture.ConfigureOnTarget(fixture.targets[0], handles) == ASTL_STATUS_SUCCESS);
  REQUIRE(StartCollectionOnTarget(fixture.targets[0]) == ASTL_STATUS_SUCCESS);
  if (paused) {
    REQUIRE(PauseCollectionOnTarget(fixture.targets[0]) == ASTL_STATUS_SUCCESS);
  }
  const auto     original_configuration = fixture.backend->configured;
  constexpr auto policy                 = astl::Orchestrator::CollectionConfigureResetPolicy::ALREADY_RESET;
  const auto     status =
      counters ? fixture.orchestrator->ConfigureCounterCollection(fixture.targets[1], &fixture.params, handles, policy)
                   : fixture.orchestrator->ConfigureMetricCollection(fixture.targets[1], &fixture.params, handles, policy);
  REQUIRE(status == ASTL_STATUS_COLLECTION_ALREADY_RUNNING);
  CHECK(fixture.backend->reset_count == 1);
  CHECK(fixture.backend->configure_calls == std::vector{fixture.targets[0]});
  CHECK(fixture.backend->configured == original_configuration);
  REQUIRE(StopCollectionOnTarget(fixture.targets[0]) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Global collection propagates reset failure without configuring any target", "[global_collection][wrapper]") {
  const auto              api = GENERATE(CollectionApi::COUNTERS, CollectionApi::METRICS, CollectionApi::METRIC_GROUPS);
  GlobalCollectionFixture fixture{api};
  const auto* const       shared = fixture.Add(fixture.targets);
  fixture.backend->reset_status  = ASTL_STATUS_BAD_CONFIGURATION;
  const std::array handles{fixture.SelectionHandle(shared)};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_BAD_CONFIGURATION);
  CHECK(fixture.backend->reset_count == 1);
  CHECK(fixture.backend->configure_calls.empty());
}

TEST_CASE("Global collection preserves internal backend diagnostics", "[global_collection][wrapper]") {
  const bool              counters = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  const auto* const       handle = fixture.Add({fixture.targets[0]});
  fixture.backend->configure_failures.emplace(fixture.targets[0], astl::kInternalNotImplemented);
  const std::array handles{handle};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_INTERNAL_ERROR);
  CHECK(std::string(astlGetLastStatusString()) == "NOT_IMPLEMENTED");
  fixture.backend->configure_failures.clear();
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_SUCCESS);
  CHECK(std::string(astlGetLastStatusString()).empty());
}

TEST_CASE("Global collection validates parameter structures and flags before configuration",
          "[global_collection][wrapper]") {
  const bool              counters = GENERATE(false, true);
  GlobalCollectionFixture fixture{counters};
  const auto* const       handle = fixture.Add({fixture.targets[0]});
  ASTL_INIT_STRUCT(astl_configure_counter_collection_params_t, counter_params, .flags = 0,
                   .collection_params = &fixture.params, .counter_handles = &handle, .counter_count = 1);
  ASTL_INIT_STRUCT(astl_configure_metric_collection_params_t, metric_params, .flags = 0,
                   .collection_params = &fixture.params, .metric_handles = &handle, .metric_count = 1);
  astl_status_code expected = ASTL_STATUS_BAD_ARGUMENT;
  SECTION("null request") {
    REQUIRE((counters ? astlConfigureCounterCollection(nullptr) : astlConfigureMetricCollection(nullptr)) == expected);
    return;
  }
  SECTION("old request size") {
    --counter_params.size;
    --metric_params.size;
    expected = ASTL_STATUS_OLD_STRUCT_VERSION;
  }
  SECTION("new request size") {
    ++counter_params.size;
    ++metric_params.size;
    expected = ASTL_STATUS_NEW_STRUCT_VERSION;
  }
  SECTION("reserved request flags") {
    counter_params.flags = metric_params.flags = 1;
    expected                                   = ASTL_STATUS_INVALID_FLAG_VALUE;
  }
  SECTION("null collection parameters") {
    counter_params.collection_params = metric_params.collection_params = nullptr;
  }
  SECTION("null handle array") { counter_params.counter_handles = metric_params.metric_handles = nullptr; }
  SECTION("zero handle count") { counter_params.counter_count = metric_params.metric_count = 0; }
  SECTION("old collection parameters") {
    --fixture.params.size;
    expected = ASTL_STATUS_OLD_STRUCT_VERSION;
  }
  SECTION("new collection parameters") {
    ++fixture.params.size;
    expected = ASTL_STATUS_NEW_STRUCT_VERSION;
  }
  SECTION("unknown collection flags") {
    fixture.params.flags = 0x80000000U;
    expected             = ASTL_STATUS_INVALID_FLAG_VALUE;
  }
  SECTION("conflicting optimization flags") {
    fixture.params.flags =
        ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_MEMORY | ASTL_COLLECTION_PARAMETERS_FLAG_OPTIMIZE_OVERHEAD;
    expected = ASTL_STATUS_INVALID_FLAG_VALUE;
  }
  REQUIRE((counters ? astlConfigureCounterCollection(&counter_params)
                    : astlConfigureMetricCollection(&metric_params)) == expected);
  CHECK(fixture.backend->reset_count == 0);
  CHECK(fixture.backend->configure_calls.empty());
}

TEST_CASE("A finished immediate read permits replacement without a stop", "[wrapper][init]") {
  GlobalCollectionFixture fixture{true};
  const auto*             target = fixture.targets[0];
  const std::array        handles{fixture.Add({target})};
  REQUIRE(fixture.Configure(handles) == ASTL_STATUS_SUCCESS);
  REQUIRE(ReadImmediateOnTarget(target) == ASTL_STATUS_SUCCESS);
  astl_initialize_params_t bad{};
  bad.size      = sizeof(bad);
  bad.log_level = ASTL_LOG_LEVEL_UNKNOWN;
  CHECK(astlInitialize(&bad) == ASTL_STATUS_BAD_CONFIGURATION);
  constexpr auto invalid_level = std::numeric_limits<std::underlying_type_t<astl_log_level_t>>::max();
  std::memcpy(&bad.log_level, &invalid_level, sizeof(invalid_level));
  CHECK(astlInitialize(&bad) == ASTL_STATUS_BAD_CONFIGURATION);
  REQUIRE(ReadImmediateOnTarget(target) == ASTL_STATUS_SUCCESS);
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  CHECK(ReadImmediateOnTarget(target) == ASTL_STATUS_INVALID_TARGET_HANDLE);
}
