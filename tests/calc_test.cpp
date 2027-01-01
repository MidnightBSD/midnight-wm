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

  const std::string at_limit = "1" + std::string(calc_expression_bytes - 1, ' ');
  if (!check(evaluate_expression(at_limit, state).has_value(), "exact byte limit")) return 1;
  if (!check(!evaluate_expression(at_limit + " ", state), "oversized expression")) return 1;

  for (const std::string prefix : {"(", "abs(", "-", "1^"}) {
    std::string nested = "1";
    for (std::size_t i = 1; i < calc_max_depth; ++i) {
      nested = prefix + nested;
      if (prefix.back() == '(') nested += ')';
    }
    if (!check(evaluate_expression(nested, state).has_value(), "depth boundary")) return 1;
    nested = prefix + nested;
    if (prefix.back() == '(') nested += ')';
    r = evaluate_expression(nested, state);
    if (!check(!r && r.error() == "Expression nested too deeply", "recursive path limit")) return 1;
  }
  std::string flat = "0";
  for (int i = 0; i < 1000; ++i) flat += "+1";
  r = evaluate_expression(flat, state);
  if (!check(r && *r == 1000, "flat operations release depth")) return 1;

  for (const auto* text : {"☃", "1☃", "1+\x01", "1\xff", "1\xe2\x80\xae"}) {
    r = evaluate_expression(text, state);
    const auto offset = std::string_view(text).find_first_not_of("1+");
    if (!check(!r && r.error() == "Unexpected character at byte " + std::to_string(offset + 1),
               "diagnostics do not echo unsafe bytes")) return 1;
  }
  r = evaluate_expression(std::string(512, 'a'), state);
  if (!check(!r && r.error() == "Identifier too long", "bounded identifier diagnostic")) return 1;
  r = evaluate_expression("π + PI", state);
  if (!check(r && approx(*r, 2 * std::acos(-1.0)), "UTF-8 pi and uppercase identifier")) return 1;
  if (!check(!evaluate_expression("atan(exp(1000))", state), "function overflow")) return 1;
  if (!check(!evaluate_expression("atan(1e308 * 10)", state), "multiplication overflow")) return 1;
  if (!check(!evaluate_expression("atan(1e308 + 1e308)", state), "addition overflow")) return 1;

  if (!check(format_calc_number(0.0) == "0" && format_calc_number(-0.0) == "0", "zero formatting")) return 1;
  if (!check(format_calc_number(3.5) == "3.5", "decimal formatting")) return 1;

  return 0;
}
