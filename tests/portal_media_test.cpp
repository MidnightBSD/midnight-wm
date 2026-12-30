// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "portal_screencast.hpp"
#include "screen_share.hpp"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <glib-unix.h>
#include <xcb/xcb.h>

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

constexpr auto kPortalBus = "org.freedesktop.impl.portal.desktop.midnight";
constexpr auto kPortalPath = "/org/freedesktop/portal/desktop";
constexpr auto kScIface = "org.freedesktop.impl.portal.ScreenCast";
constexpr auto kRdIface = "org.freedesktop.impl.portal.RemoteDesktop";
constexpr auto kSessIface = "org.freedesktop.impl.portal.Session";

void require(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::exit(1);
  }
}

GVariant* call(GDBusConnection* conn, const char* path, const char* iface, const char* method, GVariant* params) {
  GError* err = nullptr;
  GVariant* res = g_dbus_connection_call_sync(
      conn, kPortalBus, path, iface, method, params, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
  if (!res) {
    std::cerr << "D-Bus call failed (" << iface << "." << method << "): " << (err ? err->message : "") << '\n';
    g_clear_error(&err);
    std::exit(1);
  }
  return res;
}

std::uint32_t portal_code(GVariant* res) {
  std::uint32_t code = 99;
  g_variant_get_child(res, 0, "u", &code);
  return code;
}

int run_server(const char* consent_program) {
  int screen_num = 0;
  xcb_connection_t* xcb = xcb_connect(nullptr, &screen_num);
  if (!xcb || xcb_connection_has_error(xcb)) return 2;

  GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  if (!bus) {
    xcb_disconnect(xcb);
    return 2;
  }

  midnight::ScreenShareRegistry registry;
  midnight::PortalMediaBackend backend(
      bus,
      xcb,
      &registry,
      []() -> midnight::PortalSources {
        midnight::PortalSources src;
        src.monitors.push_back({0, "Xvfb-0", 0, 0, 1280, 720, true});
        src.windows.push_back({0x1234, "Test Window", "test-app", 10, 10, 400, 300, 0, true});
        return src;
      },
      consent_program);
  if (!backend.register_objects()) return 2;

  GMainLoop* loop = g_main_loop_new(nullptr, FALSE);
  const guint owner = g_bus_own_name_on_connection(
      bus,
      kPortalBus,
      G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
      [](GDBusConnection*, const gchar*, gpointer) { std::cout << "READY\n" << std::flush; },
      [](GDBusConnection*, const gchar*, gpointer data) { g_main_loop_quit(static_cast<GMainLoop*>(data)); },
      loop,
      nullptr);

  g_unix_signal_add(SIGTERM, [](gpointer data) -> gboolean {
    g_main_loop_quit(static_cast<GMainLoop*>(data));
    return G_SOURCE_REMOVE;
  }, loop);
  g_unix_signal_add(SIGUSR1, [](gpointer data) -> gboolean {
    static_cast<midnight::ScreenShareRegistry*>(data)->set_locked(true);
    return G_SOURCE_CONTINUE;
  }, &registry);
  g_unix_signal_add(SIGUSR2, [](gpointer data) -> gboolean {
    static_cast<midnight::ScreenShareRegistry*>(data)->set_locked(false);
    return G_SOURCE_CONTINUE;
  }, &registry);

  g_main_loop_run(loop);
  g_bus_unown_name(owner);
  backend.unregister_objects();
  g_main_loop_unref(loop);
  g_object_unref(bus);
  xcb_disconnect(xcb);
  return 0;
}

int run_client(const char* consent_flag_path, const char* has_pw_arg, pid_t server_pid) {
  const bool has_pw = std::string_view(has_pw_arg) == "1";
  const char* addr = g_getenv("DBUS_SESSION_BUS_ADDRESS");
  require(addr && *addr, "DBUS_SESSION_BUS_ADDRESS missing");

  auto connect_bus = [&]() {
    GError* err = nullptr;
    GDBusConnection* c = g_dbus_connection_new_for_address_sync(
        addr,
        static_cast<GDBusConnectionFlags>(
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, &err);
    require(c != nullptr, err ? err->message : "D-Bus connect failed");
    return c;
  };

  GDBusConnection* conn = connect_bus();

  // 1. Verify properties
  {
    GVariant* res = call(conn, kPortalPath, "org.freedesktop.DBus.Properties", "Get",
                         g_variant_new("(ss)", kScIface, "version"));
    GVariant* v = nullptr;
    g_variant_get(res, "(v)", &v);
    require(g_variant_get_uint32(v) == 4, "ScreenCast version == 4");
    g_variant_unref(v);
    g_variant_unref(res);
  }
  {
    GVariant* res = call(conn, kPortalPath, "org.freedesktop.DBus.Properties", "Get",
                         g_variant_new("(ss)", kRdIface, "version"));
    GVariant* v = nullptr;
    g_variant_get(res, "(v)", &v);
    require(g_variant_get_uint32(v) == 2, "RemoteDesktop version == 2");
    g_variant_unref(v);
    g_variant_unref(res);
  }

  auto empty_dict = []() {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    return g_variant_builder_end(&b);
  };
  auto types_dict = [](std::uint32_t t) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "types", g_variant_new_uint32(t));
    return g_variant_builder_end(&b);
  };

  // 2. Consent denial
  {
    std::ofstream(consent_flag_path) << "deny";
    const char* sess = "/org/freedesktop/portal/desktop/session/test/deny";
    GVariant* r1 = call(conn, kPortalPath, kScIface, "CreateSession",
                        g_variant_new("(oos@a{sv})", "/org/freedesktop/portal/desktop/request/test/r1", sess, "test-app", empty_dict()));
    require(portal_code(r1) == 0, "CreateSession deny");
    g_variant_unref(r1);

    GVariant* r2 = call(conn, kPortalPath, kScIface, "SelectSources",
                        g_variant_new("(oos@a{sv})", "/org/freedesktop/portal/desktop/request/test/r2", sess, "test-app", types_dict(3)));
    require(portal_code(r2) == 0, "SelectSources deny");
    g_variant_unref(r2);

    GVariant* r3 = call(conn, kPortalPath, kScIface, "Start",
                        g_variant_new("(ooss@a{sv})", "/org/freedesktop/portal/desktop/request/test/r3", sess, "test-app", "", empty_dict()));
    require(portal_code(r3) == 1, "Start returns cancel code 1 on denial");
    g_variant_unref(r3);

    g_variant_unref(call(conn, sess, kSessIface, "Close", nullptr));
  }

  // 3. Allowed ScreenCast + RemoteDesktop session
  {
    std::ofstream(consent_flag_path) << "allow";
    const char* sess = "/org/freedesktop/portal/desktop/session/test/rd1";
    GVariant* r1 = call(conn, kPortalPath, kRdIface, "CreateSession",
                        g_variant_new("(oos@a{sv})", "/org/freedesktop/portal/desktop/request/test/r4", sess, "test-app", empty_dict()));
    require(portal_code(r1) == 0, "CreateSession rd");
    g_variant_unref(r1);

    GVariant* r2 = call(conn, kPortalPath, kRdIface, "SelectDevices",
                        g_variant_new("(oos@a{sv})", "/org/freedesktop/portal/desktop/request/test/r5", sess, "test-app", types_dict(3)));
    require(portal_code(r2) == 0, "SelectDevices rd");
    g_variant_unref(r2);

    GVariant* r3 = call(conn, kPortalPath, kRdIface, "Start",
                        g_variant_new("(ooss@a{sv})", "/org/freedesktop/portal/desktop/request/test/r6", sess, "test-app", "", empty_dict()));
    if (has_pw) {
      require(portal_code(r3) == 0, "Start rd with PipeWire");
      GUnixFDList* fds = nullptr;
      GError* err = nullptr;
      GVariant* fd_res = g_dbus_connection_call_with_unix_fd_list_sync(
          conn, kPortalBus, kPortalPath, kScIface, "OpenPipeWireRemote",
          g_variant_new("(o@a{sv})", sess, empty_dict()), nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &fds, nullptr, &err);
      require(fd_res != nullptr && fds != nullptr && g_unix_fd_list_get_length(fds) == 1,
              err ? err->message : "OpenPipeWireRemote FD missing");
      g_variant_unref(fd_res);
      g_object_unref(fds);

      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerMotion",
                           g_variant_new("(o@a{sv}dd)", sess, empty_dict(), 5.0, 5.0)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerMotionAbsolute",
                           g_variant_new("(o@a{sv}udd)", sess, empty_dict(), 0u, 100.0, 100.0)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerButton",
                           g_variant_new("(o@a{sv}iu)", sess, empty_dict(), 272, 1u)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerButton",
                           g_variant_new("(o@a{sv}iu)", sess, empty_dict(), 272, 0u)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerAxis",
                           g_variant_new("(o@a{sv}dd)", sess, empty_dict(), 0.0, -10.0)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerAxisDiscrete",
                           g_variant_new("(o@a{sv}ui)", sess, empty_dict(), 0u, 1)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyKeyboardKeycode",
                           g_variant_new("(o@a{sv}iu)", sess, empty_dict(), 30, 1u)));
      g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyKeyboardKeycode",
                           g_variant_new("(o@a{sv}iu)", sess, empty_dict(), 30, 0u)));

      if (server_pid > 0) {
        kill(server_pid, SIGUSR1);
        g_usleep(50000);
        g_variant_unref(call(conn, kPortalPath, kRdIface, "NotifyPointerMotion",
                             g_variant_new("(o@a{sv}dd)", sess, empty_dict(), 1.0, 1.0)));
        kill(server_pid, SIGUSR2);
      }
    }
    g_variant_unref(r3);
    g_variant_unref(call(conn, sess, kSessIface, "Close", nullptr));
  }

  // 4. Caller disconnect cleans up session
  {
    GDBusConnection* conn2 = connect_bus();
    const char* sess = "/org/freedesktop/portal/desktop/session/test/drop";
    GVariant* r1 = call(conn2, kPortalPath, kScIface, "CreateSession",
                        g_variant_new("(oos@a{sv})", "/org/freedesktop/portal/desktop/request/test/r7", sess, "drop-app", empty_dict()));
    require(portal_code(r1) == 0, "CreateSession drop");
    g_variant_unref(r1);
    g_dbus_connection_close_sync(conn2, nullptr, nullptr);
    g_object_unref(conn2);
    g_usleep(100000);

    GVariant* r2 = call(conn, kPortalPath, kScIface, "CreateSession",
                        g_variant_new("(oos@a{sv})", "/org/freedesktop/portal/desktop/request/test/r8", sess, "test-app", empty_dict()));
    require(portal_code(r2) == 0, "Reusing dropped session handle succeeds");
    g_variant_unref(r2);
    g_variant_unref(call(conn, sess, kSessIface, "Close", nullptr));
  }

  g_dbus_connection_close_sync(conn, nullptr, nullptr);
  g_object_unref(conn);
  std::cout << "PASS: ScreenCast & RemoteDesktop portal D-Bus protocol verified\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 5 && std::string_view(argv[1]) == "--client") {
    return run_client(argv[2], argv[3], static_cast<pid_t>(std::strtol(argv[4], nullptr, 10)));
  }
  if (argc < 2) {
    std::cerr << "usage: portal_media_test <consent-program>\n";
    return 2;
  }
  return run_server(argv[1]);
}
