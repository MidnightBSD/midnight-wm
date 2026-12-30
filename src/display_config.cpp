// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "display_config.hpp"

#include <gio/gio.h>
#include <glib.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <memory>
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

std::filesystem::path default_displays_config_path() {
  return std::filesystem::path(g_get_user_config_dir()) / "midnight-wm" / "displays.ini";
}

std::expected<std::vector<DisplayApplyRequest>, std::string> load_saved_displays(
    const std::filesystem::path& path) {
  std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> kf(g_key_file_new(), g_key_file_free);
  GError* err = nullptr;
  if (!g_key_file_load_from_file(kf.get(), path.c_str(), G_KEY_FILE_NONE, &err)) {
    if (g_error_matches(err, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
      g_error_free(err);
      return {};
    }
    std::string msg = err ? err->message : "Cannot read displays.ini";
    g_clear_error(&err);
    return std::unexpected(msg);
  }

  gsize n_groups = 0;
  gchar** groups = g_key_file_get_groups(kf.get(), &n_groups);
  std::vector<DisplayApplyRequest> result;
  for (gsize i = 0; i < n_groups; ++i) {
    const std::string output = groups[i];
    if (!is_valid_output_name(output)) continue;
    DisplayApplyRequest req;
    req.output = output;
    if (g_key_file_has_key(kf.get(), groups[i], "enabled", nullptr))
      req.enabled = g_key_file_get_boolean(kf.get(), groups[i], "enabled", nullptr);
    if (g_key_file_has_key(kf.get(), groups[i], "primary", nullptr))
      req.primary = g_key_file_get_boolean(kf.get(), groups[i], "primary", nullptr);
    if (gchar* m = g_key_file_get_string(kf.get(), groups[i], "mode", nullptr)) {
      req.mode = m;
      g_free(m);
    }
    if (gchar* r = g_key_file_get_string(kf.get(), groups[i], "rate", nullptr)) {
      req.rate = r;
      g_free(r);
    }
    if (gchar* rot = g_key_file_get_string(kf.get(), groups[i], "rotation", nullptr)) {
      if (is_valid_rotation(rot)) req.rotation = rot;
      g_free(rot);
    }
    if (g_key_file_has_key(kf.get(), groups[i], "x", nullptr) &&
        g_key_file_has_key(kf.get(), groups[i], "y", nullptr)) {
      req.x = g_key_file_get_integer(kf.get(), groups[i], "x", nullptr);
      req.y = g_key_file_get_integer(kf.get(), groups[i], "y", nullptr);
      req.set_position = true;
    }
    result.push_back(std::move(req));
  }
  g_strfreev(groups);
  return result;
}

std::expected<void, std::string> save_display_setting(
    const DisplayApplyRequest& req, const std::filesystem::path& path) {
  if (!is_valid_output_name(req.output)) return std::unexpected("Invalid display output name");
  std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> kf(g_key_file_new(), g_key_file_free);
  (void)g_key_file_load_from_file(kf.get(), path.c_str(), G_KEY_FILE_KEEP_COMMENTS, nullptr);

  const char* grp = req.output.c_str();
  g_key_file_set_boolean(kf.get(), grp, "enabled", req.enabled);
  g_key_file_set_boolean(kf.get(), grp, "primary", req.primary);
  if (!req.mode.empty()) g_key_file_set_string(kf.get(), grp, "mode", req.mode.c_str());
  if (!req.rate.empty()) g_key_file_set_string(kf.get(), grp, "rate", req.rate.c_str());
  g_key_file_set_string(kf.get(), grp, "rotation", req.rotation.c_str());
  if (req.set_position) {
    g_key_file_set_integer(kf.get(), grp, "x", req.x);
    g_key_file_set_integer(kf.get(), grp, "y", req.y);
  }

  if (g_mkdir_with_parents(path.parent_path().c_str(), 0700) != 0)
    return std::unexpected("Cannot create config directory");
  gsize len = 0;
  gchar* data = g_key_file_to_data(kf.get(), &len, nullptr);
  GError* err = nullptr;
  const gboolean ok = g_file_set_contents_full(path.c_str(), data, static_cast<gssize>(len),
      static_cast<GFileSetContentsFlags>(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE),
      0600, &err);
  g_free(data);
  if (!ok) {
    std::string msg = err ? err->message : "Cannot save displays.ini";
    g_clear_error(&err);
    return std::unexpected(msg);
  }
  return {};
}

void apply_saved_displays(const std::filesystem::path& path) {
  auto saved = load_saved_displays(path);
  if (!saved || saved->empty()) return;

  gchar* xrandr_bin = g_find_program_in_path("xrandr");
  if (!xrandr_bin) return;

  gchar* query_out = nullptr;
  const gchar* q_argv[] = {xrandr_bin, "--query", nullptr};
  gint exit_status = 0;
  if (!g_spawn_sync(nullptr, const_cast<gchar**>(q_argv), nullptr,
          static_cast<GSpawnFlags>(G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr,
          &query_out, nullptr, &exit_status, nullptr) || exit_status != 0 || !query_out) {
    g_free(query_out);
    g_free(xrandr_bin);
    return;
  }
  const auto connected_outputs = parse_xrandr_query(query_out);
  g_free(query_out);

  for (const auto& req : *saved) {
    const bool is_connected = std::ranges::any_of(connected_outputs, [&](const DisplayOutput& o) {
      return o.connected && o.name == req.output;
    });
    if (!is_connected) continue;
    auto args = build_xrandr_args(req);
    if (!args) continue;
    std::vector<gchar*> argv;
    argv.reserve(args->size() + 2);
    argv.push_back(xrandr_bin);
    for (const auto& a : *args) argv.push_back(const_cast<gchar*>(a.c_str()));
    argv.push_back(nullptr);
    (void)g_spawn_sync(nullptr, argv.data(), nullptr,
        static_cast<GSpawnFlags>(G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
  }
  g_free(xrandr_bin);
}

}  // namespace midnight
