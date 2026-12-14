// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <string>

#include "astl/astl_telemetry.h"

namespace astl {
// Written under the C API mutex only when collector work has quiesced.
struct InitializationOptions {
  std::string      temp_dir;
  std::string      output_dir;
  std::string      collectors;
  std::string      perfetto_path;
  std::string      interval_csv_path;
  astl_log_level_t log_level{ASTL_LOG_LEVEL_OFF};
  std::string      log_name;
  std::string      scmi_interface;
  bool             log_console{false};
  bool             log_source_location{false};
  bool             log_raw_samples{false};
  bool             scmi_software_timestamps{false};

  auto OutputPath(const std::string& name) const -> std::string {
    return name.empty() ? std::string{} : (std::filesystem::path(output_dir) / name).string();
  }
};

inline auto RuntimeOptions() -> InitializationOptions& {
  static InitializationOptions options;
  return options;
}

}  // namespace astl
