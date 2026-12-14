// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <filesystem>
#include <fstream>
#include <string_view>

#include "../../test_includes.hpp"
#include "../../test_utilities.hpp"
#include "astl_cxx_compat.hpp"
#include "astl_utils.hpp"
#include "config/astl_configuration.hpp"
#include "procfs/procfs_utils.hpp"
#include "scmi/scmi_constants.hpp"

namespace fs = std::filesystem;

namespace {

void CreateConfigTree(const fs::path& config_dir) {
  std::error_code ec;
  fs::create_directories(config_dir / "metrics", ec);
  REQUIRE(!ec);
  std::ofstream(config_dir / "metrics" / "fixture.json") << "{}";
  fs::create_directories(config_dir / "scmi" / "public", ec);
  REQUIRE(!ec);
}

auto CreateConfigurationWithRootOverride(std::string_view config_dir_name, astl::EnvVar root_env_var,
                                         const fs::path& root_override)
    -> astl::compat::expected<astl::AstlConfiguration, astl_status_code> {
  const fs::path config_dir = fs::temp_directory_path() / std::string{config_dir_name};
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  EnvVarGuard root_guard(root_env_var, root_override.string());

  return astl::AstlConfiguration::CreateConfiguration();
}

}  // namespace

TEST_CASE("AstlConfiguration::CreateConfiguration uses valid ASTL_CONFIG_DIR override", "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_env_override";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->config_dir_path.empty());
  REQUIRE(configuration_result->metrics_dir_path == "metrics");
  REQUIRE(configuration_result->scmi_specification_dir == fs::path("scmi/public"));
}

TEST_CASE("AstlConfiguration::CreateConfiguration parses ASTL_COLLECTORS allowlist", "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_collectors_allowlist";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard  config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  ScopedOption collectors_guard(astl::RuntimeOptions().collectors, " SCMI, scmi ");

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->collectors.IsEnabled(astl::CollectorType::SCMI));
  REQUIRE_FALSE(configuration_result->collectors.IsEnabled(astl::CollectorType::LIBSENSORS));
  REQUIRE_FALSE(configuration_result->collectors.IsEnabled(astl::CollectorType::PROCFS));
}

TEST_CASE("AstlConfiguration::CreateConfiguration defaults to all compiled collectors", "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_collectors_default";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard  config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  ScopedOption collectors_guard(astl::RuntimeOptions().collectors, "   ");

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->collectors.IsEnabled(astl::CollectorType::SCMI));
#if defined(ASTL_INCLUDE_LIBSENSORS)
  REQUIRE(configuration_result->collectors.IsEnabled(astl::CollectorType::LIBSENSORS));
#else
  REQUIRE_FALSE(configuration_result->collectors.IsEnabled(astl::CollectorType::LIBSENSORS));
#endif
#if defined(ASTL_INCLUDE_PROCFS)
  REQUIRE(configuration_result->collectors.IsEnabled(astl::CollectorType::PROCFS));
#else
  REQUIRE_FALSE(configuration_result->collectors.IsEnabled(astl::CollectorType::PROCFS));
#endif
}

TEST_CASE("AstlConfiguration::CreateConfiguration rejects unknown collectors", "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_collectors_unknown";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard  config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  ScopedOption collectors_guard(astl::RuntimeOptions().collectors, "scmi,typo");

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE_FALSE(configuration_result.has_value());
  REQUIRE(configuration_result.error() == ASTL_STATUS_BAD_CONFIGURATION);
}

TEST_CASE("AstlConfiguration::CreateConfiguration validates procfs build availability", "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_collectors_procfs";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard  config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  ScopedOption collectors_guard(astl::RuntimeOptions().collectors, "procfs");

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

#if defined(ASTL_INCLUDE_PROCFS)
  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->collectors.IsEnabled(astl::CollectorType::PROCFS));
  REQUIRE_FALSE(configuration_result->collectors.IsEnabled(astl::CollectorType::SCMI));
#else
  REQUIRE_FALSE(configuration_result.has_value());
  REQUIRE(configuration_result.error() == ASTL_STATUS_BAD_CONFIGURATION);
#endif
}

TEST_CASE("AstlConfiguration::CreateConfiguration rejects invalid ASTL_CONFIG_DIR override", "[AstlConfiguration]") {
  const fs::path  invalid_dir = fs::temp_directory_path() / "astl_missing_config_dir";
  TempFileGuard   config_guard(invalid_dir);
  std::error_code ec;
  fs::remove_all(invalid_dir, ec);

  EnvVarGuard config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, invalid_dir.string());

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE_FALSE(configuration_result.has_value());
  REQUIRE(configuration_result.error() == ASTL_STATUS_BAD_CONFIGURATION);
}

