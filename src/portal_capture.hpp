// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <xcb/xcb.h>

#include <cstdint>
#include <memory>

namespace midnight {

// Captures an X11 monitor rectangle or window into a PipeWire video stream on
// a dedicated PipeWire thread loop, and opens a client-facing PipeWire remote FD.
class PortalCaptureStream {
 public:
  PortalCaptureStream(bool is_window, std::uint64_t target_id,
                      int x, int y, int width, int height);
  ~PortalCaptureStream();

  PortalCaptureStream(const PortalCaptureStream&) = delete;
  PortalCaptureStream& operator=(const PortalCaptureStream&) = delete;

  bool start();
  void stop();
  [[nodiscard]] std::uint32_t node_id() const;
  [[nodiscard]] int steal_remote_fd();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// XTEST input injection helpers; callers must verify ScreenShareRegistry authorization
// and lock state before calling.
void xtest_pointer_motion(xcb_connection_t* xcb, int root_x, int root_y, bool absolute);
void xtest_pointer_button(xcb_connection_t* xcb, std::uint8_t button, bool pressed);
void xtest_key(xcb_connection_t* xcb, std::uint8_t keycode, bool pressed);

}  // namespace midnight
