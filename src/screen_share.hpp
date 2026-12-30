// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace midnight {

struct ShareMonitorSource {
  std::uint32_t index{};
  std::string name;
  int x{}, y{}, width{}, height{};
  bool primary{};
  bool operator==(const ShareMonitorSource&) const = default;
};

struct ShareWindowSource {
  std::uint64_t id{};
  std::string title;
  std::string app_id;
  int x{}, y{}, width{}, height{};
  std::uint32_t desktop{};
  bool visible{};
  bool operator==(const ShareWindowSource&) const = default;
};

enum class ShareCapability : std::uint32_t {
  none = 0,
  monitor_capture = 1 << 0,
  window_capture = 1 << 1,
  pointer_input = 1 << 2,
  keyboard_input = 1 << 3,
};

inline constexpr std::uint32_t share_cap_mask(ShareCapability c) {
  return static_cast<std::uint32_t>(c);
}

struct ShareSession {
  std::uint64_t id{};
  std::string app_id;
  std::uint32_t capabilities{};
  bool is_window{};
  std::uint64_t target_id{};
  bool suspended{};
};

// Display-independent registry for active screen sharing and remote input
// sessions. Tracks source lifetimes, lock-screen suspension, and local stop
// revocation without depending on X11 or PipeWire directly.
class ScreenShareRegistry {
 public:
  static constexpr std::size_t max_sessions = 16;
  using RevokeCallback = std::function<void(std::uint64_t session_id)>;

  std::optional<std::uint64_t> begin_session(
      std::string_view app_id,
      std::uint32_t capabilities,
      bool is_window,
      std::uint64_t target_id,
      RevokeCallback on_revoke = {});

  bool stop_session(std::uint64_t id);
  void stop_all();

  void set_locked(bool locked);
  [[nodiscard]] bool locked() const { return locked_; }

  void on_window_closed(std::uint64_t window_id);
  void on_monitors_changed(const std::vector<ShareMonitorSource>& monitors);

  [[nodiscard]] bool allows_remote_input(std::uint64_t id) const;
  [[nodiscard]] bool has_remote_input() const;
  [[nodiscard]] std::size_t active_count() const { return sessions_.size(); }
  [[nodiscard]] std::vector<ShareSession> sessions() const;

 private:
  struct Entry {
    ShareSession session;
    RevokeCallback on_revoke;
  };
  std::vector<Entry> sessions_;
  std::uint64_t next_id_{1};
  bool locked_{false};
};

}  // namespace midnight
