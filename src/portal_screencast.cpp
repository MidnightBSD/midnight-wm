// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "portal_screencast.hpp"
#include "portal_capture.hpp"

#include <gio/gunixfdlist.h>
#include <xcb/xcb_keysyms.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace midnight {
namespace {

constexpr auto kPortalPath = "/org/freedesktop/portal/desktop";
constexpr auto kScreenCastIface = "org.freedesktop.impl.portal.ScreenCast";
constexpr auto kRemoteDesktopIface = "org.freedesktop.impl.portal.RemoteDesktop";
constexpr auto kSessionIface = "org.freedesktop.impl.portal.Session";

constexpr std::uint32_t kSourceMonitor = 1;
constexpr std::uint32_t kSourceWindow = 2;
constexpr std::uint32_t kDeviceKeyboard = 1;
constexpr std::uint32_t kDevicePointer = 2;

constexpr auto kPortalXml = R"xml(<node>
<interface name="org.freedesktop.impl.portal.ScreenCast">
  <property name="version" type="u" access="read"/>
  <property name="AvailableSourceTypes" type="u" access="read"/>
  <property name="AvailableCursorModes" type="u" access="read"/>
  <method name="CreateSession">
    <arg type="o" direction="in"/>
    <arg type="o" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="out"/>
    <arg type="a{sv}" direction="out"/>
  </method>
  <method name="SelectSources">
    <arg type="o" direction="in"/>
    <arg type="o" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="out"/>
    <arg type="a{sv}" direction="out"/>
  </method>
  <method name="Start">
    <arg type="o" direction="in"/>
    <arg type="o" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="out"/>
    <arg type="a{sv}" direction="out"/>
  </method>
  <method name="OpenPipeWireRemote">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="h" direction="out"/>
  </method>
</interface>
<interface name="org.freedesktop.impl.portal.RemoteDesktop">
  <property name="version" type="u" access="read"/>
  <property name="AvailableDeviceTypes" type="u" access="read"/>
  <method name="CreateSession">
    <arg type="o" direction="in"/>
    <arg type="o" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="out"/>
    <arg type="a{sv}" direction="out"/>
  </method>
  <method name="SelectDevices">
    <arg type="o" direction="in"/>
    <arg type="o" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="out"/>
    <arg type="a{sv}" direction="out"/>
  </method>
  <method name="Start">
    <arg type="o" direction="in"/>
    <arg type="o" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="s" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="out"/>
    <arg type="a{sv}" direction="out"/>
  </method>
  <method name="NotifyPointerMotion">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="d" direction="in"/>
    <arg type="d" direction="in"/>
  </method>
  <method name="NotifyPointerMotionAbsolute">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="in"/>
    <arg type="d" direction="in"/>
    <arg type="d" direction="in"/>
  </method>
  <method name="NotifyPointerButton">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="i" direction="in"/>
    <arg type="u" direction="in"/>
  </method>
  <method name="NotifyPointerAxis">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="d" direction="in"/>
    <arg type="d" direction="in"/>
  </method>
  <method name="NotifyPointerAxisDiscrete">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="u" direction="in"/>
    <arg type="i" direction="in"/>
  </method>
  <method name="NotifyKeyboardKeycode">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="i" direction="in"/>
    <arg type="u" direction="in"/>
  </method>
  <method name="NotifyKeyboardKeysym">
    <arg type="o" direction="in"/>
    <arg type="a{sv}" direction="in"/>
    <arg type="i" direction="in"/>
    <arg type="u" direction="in"/>
  </method>
</interface>
<interface name="org.freedesktop.impl.portal.Session">
  <property name="version" type="u" access="read"/>
  <method name="Close"/>
  <signal name="Closed"/>
</interface>
</node>)xml";

std::uint8_t map_evdev_button(std::int32_t button) {
  switch (button) {
    case 0x110: return 1;  // BTN_LEFT
    case 0x112: return 2;  // BTN_MIDDLE
    case 0x111: return 3;  // BTN_RIGHT
    default: return 0;
  }
}

void reply_empty_portal(GDBusMethodInvocation* invocation, std::uint32_t code) {
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
  g_dbus_method_invocation_return_value(invocation, g_variant_new("(ua{sv})", code, &b));
}

}  // namespace

