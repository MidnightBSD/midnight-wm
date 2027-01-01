// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "calc_core.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace midnight {
namespace {

class Parser {
 public:
  Parser(std::string_view input, const CalcState& state) : input_(input), state_(state) {}

  std::expected<double, std::string> parse() {
    skip_ws();
    if (pos_ >= input_.size()) return std::unexpected("Empty expression");
    auto val = parse_add_sub();
    if (!val) return val;
    skip_ws();
    if (pos_ < input_.size()) return unexpected_character();
    if (!std::isfinite(*val)) return std::unexpected("Result is undefined or out of range");
    return (*val == 0.0) ? 0.0 : *val;
  }

 private:
  std::string_view input_;
  const CalcState& state_;
  std::size_t pos_{0};
  std::size_t depth_{0};

  // A single byte from the input may be a control or part of a UTF-8 character.
  std::unexpected<std::string> unexpected_character() const {
    return std::unexpected("Unexpected character at byte " + std::to_string(pos_ + 1));
  }

  void skip_ws() {
    while (pos_ < input_.size() && std::isspace(static_cast<unsigned char>(input_[pos_]))) ++pos_;
  }

  bool match(char c) {
    skip_ws();
    if (pos_ < input_.size() && input_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  std::expected<double, std::string> parse_add_sub() {
    auto lhs = parse_mul_div();
    if (!lhs) return lhs;
    while (true) {
      skip_ws();
      if (match('+')) {
        auto rhs = parse_mul_div();
        if (!rhs) return rhs;
        *lhs += *rhs;
      } else if (match('-')) {
        auto rhs = parse_mul_div();
        if (!rhs) return rhs;
        *lhs -= *rhs;
      } else {
        break;
      }
      if (!std::isfinite(*lhs)) return std::unexpected("Arithmetic result out of range");
    }
    return lhs;
  }

  std::expected<double, std::string> parse_mul_div() {
    auto lhs = parse_unary();
    if (!lhs) return lhs;
    while (true) {
      skip_ws();
      if (match('*')) {
        auto rhs = parse_unary();
        if (!rhs) return rhs;
        *lhs *= *rhs;
      } else if (match('/')) {
        auto rhs = parse_unary();
        if (!rhs) return rhs;
        if (*rhs == 0.0) return std::unexpected("Division by zero");
        *lhs /= *rhs;
      } else if (match('%')) {
        auto rhs = parse_unary();
        if (!rhs) return rhs;
        if (*rhs == 0.0) return std::unexpected("Modulo by zero");
        *lhs = std::fmod(*lhs, *rhs);
      } else {
        break;
      }
      if (!std::isfinite(*lhs)) return std::unexpected("Arithmetic result out of range");
    }
    return lhs;
  }

  // Every recursive path (sign, exponent, group or function) passes here.
  std::expected<double, std::string> parse_unary() {
    if (depth_ >= calc_max_depth) return std::unexpected("Expression nested too deeply");
    ++depth_;
    auto result = parse_signed_power();
    --depth_;
    return result;
  }

  std::expected<double, std::string> parse_signed_power() {
    skip_ws();
    if (match('+')) return parse_unary();
    if (match('-')) {
      auto val = parse_unary();
      if (!val) return val;
      return -(*val);
    }
    return parse_power();
  }

  std::expected<double, std::string> parse_power() {
    auto base = parse_postfix();
    if (!base) return base;
    skip_ws();
    if (match('^')) {
      auto exp = parse_unary();
      if (!exp) return exp;
      const double res = std::pow(*base, *exp);
      if (!std::isfinite(res)) return std::unexpected("Power out of range");
      return res;
    }
    return base;
  }

  std::expected<double, std::string> parse_postfix() {
    auto val = parse_primary();
    if (!val) return val;
    while (match('!')) {
      if (*val < 0.0 || *val > 170.0 || std::floor(*val) != *val) {
        return std::unexpected("Factorial requires an integer between 0 and 170");
      }
      double fact = 1.0;
      const int n = static_cast<int>(*val);
      for (int i = 2; i <= n; ++i) fact *= static_cast<double>(i);
      *val = fact;
    }
    return val;
  }

  double to_radians(double x) const {
    return state_.angle_mode == AngleMode::degrees ? x * (std::numbers::pi / 180.0) : x;
  }

  double from_radians(double x) const {
    return state_.angle_mode == AngleMode::degrees ? x * (180.0 / std::numbers::pi) : x;
  }

  std::expected<double, std::string> call_function(std::string_view name, double arg) const {
    if (name == "sin") return std::sin(to_radians(arg));
    if (name == "cos") return std::cos(to_radians(arg));
    if (name == "tan") {
      const double rad = to_radians(arg);
      if (std::abs(std::cos(rad)) < 1e-15) return std::unexpected("Tangent undefined");
      return std::tan(rad);
    }
    if (name == "asin") {
      if (arg < -1.0 || arg > 1.0) return std::unexpected("asin domain error [-1, 1]");
      return from_radians(std::asin(arg));
    }
    if (name == "acos") {
      if (arg < -1.0 || arg > 1.0) return std::unexpected("acos domain error [-1, 1]");
      return from_radians(std::acos(arg));
    }
    if (name == "atan") return from_radians(std::atan(arg));
    if (name == "sinh") return std::sinh(arg);
    if (name == "cosh") return std::cosh(arg);
    if (name == "tanh") return std::tanh(arg);
    if (name == "ln") {
      if (arg <= 0.0) return std::unexpected("ln requires a positive value");
      return std::log(arg);
    }
    if (name == "log" || name == "log10") {
      if (arg <= 0.0) return std::unexpected("log requires a positive value");
      return std::log10(arg);
    }
    if (name == "log2") {
      if (arg <= 0.0) return std::unexpected("log2 requires a positive value");
      return std::log2(arg);
    }
    if (name == "sqrt") {
      if (arg < 0.0) return std::unexpected("sqrt requires a non-negative value");
      return std::sqrt(arg);
    }
    if (name == "cbrt") return std::cbrt(arg);
    if (name == "abs") return std::abs(arg);
    if (name == "exp") return std::exp(arg);
    if (name == "floor") return std::floor(arg);
    if (name == "ceil") return std::ceil(arg);
    return std::unexpected("Unknown function: " + std::string(name));
  }

  std::expected<double, std::string> parse_primary() {
    skip_ws();
    if (pos_ >= input_.size()) return std::unexpected("Unexpected end of expression");

    if (match('(')) {
      auto inner = parse_add_sub();
      if (!inner) return inner;
      if (!match(')')) return std::unexpected("Missing closing ')'");
      return inner;
    }

    const char c = input_[pos_];
    if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
      const std::size_t start = pos_;
      bool seen_dot = false;
      while (pos_ < input_.size()) {
        const char ch = input_[pos_];
        if (std::isdigit(static_cast<unsigned char>(ch))) {
          ++pos_;
        } else if (ch == '.' && !seen_dot) {
          seen_dot = true;
          ++pos_;
        } else {
          break;
        }
      }
      if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
        const std::size_t exp_pos = pos_;
        ++pos_;
        if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) ++pos_;
        if (pos_ >= input_.size() || !std::isdigit(static_cast<unsigned char>(input_[pos_]))) {
          pos_ = exp_pos;
        } else {
          while (pos_ < input_.size() && std::isdigit(static_cast<unsigned char>(input_[pos_]))) ++pos_;
        }
      }
      double value = 0.0;
      const auto res = std::from_chars(input_.data() + start, input_.data() + pos_, value);
      if (res.ec != std::errc{} || res.ptr != input_.data() + pos_)
        return std::unexpected("Invalid number");
      return value;
    }

