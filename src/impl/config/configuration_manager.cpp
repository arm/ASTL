// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "config/configuration_manager.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>

#include "astl/astl_telemetry.h"
#include "astl_cxx_compat.hpp"
#include "astl_logger.hpp"
#include "config/astl_configuration.hpp"

namespace astl {
namespace ConfigurationManager {

auto GetConfiguration() -> astl::compat::expected<AstlConfiguration, astl_status_code> {
  return AstlConfiguration::CreateConfiguration();
};

}  // namespace ConfigurationManager

}  // namespace astl