struct PortalMediaBackend::Impl {
  GDBusConnection* bus{};
  xcb_connection_t* xcb{};
  ScreenShareRegistry* registry{};
  SourceProvider sources;
  std::string consent_program;
  GDBusNodeInfo* node_info{};
  guint sc_reg{};
  guint rd_reg{};
  guint name_watch{};

  struct SessionState {
    std::string handle;
    std::string sender;
    std::string app_id;
    std::uint32_t requested_sources{kSourceMonitor | kSourceWindow};
    std::uint32_t requested_devices{0};
    bool is_remote_desktop{false};
    guint session_reg{};
    std::optional<std::uint64_t> registry_id;
    std::unique_ptr<PortalCaptureStream> capture;
    int stream_x{}, stream_y{}, stream_w{}, stream_h{};
    std::uint32_t node_id{};
  };
  std::map<std::string, std::shared_ptr<SessionState>> sessions;

  Impl(GDBusConnection* b, xcb_connection_t* x, ScreenShareRegistry* reg,
       SourceProvider src, std::string consent)
      : bus(b),
        xcb(x),
        registry(reg),
        sources(std::move(src)),
        consent_program(std::move(consent)) {}

  ~Impl() { unregister_objects(); }

  void close_session(const std::string& handle, bool emit_closed) {
    auto it = sessions.find(handle);
    if (it == sessions.end()) return;
    auto st = std::move(it->second);
    sessions.erase(it);

    if (st->registry_id && registry) {
      const auto rid = *st->registry_id;
      st->registry_id.reset();
      registry->stop_session(rid);
    }
    if (st->capture) st->capture->stop();
    if (emit_closed && bus && st->session_reg) {
      g_dbus_connection_emit_signal(bus, st->sender.c_str(), handle.c_str(),
          kSessionIface, "Closed", nullptr, nullptr);
    }
    if (bus && st->session_reg) {
      g_dbus_connection_unregister_object(bus, st->session_reg);
      st->session_reg = 0;
    }
  }