TEST_CASE("AstlConfiguration::CreateConfiguration honors ASTL_SCMI_SYSFS_TELEMETRY_ROOT override",
          "[AstlConfiguration]") {
  const fs::path sysfs_root = fs::temp_directory_path() / "astl_fake_scmi_sysfs";
  TempFileGuard  sysfs_guard(sysfs_root);

  auto configuration_result = CreateConfigurationWithRootOverride(
      "astl_config_sysfs_override", astl::EnvVar::ASTL_SCMI_SYSFS_TELEMETRY_ROOT, sysfs_root);

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->scmi_sysfs_telemetry_root_path == sysfs_root);
}

TEST_CASE("AstlConfiguration::CreateConfiguration uses default SCMI sysfs root when override is unset",
          "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_default_sysfs";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  EnvVarGuard sysfs_guard_var(astl::EnvVar::ASTL_SCMI_SYSFS_TELEMETRY_ROOT, "");

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->scmi_sysfs_telemetry_root_path == astl::kDefaultScmiSysfsTelemetryRootPath);
}

TEST_CASE("AstlConfiguration::CreateConfiguration honors ASTL_SCMI_IOCTL_DEV_ROOT override", "[AstlConfiguration]") {
  const fs::path ioctl_device_dir = fs::temp_directory_path() / "astl_fake_scmi_ioctl";
  TempFileGuard  ioctl_guard(ioctl_device_dir);

  auto configuration_result = CreateConfigurationWithRootOverride(
      "astl_config_ioctl_override", astl::EnvVar::ASTL_SCMI_IOCTL_DEV_ROOT, ioctl_device_dir);

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->scmi_ioctl_device_root_path == ioctl_device_dir);
}

TEST_CASE("AstlConfiguration::CreateConfiguration honors ASTL_PROCFS_ROOT override", "[AstlConfiguration]") {
  const fs::path procfs_root = fs::temp_directory_path() / "astl_fake_procfs";
  TempFileGuard  procfs_guard(procfs_root);

  auto configuration_result =
      CreateConfigurationWithRootOverride("astl_config_procfs_override", astl::EnvVar::ASTL_PROCFS_ROOT, procfs_root);

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->procfs_root_path == procfs_root);
}

TEST_CASE("AstlConfiguration::CreateConfiguration uses default procfs root when override is unset",
          "[AstlConfiguration]") {
  const fs::path config_dir = fs::temp_directory_path() / "astl_config_default_procfs";
  TempFileGuard  config_guard(config_dir);
  CreateConfigTree(config_dir);

  EnvVarGuard config_dir_guard(astl::EnvVar::ASTL_CONFIG_DIR, config_dir.string());
  EnvVarGuard procfs_guard_var(astl::EnvVar::ASTL_PROCFS_ROOT, "");

  auto configuration_result = astl::AstlConfiguration::CreateConfiguration();

  REQUIRE(configuration_result.has_value());
  REQUIRE(configuration_result->procfs_root_path == astl::procfs::kDefaultProcfsRootPath);
}

TEST_CASE("Portable system collector allowlist skips unavailable backends",
          "[AstlConfiguration][windows_pdh_collector]") {
  ScopedOption selected(astl::RuntimeOptions().collectors, "procfs,windows_pdh");
  auto         configuration = astl::AstlConfiguration::CreateConfiguration();
#if defined(ASTL_INCLUDE_PROCFS) || defined(ASTL_INCLUDE_WINDOWS_PDH)
  REQUIRE(configuration.has_value());
  CHECK_FALSE(configuration->collectors.IsEnabled(astl::CollectorType::SCMI));
  CHECK_FALSE(configuration->collectors.IsEnabled(astl::CollectorType::LIBSENSORS));
#  if defined(ASTL_INCLUDE_PROCFS)
  CHECK(configuration->collectors.IsEnabled(astl::CollectorType::PROCFS));
#  else
  CHECK_FALSE(configuration->collectors.IsEnabled(astl::CollectorType::PROCFS));
#  endif
#  if defined(ASTL_INCLUDE_WINDOWS_PDH)
  CHECK(configuration->collectors.IsEnabled(astl::CollectorType::WINDOWS_PDH));
#  else
  CHECK_FALSE(configuration->collectors.IsEnabled(astl::CollectorType::WINDOWS_PDH));
#  endif
#else
  REQUIRE_FALSE(configuration.has_value());
  CHECK(configuration.error() == ASTL_STATUS_BAD_CONFIGURATION);
#endif
}
