// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace midnight {

struct DisplayRefreshRate {
  std::string text;
  bool current{false};
  bool preferred{false};
  bool operator==(const DisplayRefreshRate&) const = default;
};

struct DisplayMode {
  int width{};
  int height{};
  std::vector<DisplayRefreshRate> rates;
  bool current{false};
  std::string resolution() const { return std::to_string(width) + "x" + std::to_string(height); }
  bool operator==(const DisplayMode&) const = default;
};

struct DisplayOutput {
  std::string name;
  bool connected{false};
  bool active{false};
  bool primary{false};
  int x{};
  int y{};
  int width{};
  int height{};
  std::string rotation{"normal"};
  std::vector<DisplayMode> modes;
  bool operator==(const DisplayOutput&) const = default;
};

struct DisplayApplyRequest {
  std::string output;
  bool enabled{true};
  bool primary{false};
  std::string mode;
  std::string rate;
  std::string rotation{"normal"};
  int x{};
  int y{};
  bool set_position{false};
};

bool is_valid_output_name(std::string_view name);
bool is_valid_rotation(std::string_view rotation);
std::vector<DisplayOutput> parse_xrandr_query(std::string_view output);
std::expected<std::vector<std::string>, std::string> build_xrandr_args(const DisplayApplyRequest& req);

std::filesystem::path default_displays_config_path();
std::expected<std::vector<DisplayApplyRequest>, std::string> load_saved_displays(
    const std::filesystem::path& path = default_displays_config_path());
std::expected<void, std::string> save_display_setting(
    const DisplayApplyRequest& req,
    const std::filesystem::path& path = default_displays_config_path());
void apply_saved_displays(const std::filesystem::path& path = default_displays_config_path());

}  // namespace midnight
