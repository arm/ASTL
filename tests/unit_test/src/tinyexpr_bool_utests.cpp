// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <limits>

#include "tinyexpr.h"

namespace {
struct BooleanCase {
  te_type value;
  bool    expected;
};
constexpr auto kBooleanCases = std::to_array<BooleanCase>({
    {0.0,                                         false},
    {-0.0,                                        false},
    {1.0,                                         true },
    {-1.0,                                        true },
    {std::numeric_limits<te_type>::lowest(),      true },
    {(std::numeric_limits<te_type>::max)(),       true },
    {std::numeric_limits<te_type>::min(),         true },
    {std::numeric_limits<te_type>::denorm_min(),  true },
    {-std::numeric_limits<te_type>::denorm_min(), true },
    {std::numeric_limits<te_type>::quiet_NaN(),   false},
    {std::numeric_limits<te_type>::infinity(),    false},
    {-std::numeric_limits<te_type>::infinity(),   false},
});

static_assert(std::ranges::all_of(kBooleanCases, [](const auto& test) {
  return te_parser::number_to_bool(test.value) == test.expected;
}));
}  // namespace

TEST_CASE("Tinyexpr numeric boolean conversion agrees at compile time and runtime", "[tinyexpr][cxx_compat]") {
  for (const auto& test : kBooleanCases) {
    volatile te_type runtime_value = test.value;
    CHECK(te_parser::number_to_bool(runtime_value) == test.expected);
  }
}