    const auto identifier_char = [](char ch) {
      return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
    };
    if (identifier_char(c)) {
      const std::size_t start = pos_;
      while (pos_ < input_.size()) {
        const char ch = input_[pos_];
        if (!identifier_char(ch) && !(ch >= '0' && ch <= '9')) break;
        ++pos_;
      }
      if (pos_ - start > 32) return std::unexpected("Identifier too long");
      std::string ident(input_.substr(start, pos_ - start));
      std::ranges::transform(ident, ident.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
      });

      skip_ws();
      if (match('(')) {
        auto arg = parse_add_sub();
        if (!arg) return arg;
        if (!match(')')) return std::unexpected("Missing closing ')' after function argument");
        auto result = call_function(ident, *arg);
        if (result && !std::isfinite(*result)) return std::unexpected("Function result out of range");
        return result;
      }

      if (ident == "pi") return std::numbers::pi;
      if (ident == "e") return std::numbers::e;
      if (ident == "ans") return state_.ans;
      return std::unexpected("Unknown identifier: " + ident);
    }

    // UTF-8 constants: π (U+03C0)
    if (input_.substr(pos_).starts_with("\xcf\x80")) {
      pos_ += 2;
      return std::numbers::pi;
    }

    return unexpected_character();
  }
};

}  // namespace

std::expected<double, std::string> evaluate_expression(std::string_view expr, const CalcState& state) {
  if (expr.size() > calc_expression_bytes) return std::unexpected("Expression too long");
  return Parser(expr, state).parse();
}

std::string format_calc_number(double value) {
  if (!std::isfinite(value)) return "Error";
  if (value == 0.0) return "0";
  char buf[64]{};
  std::snprintf(buf, sizeof(buf), "%.12g", value);
  std::string out(buf);
  if (out == "-0") return "0";
  return out;
}

}  // namespace midnight