  void register_session_object(const std::shared_ptr<SessionState>& st) {
    static const GDBusInterfaceVTable sess_vtable = {
        [](GDBusConnection*, const gchar*, const gchar* obj_path, const gchar*,
           const gchar* method, GVariant*, GDBusMethodInvocation* invocation, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          if (std::string_view(method) == "Close") {
            self->close_session(obj_path, false);
            g_dbus_method_invocation_return_value(invocation, nullptr);
          } else {
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
          }
        },
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*,
           const gchar* prop, GError**, gpointer) -> GVariant* {
          if (std::string_view(prop) == "version") return g_variant_new_uint32(1);
          return nullptr;
        },
        nullptr,
        {nullptr},
    };
    st->session_reg = g_dbus_connection_register_object(
        bus, st->handle.c_str(), node_info->interfaces[2], &sess_vtable, this, nullptr, nullptr);
  }

  void handle_create_session(GDBusMethodInvocation* invocation, GVariant* params, bool remote_desktop) {
    const char *req_h{}, *sess_h{}, *app_id{};
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&o&s@a{sv})", &req_h, &sess_h, &app_id, &opts);
    if (opts) g_variant_unref(opts);

    if (sessions.size() >= ScreenShareRegistry::max_sessions || sessions.contains(sess_h)) {
      reply_empty_portal(invocation, 2);
      return;
    }
    auto st = std::make_shared<SessionState>();
    st->handle = sess_h;
    if (const char* sender = g_dbus_method_invocation_get_sender(invocation)) st->sender = sender;
    st->app_id = app_id;
    st->is_remote_desktop = remote_desktop;
    register_session_object(st);
    sessions.emplace(st->handle, st);
    reply_empty_portal(invocation, 0);
  }

  void handle_select_sources(GDBusMethodInvocation* invocation, GVariant* params) {
    const char *req_h{}, *sess_h{}, *app_id{};
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&o&s@a{sv})", &req_h, &sess_h, &app_id, &opts);
    auto it = sessions.find(sess_h);
    if (it == sessions.end()) {
      if (opts) g_variant_unref(opts);
      reply_empty_portal(invocation, 2);
      return;
    }
    std::uint32_t types = kSourceMonitor | kSourceWindow;
    if (opts) {
      g_variant_lookup(opts, "types", "u", &types);
      g_variant_unref(opts);
    }
    it->second->requested_sources = types & (kSourceMonitor | kSourceWindow);
    if (it->second->requested_sources == 0) it->second->requested_sources = kSourceMonitor;
    reply_empty_portal(invocation, 0);
  }

  void handle_select_devices(GDBusMethodInvocation* invocation, GVariant* params) {
    const char *req_h{}, *sess_h{}, *app_id{};
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&o&s@a{sv})", &req_h, &sess_h, &app_id, &opts);
    auto it = sessions.find(sess_h);
    if (it == sessions.end()) {
      if (opts) g_variant_unref(opts);
      reply_empty_portal(invocation, 2);
      return;
    }
    std::uint32_t types = kDeviceKeyboard | kDevicePointer;
    if (opts) {
      g_variant_lookup(opts, "types", "u", &types);
      g_variant_unref(opts);
    }
    it->second->requested_devices = types & (kDeviceKeyboard | kDevicePointer);
    reply_empty_portal(invocation, 0);
  }

  void finish_start(GDBusMethodInvocation* invocation,
                    const std::shared_ptr<SessionState>& st,
                    const PortalSources& avail,
                    const std::string& choice) {
    bool is_win = false;
    std::uint64_t target_id = 0;
    int sx = 0, sy = 0, sw = 0, sh = 0;

    if (choice.starts_with("monitor:")) {
      const auto idx = static_cast<std::uint32_t>(std::strtoul(choice.c_str() + 8, nullptr, 10));
      const auto mit = std::ranges::find_if(avail.monitors, [idx](const auto& m) { return m.index == idx; });
      if (mit == avail.monitors.end()) {
        reply_empty_portal(invocation, 2);
        return;
      }
      is_win = false;
      target_id = mit->index;
      sx = mit->x;
      sy = mit->y;
      sw = mit->width;
      sh = mit->height;
    } else if (choice.starts_with("window:")) {
      const auto wid = std::strtoull(choice.c_str() + 7, nullptr, 10);
      const auto wit = std::ranges::find_if(avail.windows, [wid](const auto& w) { return w.id == wid; });
      if (wit == avail.windows.end()) {
        reply_empty_portal(invocation, 2);
        return;
      }
      is_win = true;
      target_id = wit->id;
      sx = wit->x;
      sy = wit->y;
      sw = wit->width;
      sh = wit->height;
    } else {
      reply_empty_portal(invocation, 1);
      return;
    }

    std::uint32_t caps = share_cap_mask(is_win ? ShareCapability::window_capture : ShareCapability::monitor_capture);
    if (st->is_remote_desktop) {
      if (st->requested_devices & kDevicePointer) caps |= share_cap_mask(ShareCapability::pointer_input);
      if (st->requested_devices & kDeviceKeyboard) caps |= share_cap_mask(ShareCapability::keyboard_input);
    }

    auto capture = std::make_unique<PortalCaptureStream>(is_win, target_id, sx, sy, sw, sh);
    if (!capture->start()) {
      reply_empty_portal(invocation, 2);
      return;
    }
    const std::uint32_t nid = capture->node_id();
    const std::string handle = st->handle;
    auto reg_id = registry->begin_session(
        st->app_id, caps, is_win, target_id,
        [this, handle](std::uint64_t) {
          auto it = sessions.find(handle);
          if (it != sessions.end()) {
            it->second->registry_id.reset();
            close_session(handle, true);
          }
        });
    if (!reg_id) {
      capture->stop();
      reply_empty_portal(invocation, 2);
      return;
    }

    st->capture = std::move(capture);
    st->registry_id = *reg_id;
    st->node_id = nid;
    st->stream_x = sx;
    st->stream_y = sy;
    st->stream_w = sw;
    st->stream_h = sh;

    GVariantBuilder results;
    g_variant_builder_init(&results, G_VARIANT_TYPE("a{sv}"));
    GVariantBuilder streams;
    g_variant_builder_init(&streams, G_VARIANT_TYPE("a(ua{sv})"));
    GVariantBuilder props;
    g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&props, "{sv}", "position", g_variant_new("(ii)", sx, sy));
    g_variant_builder_add(&props, "{sv}", "size", g_variant_new("(ii)", sw, sh));
    g_variant_builder_add(&props, "{sv}", "source_type",
        g_variant_new_uint32(is_win ? kSourceWindow : kSourceMonitor));
    g_variant_builder_add(&streams, "(ua{sv})", nid, &props);
    g_variant_builder_add(&results, "{sv}", "streams", g_variant_builder_end(&streams));
    if (st->is_remote_desktop) {
      g_variant_builder_add(&results, "{sv}", "devices", g_variant_new_uint32(st->requested_devices));
    }
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(ua{sv})", 0u, &results));
  }

  void handle_start(GDBusMethodInvocation* invocation, GVariant* params) {
    const char *req_h{}, *sess_h{}, *app_id{}, *parent_win{};
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&o&s&s@a{sv})", &req_h, &sess_h, &app_id, &parent_win, &opts);
    if (opts) g_variant_unref(opts);

    auto it = sessions.find(sess_h);
    if (it == sessions.end() || !sources || !registry || consent_program.empty()) {
      reply_empty_portal(invocation, 2);
      return;
    }
    auto st = it->second;
    const PortalSources avail = sources();

    std::ostringstream input;
    std::string cap_desc = st->is_remote_desktop ? "screen sharing and remote input" : "screen sharing";
    input << "A\t" << st->app_id << "\t" << cap_desc << "\n";
    if (st->requested_sources & kSourceMonitor) {
      for (const auto& m : avail.monitors) {
        input << "M\t" << m.index << "\t" << m.name << "\t"
              << m.width << "x" << m.height << "\t" << (m.primary ? "1" : "0") << "\n";
      }
    }
    if (st->requested_sources & kSourceWindow) {
      for (const auto& w : avail.windows) {
        input << "W\t" << w.id << "\t" << w.title << "\t" << w.app_id << "\n";
      }
    }

    GError* err = nullptr;
    GSubprocess* proc = g_subprocess_new(
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE),
        &err, consent_program.c_str(), nullptr);
    if (!proc) {
      g_clear_error(&err);
      reply_empty_portal(invocation, 2);
      return;
    }

    struct StartCall {
      Impl* self;
      GDBusMethodInvocation* invocation;
      std::shared_ptr<SessionState> st;
      PortalSources avail;
    };
    auto* ctx = new StartCall{this, invocation, std::move(st), avail};
    const std::string payload = input.str();
    g_subprocess_communicate_utf8_async(
        proc, payload.c_str(), nullptr,
        [](GObject* source, GAsyncResult* res, gpointer data) {
          std::unique_ptr<StartCall> call(static_cast<StartCall*>(data));
          gchar* stdout_buf = nullptr;
          GError* cerr = nullptr;
          const gboolean ok = g_subprocess_communicate_utf8_finish(
              G_SUBPROCESS(source), res, &stdout_buf, nullptr, &cerr);
          const bool success = ok && g_subprocess_get_successful(G_SUBPROCESS(source));
          std::string choice = stdout_buf ? stdout_buf : "";
          g_free(stdout_buf);
          g_clear_error(&cerr);
          g_object_unref(source);
          while (!choice.empty() && (choice.back() == '\n' || choice.back() == '\r')) choice.pop_back();
          if (!success || choice.empty()) {
            reply_empty_portal(call->invocation, 1);
            return;
          }
          call->self->finish_start(call->invocation, call->st, call->avail, choice);
        },
        ctx);
  }

  void handle_open_pipewire_remote(GDBusMethodInvocation* invocation, GVariant* params) {
    const char* sess_h{};
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o@a{sv})", &sess_h, &opts);
    if (opts) g_variant_unref(opts);

    auto it = sessions.find(sess_h);
    if (it == sessions.end() || !it->second->capture) {
      g_dbus_method_invocation_return_dbus_error(
          invocation, "org.freedesktop.DBus.Error.InvalidArgs", "No active stream");
      return;
    }
    const int fd = it->second->capture->steal_remote_fd();
    if (fd < 0) {
      g_dbus_method_invocation_return_dbus_error(
          invocation, "org.freedesktop.DBus.Error.Failed", "Cannot open PipeWire remote");
      return;
    }
    GUnixFDList* fds = g_unix_fd_list_new();
    const gint idx = g_unix_fd_list_append(fds, fd, nullptr);
    close(fd);
    g_dbus_method_invocation_return_value_with_unix_fd_list(
        invocation, g_variant_new("(h)", idx), fds);
    g_object_unref(fds);
  }

  void handle_remote_input(GDBusMethodInvocation* invocation, std::string_view method, GVariant* params) {
    const char* sess_h{};
    if (method == "NotifyPointerMotion") {
      double dx = 0, dy = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}dd)", &sess_h, &opts, &dx, &dy);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id)) {
        xtest_pointer_motion(xcb, static_cast<int>(std::lround(dx)), static_cast<int>(std::lround(dy)), false);
      }
    } else if (method == "NotifyPointerMotionAbsolute") {
      std::uint32_t stream = 0;
      double x = 0, y = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}udd)", &sess_h, &opts, &stream, &x, &y);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id)) {
        const auto& st = *it->second;
        const int rx = st.stream_x + std::clamp(static_cast<int>(std::lround(x)), 0, std::max(0, st.stream_w - 1));
        const int ry = st.stream_y + std::clamp(static_cast<int>(std::lround(y)), 0, std::max(0, st.stream_h - 1));
        xtest_pointer_motion(xcb, rx, ry, true);
      }
    } else if (method == "NotifyPointerButton") {
      std::int32_t button = 0;
      std::uint32_t state = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}iu)", &sess_h, &opts, &button, &state);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id)) {
        if (const auto xbtn = map_evdev_button(button)) xtest_pointer_button(xcb, xbtn, state != 0);
      }
    } else if (method == "NotifyPointerAxis") {
      double dx = 0, dy = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}dd)", &sess_h, &opts, &dx, &dy);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id)) {
        const auto emit_axis = [&](double delta, std::uint8_t neg_btn, std::uint8_t pos_btn) {
          if (delta == 0.0) return;
          const std::uint8_t btn = delta < 0.0 ? neg_btn : pos_btn;
          const int steps = std::clamp(static_cast<int>(std::lround(std::abs(delta) / 10.0)), 1, 16);
          for (int i = 0; i < steps; ++i) {
            xtest_pointer_button(xcb, btn, true);
            xtest_pointer_button(xcb, btn, false);
          }
        };
        emit_axis(dy, 4, 5);
        emit_axis(dx, 6, 7);
      }
    } else if (method == "NotifyPointerAxisDiscrete") {
      std::uint32_t axis = 0;
      std::int32_t steps = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}ui)", &sess_h, &opts, &axis, &steps);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id)) {
        const std::uint8_t btn = axis == 0 ? (steps < 0 ? 4 : 5) : (steps < 0 ? 6 : 7);
        const int count = std::min(std::abs(steps), 16);
        for (int i = 0; i < count; ++i) {
          xtest_pointer_button(xcb, btn, true);
          xtest_pointer_button(xcb, btn, false);
        }
      }
    } else if (method == "NotifyKeyboardKeycode") {
      std::int32_t keycode = 0;
      std::uint32_t state = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}iu)", &sess_h, &opts, &keycode, &state);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id) &&
          keycode >= 0 && keycode <= 247) {
        xtest_key(xcb, static_cast<std::uint8_t>(keycode + 8), state != 0);
      }
    } else if (method == "NotifyKeyboardKeysym") {
      std::int32_t keysym = 0;
      std::uint32_t state = 0;
      GVariant* opts = nullptr;
      g_variant_get(params, "(&o@a{sv}iu)", &sess_h, &opts, &keysym, &state);
      if (opts) g_variant_unref(opts);
      auto it = sessions.find(sess_h);
      if (it != sessions.end() && it->second->registry_id &&
          registry->allows_remote_input(*it->second->registry_id) && xcb) {
        if (auto* syms = xcb_key_symbols_alloc(xcb)) {
          if (xcb_keycode_t* kc = xcb_key_symbols_get_keycode(syms, static_cast<xcb_keysym_t>(keysym))) {
            if (*kc != XCB_NO_SYMBOL) xtest_key(xcb, *kc, state != 0);
            std::free(kc);
          }
          xcb_key_symbols_free(syms);
        }
      }
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
  }

  bool register_objects() {
    if (!bus) return false;
    node_info = g_dbus_node_info_new_for_xml(kPortalXml, nullptr);
    if (!node_info) return false;

    static const GDBusInterfaceVTable sc_vtable = {
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*,
           const gchar* method, GVariant* params, GDBusMethodInvocation* invocation, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          const std::string_view m(method);
          if (m == "CreateSession") self->handle_create_session(invocation, params, false);
          else if (m == "SelectSources") self->handle_select_sources(invocation, params);
          else if (m == "Start") self->handle_start(invocation, params);
          else if (m == "OpenPipeWireRemote") self->handle_open_pipewire_remote(invocation, params);
          else g_dbus_method_invocation_return_dbus_error(invocation, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
        },
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*,
           const gchar* prop, GError**, gpointer) -> GVariant* {
          const std::string_view p(prop);
          if (p == "version") return g_variant_new_uint32(4);
          if (p == "AvailableSourceTypes") return g_variant_new_uint32(kSourceMonitor | kSourceWindow);
          if (p == "AvailableCursorModes") return g_variant_new_uint32(1u);
          return nullptr;
        },
        nullptr,
        {nullptr},
    };

    static const GDBusInterfaceVTable rd_vtable = {
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*,
           const gchar* method, GVariant* params, GDBusMethodInvocation* invocation, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          const std::string_view m(method);
          if (m == "CreateSession") self->handle_create_session(invocation, params, true);
          else if (m == "SelectDevices") self->handle_select_devices(invocation, params);
          else if (m == "Start") self->handle_start(invocation, params);
          else self->handle_remote_input(invocation, m, params);
        },
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*,
           const gchar* prop, GError**, gpointer) -> GVariant* {
          const std::string_view p(prop);
          if (p == "version") return g_variant_new_uint32(2);
          if (p == "AvailableDeviceTypes") return g_variant_new_uint32(kDeviceKeyboard | kDevicePointer);
          return nullptr;
        },
        nullptr,
        {nullptr},
    };

    sc_reg = g_dbus_connection_register_object(bus, kPortalPath, node_info->interfaces[0], &sc_vtable, this, nullptr, nullptr);
    rd_reg = g_dbus_connection_register_object(bus, kPortalPath, node_info->interfaces[1], &rd_vtable, this, nullptr, nullptr);

    name_watch = g_dbus_connection_signal_subscribe(
        bus, "org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged",
        "/org/freedesktop/DBus", nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* parameters, gpointer data) {
          if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(sss)"))) return;
          const char *name{}, *old_owner{}, *new_owner{};
          g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);
          if (*new_owner || *name != ':') return;
          auto* self = static_cast<Impl*>(data);
          std::vector<std::string> stale;
          for (const auto& [h, st] : self->sessions) {
            if (st->sender == name) stale.push_back(h);
          }
          for (const auto& h : stale) self->close_session(h, false);
        },
        this, nullptr);

    return sc_reg != 0 && rd_reg != 0;
  }

  void unregister_objects() {
    std::vector<std::string> keys;
    for (const auto& [h, _] : sessions) keys.push_back(h);
    for (const auto& h : keys) close_session(h, false);
    if (bus) {
      if (name_watch) { g_dbus_connection_signal_unsubscribe(bus, name_watch); name_watch = 0; }
      if (sc_reg) { g_dbus_connection_unregister_object(bus, sc_reg); sc_reg = 0; }
      if (rd_reg) { g_dbus_connection_unregister_object(bus, rd_reg); rd_reg = 0; }
    }
    if (node_info) {
      g_dbus_node_info_unref(node_info);
      node_info = nullptr;
    }
  }
};

PortalMediaBackend::PortalMediaBackend(GDBusConnection* bus,
                                       xcb_connection_t* xcb,
                                       ScreenShareRegistry* registry,
                                       SourceProvider sources,
                                       std::string consent_program)
    : impl_(std::make_unique<Impl>(bus, xcb, registry, std::move(sources), std::move(consent_program))) {}

PortalMediaBackend::~PortalMediaBackend() = default;

bool PortalMediaBackend::register_objects() { return impl_->register_objects(); }
void PortalMediaBackend::unregister_objects() { impl_->unregister_objects(); }

}  // namespace midnight
