// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0
#pragma once

#if __has_include(<scope>)
#  include <scope>
#endif

#if defined(__cpp_lib_scope_exit)
namespace astl::compat {
using std::scope_exit;
}
#elif __has_include(<experimental/scope>)
#  include <experimental/scope>
namespace astl::compat {
using std::experimental::scope_exit;
}
#else
#  include <type_traits>
#  include <utility>

namespace astl::compat {

template <class ExitFunction>
class scope_exit {
 public:
  constexpr explicit scope_exit(ExitFunction&& function) noexcept(std::is_nothrow_move_constructible_v<ExitFunction>)
      : function_(std::move(function)) {}

  scope_exit(const scope_exit&)                    = delete;
  auto operator=(const scope_exit&) -> scope_exit& = delete;

  constexpr scope_exit(scope_exit&& other) noexcept(std::is_nothrow_move_constructible_v<ExitFunction>)
      : function_(std::move(other.function_)), active_(std::exchange(other.active_, false)) {}

  constexpr auto operator=(scope_exit&&) -> scope_exit& = delete;

  constexpr ~scope_exit() noexcept {
    if (active_) {
      function_();
    }
  }

  constexpr auto release() noexcept -> void { active_ = false; }

 private:
  ExitFunction function_;
  bool         active_{true};
};

template <class ExitFunction>
scope_exit(ExitFunction) -> scope_exit<ExitFunction>;

}  // namespace astl::compat
#endif
