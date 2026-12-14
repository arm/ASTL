// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
// SPDX-License-Identifier: Apache-2.0
#include <filesystem>
#include <span>
#include <string_view>

#include "astl/astl_telemetry.h"

int main(int argc, char** argv) {
  if (argc != 2 && argc != 3) {
    return 2;
  }
  if (argc == 3) {
    std::filesystem::current_path(std::span(argv, static_cast<std::size_t>(argc))[2]);
  }
  astl_initialize_params_t params{};
  params.size         = sizeof(params);
  const auto expected = std::string_view(std::span(argv, static_cast<std::size_t>(argc))[1]) == "bad"
                            ? ASTL_STATUS_BAD_CONFIGURATION
                            : ASTL_STATUS_SUCCESS;
  return astlInitialize(&params) == expected ? 0 : 1;
}
