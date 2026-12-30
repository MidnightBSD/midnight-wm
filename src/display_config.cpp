// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "display_config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <sstream>

namespace midnight {
namespace {

bool parse_int(std::string_view sv, int& out) {
  if (sv.empty()) return false;
  const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), out);
  return res.ec == std::errc{} && res.ptr == sv.data() + sv.size();
}

bool parse_resolution(std::string_view tok, int& w, int& h) {
  const auto x_pos = tok.find('x');
  if (x_pos == std::string::npos || x_pos == 0 || x_pos + 1 >= tok.size()) return false;
  return parse_int(tok.substr(0, x_pos), w) && parse_int(tok.substr(x_pos + 1), h) && w > 0 && h > 0;
}

bool parse_geometry(std::string_view tok, int& w, int& h, int& x, int& y) {
  const auto p1 = tok.find('+');
  if (p1 == std::string::npos) return false;
  const auto p2 = tok.find('+', p1 + 1);
  if (p2 == std::string::npos) return false;
  return parse_resolution(tok.substr(0, p1), w, h) &&
         parse_int(tok.substr(p1 + 1, p2 - p1 - 1), x) &&
         parse_int(tok.substr(p2 + 1), y);
}

bool is_valid_rate_text(std::string_view rate) {
  if (rate.empty() || rate.size() > 16) return false;
  bool seen_dot = false;
  for (char c : rate) {
    if (std::isdigit(static_cast<unsigned char>(c))) continue;
    if (c == '.' && !seen_dot) { seen_dot = true; continue; }
    return false;
  }
  return true;
}

}  // namespace

bool is_valid_output_name(std::string_view name) {
  if (name.empty() || name.size() > 32) return false;
  return std::ranges::all_of(name, [](unsigned char c) {
    return std::isalnum(c) || c == '-' || c == '_' || c == '.';
  });
}

bool is_valid_rotation(std::string_view rotation) {
  return rotation == "normal" || rotation == "left" || rotation == "right" || rotation == "inverted";
}

std::vector<DisplayOutput> parse_xrandr_query(std::string_view output) {
  std::vector<DisplayOutput> outputs;
  std::istringstream iss{std::string(output)};
  std::string line;
  DisplayOutput* current_out = nullptr;

  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line.starts_with("Screen ")) {
      current_out = nullptr;
      continue;
    }

    if (!std::isspace(static_cast<unsigned char>(line.front()))) {
      std::istringstream fields(line);
      std::string name, state;
      if (!(fields >> name >> state)) {
        current_out = nullptr;
        continue;
      }
      if (state != "connected" && state != "disconnected") {
        current_out = nullptr;
        continue;
      }
      DisplayOutput out;
      out.name = name;
      out.connected = (state == "connected");
      std::string tok;
      while (fields >> tok) {
        if (tok == "primary") {
          out.primary = true;
        } else if (int w, h, x, y; parse_geometry(tok, w, h, x, y)) {
          out.active = true;
          out.width = w;
          out.height = h;
          out.x = x;
          out.y = y;
        } else if (tok.starts_with('(')) {
          break;
        } else if (is_valid_rotation(tok)) {
          out.rotation = tok;
        }
      }
      outputs.push_back(std::move(out));
      current_out = &outputs.back();
      continue;
    }

    if (!current_out || !current_out->connected) continue;
    std::istringstream mode_fields(line);
    std::string res_tok;
    if (!(mode_fields >> res_tok)) continue;
    int w = 0, h = 0;
    if (!parse_resolution(res_tok, w, h)) continue;

    DisplayMode mode;
    mode.width = w;
    mode.height = h;
    std::string rate_tok;
    while (mode_fields >> rate_tok) {
      bool is_cur = false;
      bool is_pref = false;
      while (!rate_tok.empty() && (rate_tok.back() == '*' || rate_tok.back() == '+')) {
        if (rate_tok.back() == '*') is_cur = true;
        if (rate_tok.back() == '+') is_pref = true;
        rate_tok.pop_back();
      }
      if (!is_valid_rate_text(rate_tok)) continue;
      if (is_cur) mode.current = true;
      mode.rates.push_back(DisplayRefreshRate{rate_tok, is_cur, is_pref});
    }
    if (!mode.rates.empty()) current_out->modes.push_back(std::move(mode));
  }
  return outputs;
}

std::expected<std::vector<std::string>, std::string> build_xrandr_args(const DisplayApplyRequest& req) {
  if (!is_valid_output_name(req.output)) return std::unexpected("Invalid display output name");
  std::vector<std::string> args{"--output", req.output};
  if (!req.enabled) {
    args.emplace_back("--off");
    return args;
  }
  if (!req.mode.empty()) {
    int w = 0, h = 0;
    if (!parse_resolution(req.mode, w, h)) return std::unexpected("Invalid resolution");
    args.emplace_back("--mode");
    args.push_back(req.mode);
  } else {
    args.emplace_back("--auto");
  }
  if (!req.rate.empty()) {
    if (!is_valid_rate_text(req.rate)) return std::unexpected("Invalid refresh rate");
    args.emplace_back("--rate");
    args.push_back(req.rate);
  }
  if (!is_valid_rotation(req.rotation)) return std::unexpected("Invalid rotation");
  args.emplace_back("--rotate");
  args.push_back(req.rotation);
  if (req.primary) args.emplace_back("--primary");
  if (req.set_position) {
    args.emplace_back("--pos");
    args.push_back(std::to_string(req.x) + "x" + std::to_string(req.y));
  }
  return args;
}

}  // namespace midnight
