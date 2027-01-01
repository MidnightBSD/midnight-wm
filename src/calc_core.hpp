// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace midnight {

inline constexpr std::size_t calc_expression_bytes = 4096;
inline constexpr std::size_t calc_max_depth = 64;

enum class AngleMode { degrees, radians };

struct CalcState {
  AngleMode angle_mode{AngleMode::degrees};
  double ans{0.0};
  double memory{0.0};
  bool has_memory{false};
};

// Evaluates a mathematical expression using the current calculator state.
// Supports +, -, *, /, %, ^, !, parentheses, constants (pi, e, ans),
// and scientific functions (sin, cos, tan, asin, acos, atan, sinh, cosh, tanh,
// ln, log, log2, sqrt, cbrt, abs, exp, floor, ceil).
std::expected<double, std::string> evaluate_expression(std::string_view expr, const CalcState& state);

// Formats a finite floating-point number cleanly for display.
std::string format_calc_number(double value);

}  // namespace midnight
