// Copyright (c) 2026 Lucas Holt. All rights reserved.
#pragma once
#include "config.hpp"
#include "screen_share.hpp"
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <xcb/xcb.h>

namespace midnight {
// Optional session services. Dispatch the default GLib context and tick from
// the main loop. Neither service replaces an existing bus name owner.
class DesktopServices {
 public:
  struct ShareSourceQuery {
    std::vector<ShareMonitorSource> monitors;
    std::vector<ShareWindowSource> windows;
  };
  using ShareSourceProvider = std::function<ShareSourceQuery()>;

  DesktopServices(xcb_connection_t* connection, const ThemeConfig& theme);
  ~DesktopServices();
  DesktopServices(const DesktopServices&) = delete;
  DesktopServices& operator=(const DesktopServices&) = delete;
  void set_screen_share(ScreenShareRegistry* registry, ShareSourceProvider provider, std::string consent_program);
  bool initialize();
  void refresh(const ThemeConfig& theme);
  void tick();
  [[nodiscard]] std::size_t inhibitor_count() const;
  [[nodiscard]] bool screen_locked() const;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
