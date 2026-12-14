// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include <thread>

#include "../../test_includes.hpp"
#include "../../test_utilities.hpp"

namespace {
class InitializeWrapperTests : public Catch::EventListenerBase {
 public:
  using EventListenerBase::EventListenerBase;
  void testCaseStarting([[maybe_unused]] const Catch::TestCaseInfo& test_info) override {
    if (InitializeTestRuntime() != ASTL_STATUS_SUCCESS) {
      throw std::runtime_error(astlGetLastStatusString());
    }
  }
};
CATCH_REGISTER_LISTENER(InitializeWrapperTests)
}  // namespace

TEST_CASE("Explicit initialization validates options, allows retry and serializes concurrent callers",
          "[wrapper][init]") {
  TestOrchestratorInjector uninitialized(nullptr);
  uint32_t                 count = 0;
  ASTL_INIT_STRUCT(astl_get_target_count_params_t, query, .flags = 0, .target_count = &count);
  CHECK(astlGetTargetCount(&query) == ASTL_STATUS_NOT_INITIALIZED);
  CHECK(astlLoadCollection(nullptr) == ASTL_STATUS_NOT_INITIALIZED);
  auto options = TestInitializationOptions();
  options.size = sizeof(options) - 1;
  CHECK(astlInitialize(&options) == ASTL_STATUS_OLD_STRUCT_VERSION);
  options.size = sizeof(options) + 1;
  CHECK(astlInitialize(&options) == ASTL_STATUS_NEW_STRUCT_VERSION);
  options.size  = sizeof(options);
  options.flags = 1;
  CHECK(astlInitialize(&options) == ASTL_STATUS_INVALID_FLAG_VALUE);
  options.flags = 0;
  EnvVarGuard collectors{astl::EnvVar::ASTL_COLLECTORS, "unknown-collector"};
  CHECK(astlInitialize(&options) == ASTL_STATUS_BAD_CONFIGURATION);
  CHECK(astlGetTargetCount(&query) == ASTL_STATUS_NOT_INITIALIZED);
  REQUIRE(astl::UnsetEnvVar(astl::EnvVar::ASTL_COLLECTORS) == ASTL_STATUS_SUCCESS);
  REQUIRE(astlInitialize(&options) == ASTL_STATUS_SUCCESS);
  astl_status_code other_status = ASTL_STATUS_INTERNAL_ERROR;
  std::thread      other([&] { other_status = InitializeTestRuntime(); });
  auto             status = astlInitialize(&options);
  other.join();
  REQUIRE(status == ASTL_STATUS_SUCCESS);
  REQUIRE(other_status == ASTL_STATUS_SUCCESS);
  CHECK(astlGetTargetCount(&query) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Initialization captures environment settings until the next successful initialization", "[wrapper][init]") {
  using astl::EnvVar;
  EnvVarGuard selection{EnvVar::ASTL_COLLECTORS, "scmi"};
  EnvVarGuard interface_guard{EnvVar::ASTL_SCMI_INTERFACE, "sysfs"};
  EnvVarGuard timestamps{EnvVar::ASTL_SCMI_USE_SOFTWARE_CLOCK_TIMESTAMPS, "on"};
  EnvVarGuard source_location{EnvVar::ASTL_LOG_SOURCE_LOC, "1"};
  EnvVarGuard trace_path{EnvVar::ASTL_OUTPUT_PERFETTO, "first.json"};
  EnvVarGuard interval_path{EnvVar::ASTL_OUTPUT_INTERVAL_CSV, "first.csv"};
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);

  REQUIRE(astl::SetEnvVar(EnvVar::ASTL_COLLECTORS, "unknown-collector") == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::SetEnvVar(EnvVar::ASTL_SCMI_INTERFACE, "ioctl") == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::SetEnvVar(EnvVar::ASTL_SCMI_USE_SOFTWARE_CLOCK_TIMESTAMPS, "off") == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::UnsetEnvVar(EnvVar::ASTL_LOG_SOURCE_LOC) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::SetEnvVar(EnvVar::ASTL_OUTPUT_PERFETTO, "second.json") == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::SetEnvVar(EnvVar::ASTL_OUTPUT_INTERVAL_CSV, "second.csv") == ASTL_STATUS_SUCCESS);
  CHECK(InitializeTestRuntime() == ASTL_STATUS_BAD_CONFIGURATION);
  CHECK(astl::RuntimeOptions().collectors == "scmi");
  CHECK(astl::RuntimeOptions().scmi_interface == "sysfs");
  CHECK(astl::RuntimeOptions().scmi_software_timestamps);
  CHECK(astl::RuntimeOptions().log_source_location);
  CHECK(astl::RuntimeOptions().perfetto_path == "first.json");
  CHECK(astl::RuntimeOptions().interval_csv_path == "first.csv");

  REQUIRE(astl::UnsetEnvVar(EnvVar::ASTL_COLLECTORS) == ASTL_STATUS_SUCCESS);
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  CHECK(astl::RuntimeOptions().collectors.empty());
  CHECK(astl::RuntimeOptions().scmi_interface == "ioctl");
  CHECK_FALSE(astl::RuntimeOptions().scmi_software_timestamps);
  CHECK_FALSE(astl::RuntimeOptions().log_source_location);
  CHECK(astl::RuntimeOptions().perfetto_path == "second.json");
  CHECK(astl::RuntimeOptions().interval_csv_path == "second.csv");
}
