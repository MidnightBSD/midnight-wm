// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "screen_share.hpp"
#include "display_text.hpp"

#include <algorithm>
#include <utility>

namespace midnight {

std::optional<std::uint64_t> ScreenShareRegistry::begin_session(
    std::string_view app_id,
    std::uint32_t capabilities,
    bool is_window,
    std::uint64_t target_id,
    RevokeCallback on_revoke) {
  constexpr std::uint32_t valid_mask =
      share_cap_mask(ShareCapability::monitor_capture) |
      share_cap_mask(ShareCapability::window_capture) |
      share_cap_mask(ShareCapability::pointer_input) |
      share_cap_mask(ShareCapability::keyboard_input);

  if (sessions_.size() >= max_sessions) return std::nullopt;
  if ((capabilities & valid_mask) == 0 || (capabilities & ~valid_mask) != 0) return std::nullopt;
  if (is_window && target_id == 0) return std::nullopt;

  auto clean_app = sanitize_display_text(app_id);
  if (clean_app.empty()) clean_app = "Application";

  const std::uint64_t id = next_id_++;
  ShareSession session{
      .id = id,
      .app_id = std::move(clean_app),
      .capabilities = capabilities,
      .is_window = is_window,
      .target_id = target_id,
      .suspended = locked_,
  };
  sessions_.push_back(Entry{std::move(session), std::move(on_revoke)});
  return id;
}

bool ScreenShareRegistry::stop_session(std::uint64_t id) {
  const auto it = std::ranges::find_if(sessions_, [id](const Entry& e) { return e.session.id == id; });
  if (it == sessions_.end()) return false;
  auto cb = std::move(it->on_revoke);
  sessions_.erase(it);
  if (cb) cb(id);
  return true;
}

void ScreenShareRegistry::stop_all() {
  auto existing = std::move(sessions_);
  sessions_.clear();
  for (auto& entry : existing) {
    if (entry.on_revoke) entry.on_revoke(entry.session.id);
  }
}

void ScreenShareRegistry::set_locked(bool locked) {
  locked_ = locked;
  for (auto& entry : sessions_) entry.session.suspended = locked_;
}

void ScreenShareRegistry::on_window_closed(std::uint64_t window_id) {
  if (window_id == 0) return;
  std::vector<Entry> revoked;
  std::erase_if(sessions_, [&](Entry& entry) {
    if (entry.session.is_window && entry.session.target_id == window_id) {
      revoked.push_back(std::move(entry));
      return true;
    }
    return false;
  });
  for (auto& entry : revoked) {
    if (entry.on_revoke) entry.on_revoke(entry.session.id);
  }
}

void ScreenShareRegistry::on_monitors_changed(const std::vector<ShareMonitorSource>& monitors) {
  std::vector<Entry> revoked;
  std::erase_if(sessions_, [&](Entry& entry) {
    if (entry.session.is_window) return false;
    const bool still_present = std::ranges::any_of(monitors, [&](const ShareMonitorSource& m) {
      return m.index == entry.session.target_id;
    });
    if (!still_present) {
      revoked.push_back(std::move(entry));
      return true;
    }
    return false;
  });
  for (auto& entry : revoked) {
    if (entry.on_revoke) entry.on_revoke(entry.session.id);
  }
}

bool ScreenShareRegistry::allows_remote_input(std::uint64_t id) const {
  if (locked_) return false;
  constexpr std::uint32_t input_mask =
      share_cap_mask(ShareCapability::pointer_input) |
      share_cap_mask(ShareCapability::keyboard_input);
  for (const auto& entry : sessions_) {
    if (entry.session.id == id)
      return !entry.session.suspended && (entry.session.capabilities & input_mask) != 0;
  }
  return false;
}

bool ScreenShareRegistry::has_remote_input() const {
  constexpr std::uint32_t input_mask =
      share_cap_mask(ShareCapability::pointer_input) |
      share_cap_mask(ShareCapability::keyboard_input);
  return std::ranges::any_of(sessions_, [&](const Entry& entry) {
    return (entry.session.capabilities & input_mask) != 0;
  });
}

std::vector<ShareSession> ScreenShareRegistry::sessions() const {
  std::vector<ShareSession> out;
  out.reserve(sessions_.size());
  for (const auto& entry : sessions_) out.push_back(entry.session);
  return out;
}

}  // namespace midnight
