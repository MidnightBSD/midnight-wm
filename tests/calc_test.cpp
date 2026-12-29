// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "calc_core.hpp"

#include <cmath>
#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
bool approx(double a, double b, double eps = 1e-9) {
  return std::abs(a - b) <= eps;
}
}  // namespace

int main() {
  CalcState state;

  auto r = evaluate_expression("2 + 3 * 4", state);
  if (!check(r && approx(*r, 14.0), "operator precedence")) return 1;

  r = evaluate_expression("(2 + 3) * 4", state);
  if (!check(r && approx(*r, 20.0), "parentheses")) return 1;

  r = evaluate_expression("2 ^ 3 ^ 2", state);
  if (!check(r && approx(*r, 512.0), "right-associative power")) return 1;

  r = evaluate_expression("-3^2", state);
  if (!check(r && approx(*r, -9.0), "unary minus vs power")) return 1;

  r = evaluate_expression("5!", state);
  if (!check(r && approx(*r, 120.0), "factorial")) return 1;

  r = evaluate_expression("sin(30) + cos(60)", state);
  if (!check(r && approx(*r, 1.0), "degrees trig")) return 1;

  state.angle_mode = AngleMode::radians;
  r = evaluate_expression("sin(pi / 2)", state);
  if (!check(r && approx(*r, 1.0), "radians trig with pi")) return 1;

  r = evaluate_expression("ln(e^3) + log(100) + log2(8)", state);
  if (!check(r && approx(*r, 8.0), "logarithms and e")) return 1;

  r = evaluate_expression("sqrt(16) + cbrt(27) + abs(-5)", state);
  if (!check(r && approx(*r, 12.0), "roots and abs")) return 1;

  state.ans = 42.0;
  r = evaluate_expression("ans * 2", state);
  if (!check(r && approx(*r, 84.0), "ans constant")) return 1;

  r = evaluate_expression("1 / 0", state);
  if (!check(!r, "division by zero fails")) return 1;

  r = evaluate_expression("sqrt(-1)", state);
  if (!check(!r, "sqrt negative fails")) return 1;

  r = evaluate_expression("(-1)!", state);
  if (!check(!r, "negative factorial fails")) return 1;

  if (!check(format_calc_number(0.0) == "0" && format_calc_number(-0.0) == "0", "zero formatting")) return 1;
  if (!check(format_calc_number(3.5) == "3.5", "decimal formatting")) return 1;

  return 0;
}
