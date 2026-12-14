// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef CONFIGURATION_MANAGER_HPP_
#define CONFIGURATION_MANAGER_HPP_

#include <filesystem>

#include "astl/astl_telemetry.h"
#include "astl_cxx_compat.hpp"
#include "config/astl_configuration.hpp"

namespace astl {
namespace ConfigurationManager {

/**
 * @brief Determine the path to the configuration JSON file and parse it into an AstlConfiguration object
 *
 * @return If successful, returns the path the configuration JSON file.
 * If unsuccessful, returns an appropriate astl_status_code error.
 */
auto GetConfiguration() -> astl::compat::expected<AstlConfiguration, astl_status_code>;

}  // namespace ConfigurationManager

}  // namespace astl

#endif  // CONFIGURATION_MANAGER_HPP_
