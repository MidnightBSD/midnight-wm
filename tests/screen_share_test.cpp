// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "screen_share.hpp"
#include "display_text.hpp"

#include <cstdlib>
#include <iostream>

namespace {
void require(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::exit(1);
  }
}
}  // namespace

int main() {
  using namespace midnight;

  ScreenShareRegistry reg;
  require(reg.active_count() == 0 && !reg.has_remote_input(), "initial empty");

  // Reject invalid capability masks or zero window target
  require(!reg.begin_session("app", 0, false, 0).has_value(), "zero capabilities rejected");
  require(!reg.begin_session("app", 1u << 20, false, 0).has_value(), "unknown capability rejected");
  require(!reg.begin_session("app", share_cap_mask(ShareCapability::window_capture), true, 0).has_value(),
      "window zero XID rejected");

  bool monitor_revoked = false;
  const auto m_id = reg.begin_session(
      "obs\x1b[31m",
      share_cap_mask(ShareCapability::monitor_capture) | share_cap_mask(ShareCapability::pointer_input),
      false,
      0,
      [&](std::uint64_t) { monitor_revoked = true; });
  require(m_id.has_value() && reg.active_count() == 1 && reg.has_remote_input(), "monitor session created");
  require(reg.sessions()[0].app_id == sanitize_display_text("obs\x1b[31m") &&
      reg.sessions()[0].app_id.find('\x1b') == std::string::npos, "app_id sanitized");
  require(reg.allows_remote_input(*m_id), "remote input allowed while unlocked");

  // Lock screen suspends remote input; unlock restores it
  reg.set_locked(true);
  require(!reg.allows_remote_input(*m_id), "remote input blocked while locked");
  reg.set_locked(false);
  require(reg.allows_remote_input(*m_id), "remote input restored on unlock");

  bool window_revoked = false;
  const auto w_id = reg.begin_session(
      "firefox",
      share_cap_mask(ShareCapability::window_capture),
      true,
      0x1234,
      [&](std::uint64_t) { window_revoked = true; });
  require(w_id.has_value() && !reg.allows_remote_input(*w_id), "window-only share has no remote input");

  // Closing the shared window revokes its session
  reg.on_window_closed(0x9999);
  require(!window_revoked && reg.active_count() == 2, "unrelated window close keeps session");
  reg.on_window_closed(0x1234);
  require(window_revoked && reg.active_count() == 1, "shared window close revokes session");

  // Removing monitor 0 revokes monitor 0 share
  reg.on_monitors_changed({ShareMonitorSource{.index = 1, .name = "HDMI-1", .x = 1920, .y = 0, .width = 1920, .height = 1080, .primary = false}});
  require(monitor_revoked && reg.active_count() == 0, "monitor removal revokes session");

  // Session cap and stop_all()
  std::size_t revoked_count = 0;
  for (std::size_t i = 0; i < ScreenShareRegistry::max_sessions; ++i) {
    require(reg.begin_session("client", share_cap_mask(ShareCapability::monitor_capture), false, 0,
        [&](std::uint64_t) { ++revoked_count; }).has_value(), "within max_sessions");
  }
  require(!reg.begin_session("overflow", share_cap_mask(ShareCapability::monitor_capture), false, 0).has_value(),
      "cap enforced");
  reg.stop_all();
  require(reg.active_count() == 0 && revoked_count == ScreenShareRegistry::max_sessions, "stop_all revokes all");

  std::cout << "PASS: ScreenShareRegistry lifecycle, lock-screen policy, source revocation, and bounds\n";
  return 0;
}
