// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include "screen_share.hpp"

#include <gio/gio.h>
#include <xcb/xcb.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace midnight {

struct PortalSources {
  std::vector<ShareMonitorSource> monitors;
  std::vector<ShareWindowSource> windows;
};

// Implements org.freedesktop.impl.portal.ScreenCast and
// org.freedesktop.impl.portal.RemoteDesktop on X11 using PipeWire and XTEST.
class PortalMediaBackend {
 public:
  using SourceProvider = std::function<PortalSources()>;

  PortalMediaBackend(GDBusConnection* bus,
                     xcb_connection_t* xcb,
                     ScreenShareRegistry* registry,
                     SourceProvider sources,
                     std::string consent_program);
  ~PortalMediaBackend();

  PortalMediaBackend(const PortalMediaBackend&) = delete;
  PortalMediaBackend& operator=(const PortalMediaBackend&) = delete;

  bool register_objects();
  void unregister_objects();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace midnight
