// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "display_config.hpp"

#include <filesystem>
#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
}  // namespace

int main() {
  const char* sample =
      "Screen 0: minimum 320 x 200, current 2256 x 1504, maximum 16384 x 16384\n"
      "eDP-1 connected primary 2256x1504+0+0 (normal left inverted right x axis y axis) 285mm x 190mm\n"
      "   2256x1504     60.00*+  48.00  \n"
      "   1920x1080     60.01    59.97  \n"
      "HDMI-1 disconnected (normal left inverted right x axis y axis)\n"
      "DP-1 connected 1920x1080+2256+0 left (normal left inverted right x axis y axis) 527mm x 296mm\n"
      "   1920x1080     60.00*+  75.00  \n";

  const auto outputs = parse_xrandr_query(sample);
  if (!check(outputs.size() == 3, "parsed 3 outputs")) return 1;
  if (!check(outputs[0].name == "eDP-1" && outputs[0].connected && outputs[0].primary &&
             outputs[0].active && outputs[0].width == 2256 && outputs[0].height == 1504 &&
             outputs[0].modes.size() == 2, "eDP-1 metadata")) return 1;
  if (!check(outputs[0].modes[0].current && outputs[0].modes[0].rates.size() == 2 &&
             outputs[0].modes[0].rates[0].text == "60.00" &&
             outputs[0].modes[0].rates[0].current && outputs[0].modes[0].rates[0].preferred,
             "eDP-1 current/preferred rate")) return 1;
  if (!check(!outputs[1].connected && outputs[1].modes.empty(), "HDMI-1 disconnected")) return 1;
  if (!check(outputs[2].connected && outputs[2].x == 2256 && outputs[2].y == 0 &&
             outputs[2].rotation == "left", "DP-1 offset and rotation")) return 1;

  const auto args = build_xrandr_args(DisplayApplyRequest{
      .output = "eDP-1",
      .enabled = true,
      .primary = true,
      .mode = "1920x1080",
      .rate = "60.01",
      .rotation = "normal",
      .x = 0,
      .y = 0,
      .set_position = true,
  });
  if (!check(args.has_value() && args->size() == 11, "build xrandr args")) return 1;
  if (!check(!build_xrandr_args({.output = "bad;name"}).has_value(), "reject bad output name")) return 1;
  if (!check(!build_xrandr_args({.output = "eDP-1", .mode = "1920xbad"}).has_value(), "reject bad mode")) return 1;
  if (!check(!build_xrandr_args({.output = "eDP-1", .rotation = "upsidedown"}).has_value(), "reject bad rotation")) return 1;

  const auto tmp_ini = std::filesystem::temp_directory_path() / "midnight_displays_test.ini";
  std::error_code ec;
  std::filesystem::remove(tmp_ini, ec);
  if (!check(save_display_setting(DisplayApplyRequest{
      .output = "eDP-1",
      .enabled = true,
      .primary = true,
      .mode = "1920x1080",
      .rate = "60.01",
      .rotation = "normal",
      .x = 0,
      .y = 0,
      .set_position = true,
  }, tmp_ini).has_value(), "save display ini")) return 1;
  auto loaded = load_saved_displays(tmp_ini);
  if (!check(loaded && loaded->size() == 1 && (*loaded)[0].mode == "1920x1080" &&
             (*loaded)[0].rate == "60.01" && (*loaded)[0].primary, "load display ini")) return 1;
  std::filesystem::remove(tmp_ini, ec);

  return 0;
}
