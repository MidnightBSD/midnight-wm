// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause

#include "audio_mixer.hpp"
#include "bluetooth.hpp"
#include "bluetooth_config.hpp"
#include "config.hpp"
#include "display_config.hpp"
#include "display_text.hpp"
#include "network.hpp"
#include "network_config.hpp"
#include "session.hpp"
#include "application_session.hpp"
#include "application_defaults.hpp"
#include "startup_applications.hpp"

#include <gio/gio.h>
#include <gtk/gtk.h>
#include <glib/gstdio.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef MIDNIGHT_WM_VERSION
#define MIDNIGHT_WM_VERSION "dev"
#endif
#ifndef MIDNIGHT_WM_BACKGROUND_DIR
#define MIDNIGHT_WM_BACKGROUND_DIR "/usr/local/share/backgrounds/midnightbsd"
#endif
#ifndef MIDNIGHT_WM_NET_HELPER
#define MIDNIGHT_WM_NET_HELPER "/usr/local/libexec/midnightbsd-net-helper"
#endif
#ifndef MIDNIGHT_WM_DEVICE_HELPER
#define MIDNIGHT_WM_DEVICE_HELPER "/usr/local/libexec/midnightbsd-device-helper"
#endif

namespace {
struct KeyFileDeleter {
  void operator()(GKeyFile* file) const { g_key_file_unref(file); }
};
using KeyFile = std::unique_ptr<GKeyFile, KeyFileDeleter>;
struct Binding {
  bool changed{};
  std::function<void(GKeyFile*)> save;
};

class Settings {
 public:
  Settings() : path_(std::filesystem::path(g_get_user_config_dir()) / "midnight-wm/config.ini"),
               file_(g_key_file_new()) {
    std::string error;
    valid_ = read_file(original_, existed_, error);
    if (valid_ && existed_) {
      GError* parse_error = nullptr;
      valid_ = g_key_file_load_from_data(file_.get(), original_.data(), original_.size(),
          static_cast<GKeyFileFlags>(G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS), &parse_error);
      if (!valid_) { error = parse_error->message; g_error_free(parse_error); }
    }
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), "Midnight Workspace Settings");
    gtk_window_set_icon_name(GTK_WINDOW(window_), "preferences-desktop");
    gtk_window_set_default_size(GTK_WINDOW(window_), 570, 600);
    gtk_container_set_border_width(GTK_CONTAINER(window_), 12);
    g_signal_connect(window_, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer) { gtk_main_quit(); }), nullptr);
    auto* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_add(GTK_CONTAINER(window_), outer);
    auto* notebook = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(outer), notebook, TRUE, TRUE, 0);
    auto* appearance = page(notebook, "Appearance");
    row_ = 0;
    checkbox(appearance, "_Dark appearance (workspace and GTK apps)", "Workspace", "dark_mode", false);
    checkbox(appearance, "Window _shadows", "Workspace", "compositing", true);
    color(appearance, "Desktop color", "desktop_color", "#7866a8");
    color(appearance, "Window accent", "accent_color", "#3b205f");
    panel_color(appearance);
    font(appearance, "Interface font", "ui_font", "Sans");
    font(appearance, "Window title font", "title_font", "Sans Bold");
    scaling(appearance);
    wallpaper(appearance);
    auto* mode = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "fill", "Fill (crop to screen)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "fit", "Fit (show whole image)");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(mode), string("Workspace", "desktop_image_mode", "fill").c_str());
    if (gtk_combo_box_get_active(GTK_COMBO_BOX(mode)) < 0) gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
    add(appearance, "Image sizing", mode);
    bind(mode, "changed", [mode](GKeyFile* file) {
      g_key_file_set_string(file, "Workspace", "desktop_image_mode", gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode)));
    });
    checkbox(appearance, "_Reduce motion (show menus immediately)", "Workspace", "reduced_motion", false);
    auto* border_style = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(border_style), "classic", "Classic bevel");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(border_style), "two-color", "Two-color outline");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(border_style),
        string("Workspace", "window_border_style", "classic").c_str());
    if (gtk_combo_box_get_active(GTK_COMBO_BOX(border_style)) < 0)
      gtk_combo_box_set_active(GTK_COMBO_BOX(border_style), 0);
    add(appearance, "Window _border style", border_style);
    bind(border_style, "changed", [border_style](GKeyFile* file) {
      g_key_file_set_string(file, "Workspace", "window_border_style",
          gtk_combo_box_get_active_id(GTK_COMBO_BOX(border_style)));
    });
    color(appearance, "_Outer border color", "window_border_outer_color", "#202020");
    color(appearance, "In_ner border color", "window_border_inner_color", "#ffffff");
    auto* workspace = page(notebook, "Desktop and panel");
    row_ = 0;
    entry(workspace, "_Menu label", "panel_label", "Midnight ▾");
    entry(workspace, "_Clock format", "clock_format", "%a %H:%M");
    auto* hint = gtk_label_new("Clock examples: %H:%M for 24-hour time; %I:%M %p for 12-hour time.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 55);
    gtk_grid_attach(GTK_GRID(workspace), hint, 0, row_++, 2, 1);
    checkbox(workspace, "Show _battery indicator", "Workspace", "show_battery", true);
    checkbox(workspace, "Handle volume, playback, and brightness _keys", "Workspace", "media_keys", true);
    checkbox(workspace, "Show Documents", "Desktop", "show_documents", true);
    checkbox(workspace, "Show Pictures", "Desktop", "show_pictures", true);
    checkbox(workspace, "Show Music", "Desktop", "show_music", false);
    checkbox(workspace, "Show Videos", "Desktop", "show_videos", false);
    checkbox(workspace, "Show Public Share", "Desktop", "show_public_share", false);
    auto* defaults = page(notebook, "Application defaults");
    row_ = 0;
    application_defaults(defaults);
    auto* startup = page(notebook, "Startup applications");
    row_ = 0;
    startup_applications_page(startup);
    auto* shortcuts = page(notebook, "Keyboard shortcuts");
    row_ = 0;
    shortcut_page(shortcuts);
#if defined(__FreeBSD__) || defined(__MidnightBSD__)
    auto* network = page(notebook, "Network");
    row_ = 0;
    network_page(network);
#endif
    auto* display = page(notebook, "Display");
    row_ = 0;
    display_page(display);
#if defined(__FreeBSD__) || defined(__MidnightBSD__)
    auto* sound = page(notebook, "Sound");
    row_ = 0;
    sound_page(sound);
    const char* bt_argv[] = {"/usr/sbin/hccontrol", "-N", "read_node_list", nullptr};
    const auto bt_adapters = midnight::BluetoothMonitor::adapters(run_unprivileged_sync(bt_argv));
    if (!bt_adapters.empty()) {
      auto* bt = page(notebook, "Bluetooth");
      row_ = 0;
      bluetooth_page(bt, bt_adapters);
    }
#endif
    auto* session = page(notebook, "Session");
    row_ = 0;
    checkbox(session, "_Restore folders at login", "Session", "restore_folders", false);
    checkbox(session, "_Save folders on logout", "Session", "save_on_logout", false);
    checkbox(session, "Restore applications at _login", "Session", "restore_applications", false);
    checkbox(session, "Also reopen identified apps _without session support", "Session", "restore_desktop_applications", false);
    checkbox(session, "Save application chec_kpoints", "Session", "save_application_checkpoints", false);
    checkbox(session, "Start screen saver at login (nightsaver or _XScreenSaver)", "Session", "start_xscreensaver", true);
    auto* session_hint = gtk_label_new(
      "Disable both restore options to start fresh at the next login.\n"
      "Restores participating apps through the Midnight session companion.\n"
      "Fallback starts one copy; document restoration depends on the app.\n"
      "Saving changes apply after Apply; login choices apply at next login.");
    gtk_label_set_line_wrap(GTK_LABEL(session_hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(session_hint), 50);
    gtk_label_set_xalign(GTK_LABEL(session_hint), 0);
    gtk_grid_attach(GTK_GRID(session), session_hint, 0, row_++, 2, 1);
    auto* clear = gtk_button_new_with_mnemonic("Clear saved _folder session");
    gtk_grid_attach(GTK_GRID(session), clear, 0, row_++, 2, 1);
    g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const auto result = midnight::SessionStore{}.clear();
      gtk_label_set_text(GTK_LABEL(self->status_), result ?
        "Saved folder session cleared. Saving on logout may create a new snapshot." : result.error().c_str());
    }), this);
    auto* clear_applications = gtk_button_new_with_mnemonic("Clear saved application s_ession");
    gtk_grid_attach(GTK_GRID(session), clear_applications, 0, row_++, 2, 1);
    g_signal_connect(clear_applications, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const auto result = midnight::ApplicationSessionStore{}.clear();
      gtk_label_set_text(GTK_LABEL(self->status_), result ?
        "Saved application session cleared. Running apps stay open; enabled saving may create another snapshot." :
        result.error().c_str());
    }), this);
    status_ = gtk_label_new("Apply saves your settings and updates the running desktop.");
    gtk_label_set_line_wrap(GTK_LABEL(status_), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(status_), 65);
    gtk_label_set_xalign(GTK_LABEL(status_), 0);
    gtk_box_pack_start(GTK_BOX(outer), status_, FALSE, FALSE, 0);
    auto* buttons = gtk_button_box_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_button_box_set_layout(GTK_BUTTON_BOX(buttons), GTK_BUTTONBOX_END);
    gtk_box_set_spacing(GTK_BOX(buttons), 8);
    gtk_box_pack_start(GTK_BOX(outer), buttons, FALSE, FALSE, 0);
    auto* close = gtk_button_new_with_mnemonic("_Close");
    gtk_container_add(GTK_CONTAINER(buttons), close);
    g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_widget_destroy), window_);
    auto* apply = gtk_button_new_with_mnemonic("_Apply");
    gtk_container_add(GTK_CONTAINER(buttons), apply);
    g_signal_connect(apply, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Settings*>(data)->apply();
    }), this);
    if (!valid_) {
      gtk_widget_set_sensitive(notebook, FALSE);
      gtk_widget_set_sensitive(apply, FALSE);
      gtk_label_set_text(GTK_LABEL(status_), ("Cannot read settings: " + error + "\nFix the file and reopen Settings; it has not been changed.").c_str());
    }
    gtk_widget_show_all(window_);
  }
  ~Settings() { *alive_ = false; }

 private:
  std::filesystem::path path_;
  KeyFile file_;
  std::string original_;
  bool existed_{}, valid_{};
  GtkWidget* window_{};
  GtkWidget* status_{};
  int row_{};
  std::vector<std::unique_ptr<Binding>> bindings_;
  struct DefaultBinding {
    midnight::AppDefaultRole role;
    GtkWidget* combo{};
    std::string initial;
    bool changed{};
  };
  std::vector<std::unique_ptr<DefaultBinding>> default_bindings_;
  GtkWidget* startup_list_{};
  GtkWidget* startup_name_{};
  GtkWidget* startup_command_{};
  std::array<GtkWidget*, static_cast<std::size_t>(midnight::ShortcutAction::count)> shortcut_entries_{};
  std::array<bool, static_cast<std::size_t>(midnight::ShortcutAction::count)> shortcut_changed_{};

  std::shared_ptr<bool> alive_{std::make_shared<bool>(true)};
  midnight::NetworkMonitor net_monitor_;
  GtkWidget* net_status_label_{};
  GtkWidget* net_spinner_{};
  GtkWidget* net_wifi_iface_{};
  GtkWidget* net_scan_button_{};
  GtkWidget* net_connect_button_{};
  GtkWidget* net_forget_button_{};
  GtkWidget* net_wifi_list_{};
  GtkWidget* net_iface_combo_{};
  GtkWidget* net_dhcp_radio_{};
  GtkWidget* net_static_radio_{};
  GtkWidget* net_ip_entry_{};
  GtkWidget* net_mask_entry_{};
  GtkWidget* net_gw_entry_{};
  GtkWidget* net_dns_entry_{};
  GtkWidget* net_v6_mode_{};
  GtkWidget* net_v6_ip_entry_{};
  GtkWidget* net_v6_prefix_entry_{};
  GtkWidget* net_v6_gw_entry_{};
  GtkWidget* net_apply_button_{};
  std::vector<midnight::WifiScanResult> net_scan_results_;
  std::string net_wlan_parent_;
  bool net_busy_{false};

  GtkWidget* snd_device_combo_{};
  GtkWidget* snd_rec_combo_{};
  GtkWidget* snd_channels_box_{};
  GtkWidget* snd_apply_btn_{};
  int snd_current_unit_{-1};
  bool snd_reloading_{false};

  GtkWidget* bt_adapter_combo_{};
  GtkWidget* bt_spinner_{};
  GtkWidget* bt_scan_btn_{};
  GtkWidget* bt_paired_btn_{};
  GtkWidget* bt_pair_btn_{};
  GtkWidget* bt_connect_btn_{};
  GtkWidget* bt_disconnect_btn_{};
  GtkWidget* bt_forget_btn_{};
  GtkWidget* bt_list_{};
  std::vector<midnight::BluetoothScanEntry> bt_entries_;
  bool bt_busy_{false};

  GtkWidget* disp_output_combo_{};
  GtkWidget* disp_enabled_check_{};
  GtkWidget* disp_primary_check_{};
  GtkWidget* disp_mode_combo_{};
  GtkWidget* disp_rate_combo_{};
  GtkWidget* disp_rotate_combo_{};
  GtkWidget* disp_x_spin_{};
  GtkWidget* disp_y_spin_{};
  GtkWidget* disp_apply_btn_{};
  std::vector<midnight::DisplayOutput> disp_outputs_;
  bool disp_reloading_{false};

  static std::string run_unprivileged_sync(const char* const* argv) {
    GError* error = nullptr;
    gchar* stdout_buf = nullptr;
    gint exit_status = 0;
    if (!g_spawn_sync(nullptr, const_cast<gchar**>(argv), nullptr,
            static_cast<GSpawnFlags>(G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr,
            &stdout_buf, nullptr, &exit_status, &error)) {
      if (error) g_error_free(error);
      return {};
    }
    std::string out = stdout_buf ? stdout_buf : "";
    g_free(stdout_buf);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
  }

  void set_net_busy(bool busy) {
    net_busy_ = busy;
    if (net_spinner_) {
      if (busy) gtk_spinner_start(GTK_SPINNER(net_spinner_));
      else gtk_spinner_stop(GTK_SPINNER(net_spinner_));
    }
    if (net_scan_button_) gtk_widget_set_sensitive(net_scan_button_, !busy);
    if (net_connect_button_) gtk_widget_set_sensitive(net_connect_button_, !busy);
    if (net_forget_button_) gtk_widget_set_sensitive(net_forget_button_, !busy);
    if (net_apply_button_) gtk_widget_set_sensitive(net_apply_button_, !busy);
  }

  void run_helper(const char* helper_path, const std::string& input,
      std::function<void(bool ok, const std::string& out, const std::string& err)> callback,
      std::function<void(bool)> set_busy) {
    gchar* pkexec = g_find_program_in_path("pkexec");
    if (!pkexec) {
      fail("Polkit (pkexec) was not found. Install polkit to perform privileged system changes.");
      return;
    }
    GError* error = nullptr;
    const gchar* argv[] = {pkexec, helper_path, nullptr};
    auto* proc = g_subprocess_newv(argv,
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDIN_PIPE |
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE),
        &error);
    g_free(pkexec);
    if (!proc) {
      fail(error ? error->message : "Could not launch privileged helper");
      g_clear_error(&error);
      return;
    }

    set_busy(true);
    struct AsyncState {
      std::shared_ptr<bool> alive;
      std::function<void(bool, const std::string&, const std::string&)> cb;
      std::function<void(bool)> busy_fn;
    };
    auto* state = new AsyncState{alive_, std::move(callback), std::move(set_busy)};
    g_subprocess_communicate_utf8_async(proc, input.c_str(), nullptr,
        +[](GObject* source, GAsyncResult* res, gpointer data) {
          std::unique_ptr<AsyncState> st(static_cast<AsyncState*>(data));
          auto* sub = G_SUBPROCESS(source);
          gchar* stdout_buf = nullptr;
          gchar* stderr_buf = nullptr;
          GError* err = nullptr;
          const gboolean comm_ok = g_subprocess_communicate_utf8_finish(
              sub, res, &stdout_buf, &stderr_buf, &err);
          const bool exited_ok = comm_ok && g_subprocess_get_successful(sub);
          const std::string out = stdout_buf ? stdout_buf : "";
          std::string err_msg = stderr_buf ? stderr_buf : "";
          if (!comm_ok && err) err_msg = err->message;
          g_free(stdout_buf);
          g_free(stderr_buf);
          g_clear_error(&err);
          g_object_unref(sub);
          if (!*st->alive) return;
          st->busy_fn(false);
          st->cb(exited_ok, out, err_msg);
        },
        state);
  }

  void run_net_helper(const std::string& input,
      std::function<void(bool ok, const std::string& out, const std::string& err)> callback) {
    if (net_busy_) return;
    run_helper(MIDNIGHT_WM_NET_HELPER, input, std::move(callback),
        [this](bool b) { set_net_busy(b); });
  }

  void set_bt_busy(bool busy) {
    bt_busy_ = busy;
    if (bt_spinner_) {
      if (busy) gtk_spinner_start(GTK_SPINNER(bt_spinner_));
      else gtk_spinner_stop(GTK_SPINNER(bt_spinner_));
    }
    for (auto* w : {bt_scan_btn_, bt_paired_btn_, bt_pair_btn_, bt_connect_btn_, bt_disconnect_btn_, bt_forget_btn_}) {
      if (w) gtk_widget_set_sensitive(w, !busy);
    }
  }

  void run_device_helper(const std::string& input,
      std::function<void(bool ok, const std::string& out, const std::string& err)> callback) {
    if (bt_busy_) return;
    run_helper(MIDNIGHT_WM_DEVICE_HELPER, input, std::move(callback),
        [this](bool b) { set_bt_busy(b); });
  }

  void refresh_network_status() {
    net_monitor_.poll(true, true);
    const auto& st = net_monitor_.state();
    std::string summary;
    if (!st.error.empty()) {
      summary = "Network status unavailable: " + st.error;
    } else if (st.interfaces.empty()) {
      summary = "No active network interfaces.";
    } else {
      for (const auto& iface : st.interfaces) {
        if (!summary.empty()) summary += '\n';
        summary += midnight::sanitize_display_text(iface.name) + ": ";
        if (iface.kind == midnight::NetworkKind::wifi) {
          summary += "Wi-Fi";
          if (!iface.ssid.empty()) summary += " (" + midnight::sanitize_display_text(iface.ssid) + ")";
          if (!iface.standard.empty()) summary += " · " + iface.standard;
        } else if (iface.kind == midnight::NetworkKind::wired) {
          summary += "Wired";
        } else {
          summary += "Connected";
        }
        if (!iface.addresses.empty()) {
          summary += " · " + midnight::sanitize_display_text(iface.addresses.front());
        }
      }
    }
    gtk_label_set_text(GTK_LABEL(net_status_label_), summary.c_str());

    const gchar* prev_iface = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(net_iface_combo_));
    const std::string prev_str = prev_iface ? prev_iface : "";
    g_free(const_cast<gchar*>(prev_iface));

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(net_iface_combo_));
    const char* ifconfig_argv[] = {"/sbin/ifconfig", "-l", nullptr};
    std::istringstream ifaces_stream(run_unprivileged_sync(ifconfig_argv));
    std::string token;
    std::vector<std::string> all_ifaces;
    while (ifaces_stream >> token) {
      if (token == "lo0" || token.rfind("lo", 0) == 0) continue;
      if (!midnight::is_valid_interface_name(token)) continue;
      all_ifaces.push_back(token);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(net_iface_combo_), token.c_str(), token.c_str());
    }
    if (!prev_str.empty() && std::ranges::find(all_ifaces, prev_str) != all_ifaces.end()) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(net_iface_combo_), prev_str.c_str());
    } else if (!all_ifaces.empty()) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(net_iface_combo_), 0);
    }

    const char* wlan_sysctl[] = {"/sbin/sysctl", "-n", "net.wlan.devices", nullptr};
    const auto devs = midnight::parse_wlan_devices(run_unprivileged_sync(wlan_sysctl));
    net_wlan_parent_ = devs.empty() ? "" : devs.front();

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(net_wifi_iface_));
    bool has_wlan = false;
    for (const auto& name : all_ifaces) {
      if (name.rfind("wlan", 0) == 0) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(net_wifi_iface_), name.c_str(), name.c_str());
        has_wlan = true;
      }
    }
    if (!has_wlan && !net_wlan_parent_.empty()) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(net_wifi_iface_), "wlan0",
          ("wlan0 (via " + net_wlan_parent_ + ")").c_str());
    }
    if (has_wlan || !net_wlan_parent_.empty()) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(net_wifi_iface_), 0);
    }
  }

  void load_interface_rc_conf(const std::string& iface) {
    if (!midnight::is_valid_interface_name(iface)) return;
    const std::string key = "ifconfig_" + iface;
    const char* argv[] = {"/usr/sbin/sysrc", "-n", key.c_str(), nullptr};
    const std::string val = run_unprivileged_sync(argv);
    const bool is_static = val.find("inet ") != std::string::npos && val.find("DHCP") == std::string::npos;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(is_static ? net_static_radio_ : net_dhcp_radio_), TRUE);
    if (is_static) {
      std::istringstream iss(val);
      std::string tok, ip, mask;
      while (iss >> tok) {
        if (tok == "inet" && (iss >> ip)) {}
        else if (tok == "netmask" && (iss >> mask)) {}
      }
      gtk_entry_set_text(GTK_ENTRY(net_ip_entry_), ip.c_str());
      gtk_entry_set_text(GTK_ENTRY(net_mask_entry_), mask.empty() ? "255.255.255.0" : mask.c_str());
      const char* gw_argv[] = {"/usr/sbin/sysrc", "-n", "defaultrouter", nullptr};
      gtk_entry_set_text(GTK_ENTRY(net_gw_entry_), run_unprivileged_sync(gw_argv).c_str());
    }

    const std::string key_v6 = "ifconfig_" + iface + "_ipv6";
    const char* v6_argv[] = {"/usr/sbin/sysrc", "-n", key_v6.c_str(), nullptr};
    const std::string v6_val = run_unprivileged_sync(v6_argv);
    if (v6_val.find("accept_rtadv") != std::string::npos) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(net_v6_mode_), "auto");
    } else if (v6_val.find("inet6 ") != std::string::npos) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(net_v6_mode_), "static");
      std::istringstream iss(v6_val);
      std::string tok, addr, pfx;
      while (iss >> tok) {
        if (tok == "inet6" && (iss >> addr)) {
          const auto slash = addr.find('/');
          if (slash != std::string::npos) {
            pfx = addr.substr(slash + 1);
            addr.resize(slash);
          }
        } else if (tok == "prefixlen" && (iss >> pfx)) {
        }
      }
      gtk_entry_set_text(GTK_ENTRY(net_v6_ip_entry_), addr.c_str());
      gtk_entry_set_text(GTK_ENTRY(net_v6_prefix_entry_), pfx.empty() ? "64" : pfx.c_str());
      const char* v6_gw_argv[] = {"/usr/sbin/sysrc", "-n", "ipv6_defaultrouter", nullptr};
      gtk_entry_set_text(GTK_ENTRY(net_v6_gw_entry_), run_unprivileged_sync(v6_gw_argv).c_str());
    } else {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(net_v6_mode_), "disabled");
    }
  }

  void populate_wifi_scan_results(const std::string& output) {
    auto* children = gtk_container_get_children(GTK_CONTAINER(net_wifi_list_));
    for (auto* item = children; item; item = item->next) gtk_widget_destroy(GTK_WIDGET(item->data));
    g_list_free(children);
    net_scan_results_.clear();

    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
      if (line.empty()) continue;
      midnight::WifiScanResult r;
      std::istringstream fields(line);
      std::string field;
      while (std::getline(fields, field, '\t')) {
        const auto eq = field.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = field.substr(0, eq);
        const std::string v = field.substr(eq + 1);
        if (k == "ssid_hex") {
          if (auto dec = midnight::hex_decode(v)) r.ssid = *dec;
        } else if (k == "bssid") {
          r.bssid = v;
        } else if (k == "channel") {
          r.channel = std::atoi(v.c_str());
        } else if (k == "signal") {
          r.signal_dbm = std::atoi(v.c_str());
        } else if (k == "security") {
          if (v == "WPA2") r.security = midnight::WifiSecurity::wpa2;
          else if (v == "WPA") r.security = midnight::WifiSecurity::wpa;
          else if (v == "WEP") r.security = midnight::WifiSecurity::wep;
          else r.security = midnight::WifiSecurity::open;
        }
      }
      if (!r.ssid.empty()) net_scan_results_.push_back(std::move(r));
    }

    if (net_scan_results_.empty()) {
      auto* empty = gtk_label_new("No Wi-Fi networks found. Click Scan to search.");
      gtk_label_set_xalign(GTK_LABEL(empty), 0);
      gtk_list_box_insert(GTK_LIST_BOX(net_wifi_list_), empty, -1);
      gtk_widget_show_all(net_wifi_list_);
      return;
    }

    for (std::size_t i = 0; i < net_scan_results_.size(); ++i) {
      const auto& r = net_scan_results_[i];
      const char* sec = "Open";
      switch (r.security) {
        case midnight::WifiSecurity::wpa2: sec = "WPA2"; break;
        case midnight::WifiSecurity::wpa: sec = "WPA"; break;
        case midnight::WifiSecurity::wep: sec = "WEP"; break;
        case midnight::WifiSecurity::open: sec = "Open"; break;
      }
      auto* row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      gtk_container_set_border_width(GTK_CONTAINER(row_box), 4);
      auto* ssid_lbl = gtk_label_new(midnight::sanitize_display_text(r.ssid).c_str());
      gtk_label_set_xalign(GTK_LABEL(ssid_lbl), 0);
      gtk_label_set_ellipsize(GTK_LABEL(ssid_lbl), PANGO_ELLIPSIZE_END);
      const std::string meta = std::string(sec) + " · Ch " + std::to_string(r.channel) +
          " · " + std::to_string(r.signal_dbm) + " dBm";
      auto* meta_lbl = gtk_label_new(meta.c_str());
      gtk_box_pack_start(GTK_BOX(row_box), ssid_lbl, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(row_box), meta_lbl, FALSE, FALSE, 0);
      auto* row = gtk_list_box_row_new();
      gtk_container_add(GTK_CONTAINER(row), row_box);
      g_object_set_data(G_OBJECT(row), "scan-index", GINT_TO_POINTER(static_cast<int>(i)));
      gtk_list_box_insert(GTK_LIST_BOX(net_wifi_list_), row, -1);
    }
    gtk_widget_show_all(net_wifi_list_);
  }

  void prompt_connect_wifi(const midnight::WifiScanResult* selected) {
    const char* iface_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(net_wifi_iface_));
    if (!iface_id || !*iface_id) {
      fail("No wireless interface available.");
      return;
    }
    const std::string iface = iface_id;
    auto* dialog = gtk_dialog_new_with_buttons(
        selected ? "Connect to Wi-Fi" : "Connect to Hidden Wi-Fi",
        GTK_WINDOW(window_), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Connect", GTK_RESPONSE_ACCEPT, nullptr);
    auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    auto* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_container_add(GTK_CONTAINER(area), grid);

    auto* ssid_entry = gtk_entry_new();
    if (selected) {
      gtk_entry_set_text(GTK_ENTRY(ssid_entry), selected->ssid.c_str());
      gtk_editable_set_editable(GTK_EDITABLE(ssid_entry), FALSE);
    }
    auto* pass_entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(pass_entry), FALSE);
    auto* show_pass = gtk_check_button_new_with_label("Show passphrase");
    g_signal_connect(show_pass, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer e) {
      gtk_entry_set_visibility(GTK_ENTRY(e), gtk_toggle_button_get_active(b));
    }), pass_entry);
    auto* open_check = gtk_check_button_new_with_label("Open network (no passphrase)");
    if (selected && selected->security == midnight::WifiSecurity::open) {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(open_check), TRUE);
      gtk_widget_set_sensitive(pass_entry, FALSE);
    }
    g_signal_connect(open_check, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer e) {
      gtk_widget_set_sensitive(GTK_WIDGET(e), !gtk_toggle_button_get_active(b));
    }), pass_entry);
    auto* hidden_check = gtk_check_button_new_with_label("Hidden network (scan_ssid=1)");
    if (!selected) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(hidden_check), TRUE);

    int r = 0;
    auto add_row = [&](const char* label, GtkWidget* w) {
      auto* l = gtk_label_new(label);
      gtk_label_set_xalign(GTK_LABEL(l), 0);
      gtk_widget_set_hexpand(w, TRUE);
      gtk_grid_attach(GTK_GRID(grid), l, 0, r, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), w, 1, r++, 1, 1);
    };
    add_row("Network (SSID)", ssid_entry);
    add_row("Passphrase", pass_entry);
    gtk_grid_attach(GTK_GRID(grid), show_pass, 1, r++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), open_check, 0, r++, 2, 1);
    gtk_grid_attach(GTK_GRID(grid), hidden_check, 0, r++, 2, 1);
    gtk_widget_show_all(dialog);

    const int response = gtk_dialog_run(GTK_DIALOG(dialog));
    const std::string ssid = gtk_entry_get_text(GTK_ENTRY(ssid_entry));
    const std::string psk = gtk_entry_get_text(GTK_ENTRY(pass_entry));
    const bool is_open = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(open_check));
    const bool is_hidden = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(hidden_check));
    gtk_widget_destroy(dialog);
    if (response != GTK_RESPONSE_ACCEPT) return;

    if (!midnight::is_valid_ssid(ssid)) {
      fail("Invalid SSID (must be 1 to 32 bytes without line breaks).");
      return;
    }
    if (!is_open && !midnight::is_valid_wpa_psk(psk)) {
      fail("Passphrase must be 8 to 63 printable ASCII characters.");
      return;
    }

    std::string req = "action=connect-wifi\ninterface=" + iface +
        "\nssid_hex=" + midnight::hex_encode(ssid) +
        "\nopen=" + (is_open ? "1" : "0") +
        "\nhidden=" + (is_hidden ? "1" : "0") + "\n";
    if (!is_open) req += "psk_hex=" + midnight::hex_encode(psk) + "\n";
    if (!net_wlan_parent_.empty()) req += "parent=" + net_wlan_parent_ + "\n";

    gtk_label_set_text(GTK_LABEL(status_), ("Connecting to " + midnight::sanitize_display_text(ssid) + "...").c_str());
    run_net_helper(std::move(req), [this, ssid](bool ok, const std::string&, const std::string& err) {
      if (!ok) {
        fail("Could not connect to Wi-Fi:\n" + (err.empty() ? "Authorization or network command failed." : err));
        gtk_label_set_text(GTK_LABEL(status_), "Wi-Fi connection failed.");
        return;
      }
      refresh_network_status();
      gtk_label_set_text(GTK_LABEL(status_),
          ("Connected to " + midnight::sanitize_display_text(ssid) + " and saved to /etc/wpa_supplicant.conf.").c_str());
    });
  }

  void network_page(GtkWidget* grid) {
    auto* top_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto* refresh_btn = gtk_button_new_with_label("Refresh status");
    net_spinner_ = gtk_spinner_new();
    gtk_box_pack_start(GTK_BOX(top_bar), refresh_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(top_bar), net_spinner_, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), top_bar, 0, row_++, 2, 1);

    net_status_label_ = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(net_status_label_), 0);
    gtk_label_set_line_wrap(GTK_LABEL(net_status_label_), TRUE);
    gtk_grid_attach(GTK_GRID(grid), net_status_label_, 0, row_++, 2, 1);

    auto* wifi_hdr = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(wifi_hdr), "<b>Wi-Fi Networks</b>");
    gtk_label_set_xalign(GTK_LABEL(wifi_hdr), 0);
    gtk_grid_attach(GTK_GRID(grid), wifi_hdr, 0, row_++, 2, 1);

    net_wifi_iface_ = gtk_combo_box_text_new();
    add(grid, "Wireless interface", net_wifi_iface_);

    auto* wifi_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    net_scan_button_ = gtk_button_new_with_label("Scan");
    net_connect_button_ = gtk_button_new_with_label("Connect…");
    auto* hidden_btn = gtk_button_new_with_label("Hidden…");
    net_forget_button_ = gtk_button_new_with_label("Forget");
    gtk_box_pack_start(GTK_BOX(wifi_btns), net_scan_button_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(wifi_btns), net_connect_button_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(wifi_btns), hidden_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(wifi_btns), net_forget_button_, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), wifi_btns, 0, row_++, 2, 1);

    auto* wifi_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(wifi_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(wifi_scroll, -1, 140);
    net_wifi_list_ = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(net_wifi_list_), GTK_SELECTION_SINGLE);
    gtk_container_add(GTK_CONTAINER(wifi_scroll), net_wifi_list_);
    gtk_grid_attach(GTK_GRID(grid), wifi_scroll, 0, row_++, 2, 1);

    auto* ip_hdr = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(ip_hdr), "<b>Interface IPv4 Configuration (/etc/rc.conf)</b>");
    gtk_label_set_xalign(GTK_LABEL(ip_hdr), 0);
    gtk_grid_attach(GTK_GRID(grid), ip_hdr, 0, row_++, 2, 1);

    net_iface_combo_ = gtk_combo_box_text_new();
    add(grid, "Interface", net_iface_combo_);

    auto* mode_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    net_dhcp_radio_ = gtk_radio_button_new_with_label(nullptr, "Automatic (DHCP)");
    net_static_radio_ = gtk_radio_button_new_with_label_from_widget(
        GTK_RADIO_BUTTON(net_dhcp_radio_), "Manual (Static)");
    gtk_box_pack_start(GTK_BOX(mode_box), net_dhcp_radio_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(mode_box), net_static_radio_, FALSE, FALSE, 0);
    add(grid, "IPv4 mode", mode_box);

    net_ip_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(net_ip_entry_), "192.168.1.50");
    add(grid, "IPv4 address", net_ip_entry_);

    net_mask_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(net_mask_entry_), "255.255.255.0");
    add(grid, "Subnet mask", net_mask_entry_);

    net_gw_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(net_gw_entry_), "192.168.1.1");
    add(grid, "Default gateway", net_gw_entry_);

    net_dns_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(net_dns_entry_), "Optional IPv4/IPv6 DNS server, e.g. 9.9.9.9");
    add(grid, "DNS server", net_dns_entry_);

    auto* v6_hdr = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(v6_hdr), "<b>Interface IPv6 Configuration (/etc/rc.conf)</b>");
    gtk_label_set_xalign(GTK_LABEL(v6_hdr), 0);
    gtk_grid_attach(GTK_GRID(grid), v6_hdr, 0, row_++, 2, 1);

    net_v6_mode_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(net_v6_mode_), "disabled", "Disabled");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(net_v6_mode_), "auto", "Automatic (SLAAC / accept_rtadv)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(net_v6_mode_), "static", "Manual (Static IPv6)");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(net_v6_mode_), "disabled");
    add(grid, "IPv6 mode", net_v6_mode_);

    net_v6_ip_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(net_v6_ip_entry_), "2001:db8::10");
    add(grid, "IPv6 address", net_v6_ip_entry_);

    net_v6_prefix_entry_ = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(net_v6_prefix_entry_), "64");
    add(grid, "Prefix length", net_v6_prefix_entry_);

    net_v6_gw_entry_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(net_v6_gw_entry_), "2001:db8::1");
    add(grid, "IPv6 gateway", net_v6_gw_entry_);

    net_apply_button_ = gtk_button_new_with_label("Apply Network Settings");
    gtk_grid_attach(GTK_GRID(grid), net_apply_button_, 0, row_++, 2, 1);

    auto update_static_sensitivity = [this]() {
      const bool is_static = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(net_static_radio_));
      const char* v6_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(net_v6_mode_));
      const bool v6_static = v6_id && std::string(v6_id) == "static";
      gtk_widget_set_sensitive(net_ip_entry_, is_static);
      gtk_widget_set_sensitive(net_mask_entry_, is_static);
      gtk_widget_set_sensitive(net_gw_entry_, is_static);
      gtk_widget_set_sensitive(net_dns_entry_, is_static || v6_static);
      gtk_widget_set_sensitive(net_v6_ip_entry_, v6_static);
      gtk_widget_set_sensitive(net_v6_prefix_entry_, v6_static);
      gtk_widget_set_sensitive(net_v6_gw_entry_, v6_static);
    };
    g_signal_connect(net_dhcp_radio_, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const bool is_static = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->net_static_radio_));
      const char* v6_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->net_v6_mode_));
      const bool v6_static = v6_id && std::string(v6_id) == "static";
      gtk_widget_set_sensitive(self->net_ip_entry_, is_static);
      gtk_widget_set_sensitive(self->net_mask_entry_, is_static);
      gtk_widget_set_sensitive(self->net_gw_entry_, is_static);
      gtk_widget_set_sensitive(self->net_dns_entry_, is_static || v6_static);
    }), this);
    g_signal_connect(net_v6_mode_, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const bool is_static = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->net_static_radio_));
      const char* v6_id = gtk_combo_box_get_active_id(combo);
      const bool v6_static = v6_id && std::string(v6_id) == "static";
      gtk_widget_set_sensitive(self->net_v6_ip_entry_, v6_static);
      gtk_widget_set_sensitive(self->net_v6_prefix_entry_, v6_static);
      gtk_widget_set_sensitive(self->net_v6_gw_entry_, v6_static);
      gtk_widget_set_sensitive(self->net_dns_entry_, is_static || v6_static);
    }), this);

    g_signal_connect(refresh_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Settings*>(data)->refresh_network_status();
    }), this);

    g_signal_connect(net_iface_combo_, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const char* id = gtk_combo_box_get_active_id(combo);
      if (id && *id) self->load_interface_rc_conf(id);
    }), this);

    g_signal_connect(net_scan_button_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const char* iface = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->net_wifi_iface_));
      if (!iface || !*iface) { self->fail("No wireless interface found."); return; }
      gtk_label_set_text(GTK_LABEL(self->status_), "Scanning for Wi-Fi networks...");
      self->run_net_helper("action=scan\ninterface=" + std::string(iface) + "\n",
          [self](bool ok, const std::string& out, const std::string& err) {
            if (!ok) {
              self->fail("Wi-Fi scan failed:\n" + (err.empty() ? "Authorization or scan failed." : err));
              gtk_label_set_text(GTK_LABEL(self->status_), "Wi-Fi scan failed.");
              return;
            }
            self->populate_wifi_scan_results(out);
            gtk_label_set_text(GTK_LABEL(self->status_), "Wi-Fi scan complete.");
          });
    }), this);

    g_signal_connect(net_connect_button_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->net_wifi_list_));
      if (!row) { self->fail("Select a Wi-Fi network from the list first, or click Hidden…"); return; }
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "scan-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->net_scan_results_.size()) return;
      self->prompt_connect_wifi(&self->net_scan_results_[static_cast<std::size_t>(idx)]);
    }), this);

    g_signal_connect(hidden_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Settings*>(data)->prompt_connect_wifi(nullptr);
    }), this);

    g_signal_connect(net_forget_button_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->net_wifi_list_));
      if (!row) { self->fail("Select a Wi-Fi network to forget."); return; }
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "scan-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->net_scan_results_.size()) return;
      const std::string ssid = self->net_scan_results_[static_cast<std::size_t>(idx)].ssid;
      const char* iface = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->net_wifi_iface_));
      std::string req = "action=forget-wifi\nssid_hex=" + midnight::hex_encode(ssid) + "\n";
      if (iface && *iface) req += "interface=" + std::string(iface) + "\n";
      self->run_net_helper(std::move(req), [self, ssid](bool ok, const std::string&, const std::string& err) {
        if (!ok) {
          self->fail("Could not forget network:\n" + err);
          return;
        }
        gtk_label_set_text(GTK_LABEL(self->status_),
            ("Removed " + midnight::sanitize_display_text(ssid) + " from /etc/wpa_supplicant.conf.").c_str());
      });
    }), this);

    g_signal_connect(net_apply_button_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const char* iface_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->net_iface_combo_));
      if (!iface_id || !*iface_id) { self->fail("No network interface selected."); return; }
      const std::string iface = iface_id;
      const bool is_wifi = iface.rfind("wlan", 0) == 0;
      const bool dhcp = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->net_dhcp_radio_));
      const char* v6_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->net_v6_mode_));
      const std::string v6_mode = v6_id ? v6_id : "disabled";
      std::string req = "action=set-interface\ninterface=" + iface +
          "\nis_wifi=" + (is_wifi ? "1" : "0") +
          "\ndhcp=" + (dhcp ? "1" : "0") +
          "\nipv6_mode=" + v6_mode + "\n";
      const std::string dns = gtk_entry_get_text(GTK_ENTRY(self->net_dns_entry_));
      if (!dhcp) {
        const std::string ip = gtk_entry_get_text(GTK_ENTRY(self->net_ip_entry_));
        const std::string mask = gtk_entry_get_text(GTK_ENTRY(self->net_mask_entry_));
        const std::string gw = gtk_entry_get_text(GTK_ENTRY(self->net_gw_entry_));
        if (!midnight::is_valid_ipv4(ip)) { self->fail("Invalid IPv4 address."); return; }
        if (!midnight::is_valid_netmask(mask)) { self->fail("Invalid subnet mask."); return; }
        if (!gw.empty() && !midnight::is_valid_ipv4(gw)) { self->fail("Invalid default gateway."); return; }
        req += "ip=" + ip + "\nnetmask=" + mask + "\n";
        if (!gw.empty()) req += "gateway=" + gw + "\n";
      }
      if (v6_mode == "static") {
        const std::string v6_ip = gtk_entry_get_text(GTK_ENTRY(self->net_v6_ip_entry_));
        const std::string v6_pfx = gtk_entry_get_text(GTK_ENTRY(self->net_v6_prefix_entry_));
        const std::string v6_gw = gtk_entry_get_text(GTK_ENTRY(self->net_v6_gw_entry_));
        if (!midnight::is_valid_ipv6(v6_ip)) { self->fail("Invalid IPv6 address."); return; }
        if (!v6_pfx.empty() && !midnight::is_valid_ipv6_prefixlen(v6_pfx)) {
          self->fail("Invalid IPv6 prefix length (must be 1 to 128).");
          return;
        }
        if (!v6_gw.empty() && !midnight::is_valid_ipv6(v6_gw)) { self->fail("Invalid IPv6 gateway."); return; }
        req += "ipv6_ip=" + v6_ip + "\n";
        if (!v6_pfx.empty()) req += "ipv6_prefix=" + v6_pfx + "\n";
        if (!v6_gw.empty()) req += "ipv6_gw=" + v6_gw + "\n";
      }
      if ((!dhcp || v6_mode == "static") && !dns.empty()) {
        if (!midnight::is_valid_ip(dns)) { self->fail("Invalid DNS server (must be IPv4 or IPv6)."); return; }
        req += "dns=" + dns + "\n";
      }
      gtk_label_set_text(GTK_LABEL(self->status_), ("Applying network configuration for " + iface + "...").c_str());
      self->run_net_helper(std::move(req), [self, iface](bool ok, const std::string&, const std::string& err) {
        if (!ok) {
          self->fail("Could not apply network settings:\n" + (err.empty() ? "Authorization or netif failed." : err));
          gtk_label_set_text(GTK_LABEL(self->status_), "Network configuration failed.");
          return;
        }
        self->refresh_network_status();
        gtk_label_set_text(GTK_LABEL(self->status_), ("Network settings applied to " + iface + ".").c_str());
      });
    }), this);

    refresh_network_status();
    update_static_sensitivity();
    populate_wifi_scan_results("");
  }

  void refresh_sound_mixer(int unit) {
    snd_reloading_ = true;
    snd_current_unit_ = unit;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(snd_rec_combo_));
    auto* children = gtk_container_get_children(GTK_CONTAINER(snd_channels_box_));
    for (auto* p = children; p; p = p->next) gtk_widget_destroy(GTK_WIDGET(p->data));
    g_list_free(children);

    auto channels = midnight::read_mixer_channels(unit);
    if (!channels) {
      auto* err = gtk_label_new(channels.error().c_str());
      gtk_label_set_xalign(GTK_LABEL(err), 0);
      gtk_box_pack_start(GTK_BOX(snd_channels_box_), err, FALSE, FALSE, 0);
      gtk_widget_set_sensitive(snd_rec_combo_, FALSE);
      gtk_widget_show_all(snd_channels_box_);
      snd_reloading_ = false;
      return;
    }

    std::string active_rec_id;
    for (const auto& ch : *channels) {
      if (ch.is_rec_source) {
        const std::string id = std::to_string(ch.id) + ":" + ch.name;
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(snd_rec_combo_), id.c_str(),
            (ch.label + " (" + ch.name + ")").c_str());
        if (ch.is_active_rec && active_rec_id.empty()) active_rec_id = id;
      }

      auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
      auto* lbl = gtk_label_new((ch.label + " (" + ch.name + ")").c_str());
      gtk_label_set_xalign(GTK_LABEL(lbl), 0);
      gtk_widget_set_size_request(lbl, 170, -1);

      auto* scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
      gtk_scale_set_digits(GTK_SCALE(scale), 0);
      gtk_scale_set_value_pos(GTK_SCALE(scale), GTK_POS_RIGHT);
      gtk_range_set_value(GTK_RANGE(scale), (ch.left + ch.right) / 2.0);
      gtk_widget_set_hexpand(scale, TRUE);

      g_object_set_data(G_OBJECT(scale), "mixer-channel", GINT_TO_POINTER(ch.id));
      g_object_set_data_full(G_OBJECT(scale), "mixer-channel-name", g_strdup(ch.name.c_str()), g_free);
      g_signal_connect(scale, "value-changed", G_CALLBACK(+[](GtkRange* range, gpointer data) {
        auto* self = static_cast<Settings*>(data);
        if (self->snd_reloading_) return;
        const int ch_id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(range), "mixer-channel"));
        const char* ch_name = static_cast<const char*>(g_object_get_data(G_OBJECT(range), "mixer-channel-name"));
        const int val = static_cast<int>(std::lround(gtk_range_get_value(range)));
        if (auto r = midnight::set_mixer_channel_level(ch_id, val, val, self->snd_current_unit_); !r) {
          gtk_label_set_text(GTK_LABEL(self->status_), r.error().c_str());
        } else if (ch_name) {
          (void)midnight::save_sound_channel_pref(self->snd_current_unit_, ch_name, val);
        }
      }), this);

      gtk_box_pack_start(GTK_BOX(row), lbl, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(row), scale, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(snd_channels_box_), row, FALSE, FALSE, 0);
    }

    if (!active_rec_id.empty()) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(snd_rec_combo_), active_rec_id.c_str());
      gtk_widget_set_sensitive(snd_rec_combo_, TRUE);
    } else {
      gtk_widget_set_sensitive(snd_rec_combo_, FALSE);
    }
    gtk_widget_show_all(snd_channels_box_);
    snd_reloading_ = false;
  }

  void refresh_sound_devices() {
    snd_reloading_ = true;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(snd_device_combo_));
    auto devs = midnight::list_pcm_devices();
    int default_unit = -1;
    if (devs && !devs->empty()) {
      for (const auto& d : *devs) {
        std::string label = midnight::sanitize_display_text(d.name + ": " + d.description);
        if (d.is_default) {
          label += " [default]";
          default_unit = d.unit;
        }
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(snd_device_combo_),
            std::to_string(d.unit).c_str(), label.c_str());
      }
      if (default_unit >= 0) {
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(snd_device_combo_), std::to_string(default_unit).c_str());
      } else {
        gtk_combo_box_set_active(GTK_COMBO_BOX(snd_device_combo_), 0);
        default_unit = devs->front().unit;
      }
      gtk_widget_set_sensitive(snd_apply_btn_, devs->size() > 1);
    } else {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(snd_device_combo_), "-1", "Default OSS mixer (/dev/mixer)");
      gtk_combo_box_set_active(GTK_COMBO_BOX(snd_device_combo_), 0);
      gtk_widget_set_sensitive(snd_apply_btn_, FALSE);
    }
    snd_reloading_ = false;
    refresh_sound_mixer(default_unit);
  }

  void sound_page(GtkWidget* grid) {
    auto* help = gtk_label_new("Select the default OSS audio device, recording input source, and mixer channel levels.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    gtk_grid_attach(GTK_GRID(grid), help, 0, row_++, 2, 1);

    snd_device_combo_ = gtk_combo_box_text_new();
    add(grid, "Audio device", snd_device_combo_);

    auto* dev_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    snd_apply_btn_ = gtk_button_new_with_label("Set as system default");
    auto* snd_refresh_btn = gtk_button_new_with_label("Refresh");
    gtk_box_pack_start(GTK_BOX(dev_btns), snd_apply_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(dev_btns), snd_refresh_btn, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), dev_btns, 0, row_++, 2, 1);

    snd_rec_combo_ = gtk_combo_box_text_new();
    add(grid, "Input / recording source", snd_rec_combo_);

    auto* mix_hdr = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(mix_hdr), "<b>Mixer Channels</b>");
    gtk_label_set_xalign(GTK_LABEL(mix_hdr), 0);
    gtk_grid_attach(GTK_GRID(grid), mix_hdr, 0, row_++, 2, 1);

    snd_channels_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_hexpand(snd_channels_box_, TRUE);
    gtk_grid_attach(GTK_GRID(grid), snd_channels_box_, 0, row_++, 2, 1);

    g_signal_connect(snd_refresh_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Settings*>(data)->refresh_sound_devices();
    }), this);

    g_signal_connect(snd_device_combo_, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      if (self->snd_reloading_) return;
      const char* id = gtk_combo_box_get_active_id(combo);
      if (id && *id) self->refresh_sound_mixer(std::atoi(id));
    }), this);

    g_signal_connect(snd_rec_combo_, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      if (self->snd_reloading_) return;
      const char* id = gtk_combo_box_get_active_id(combo);
      if (!id || !*id) return;
      const std::string spec = id;
      const auto colon = spec.find(':');
      const int ch_id = std::atoi(spec.c_str());
      const std::string ch_name = colon != std::string::npos ? spec.substr(colon + 1) : "";
      if (auto r = midnight::set_mixer_recording_source(ch_id, self->snd_current_unit_); !r) {
        self->fail("Could not switch recording source: " + r.error());
      } else {
        if (!ch_name.empty()) (void)midnight::save_sound_rec_source_pref(self->snd_current_unit_, ch_name);
        gtk_label_set_text(GTK_LABEL(self->status_), "Recording input source updated and saved.");
      }
    }), this);

    g_signal_connect(snd_apply_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->snd_device_combo_));
      if (!id || !*id || std::atoi(id) < 0) return;
      const std::string unit = id;
      gtk_label_set_text(GTK_LABEL(self->status_), ("Setting default audio unit to pcm" + unit + "...").c_str());
      self->run_helper(MIDNIGHT_WM_DEVICE_HELPER, "action=set-sound-unit\nunit=" + unit + "\n",
          [self, unit](bool ok, const std::string&, const std::string& err) {
            if (!ok) {
              self->fail("Could not set default sound device:\n" + err);
              return;
            }
            self->refresh_sound_devices();
            gtk_label_set_text(GTK_LABEL(self->status_),
                ("Default audio device set to pcm" + unit + " and saved to /etc/sysctl.conf.").c_str());
          },
          [self](bool busy) {
            gtk_widget_set_sensitive(self->snd_apply_btn_, !busy);
          });
    }), this);

    refresh_sound_devices();
  }

  void populate_bt_list(const std::string& output, const char* tag) {
    auto* children = gtk_container_get_children(GTK_CONTAINER(bt_list_));
    for (auto* p = children; p; p = p->next) gtk_widget_destroy(GTK_WIDGET(p->data));
    g_list_free(children);
    bt_entries_.clear();

    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
      if (line.empty()) continue;
      midnight::BluetoothScanEntry entry;
      std::istringstream fields(line);
      std::string field;
      while (std::getline(fields, field, '\t')) {
        const auto eq = field.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = field.substr(0, eq);
        const std::string v = field.substr(eq + 1);
        if (k == "addr") entry.bd_addr = v;
        else if (k == "name_hex") {
          if (auto dec = midnight::hex_decode(v)) entry.name = *dec;
        }
      }
      if (midnight::is_valid_bd_addr(entry.bd_addr)) bt_entries_.push_back(std::move(entry));
    }

    if (bt_entries_.empty()) {
      auto* empty = gtk_label_new("No Bluetooth devices found. Click Scan or Load Paired.");
      gtk_label_set_xalign(GTK_LABEL(empty), 0);
      gtk_list_box_insert(GTK_LIST_BOX(bt_list_), empty, -1);
      gtk_widget_show_all(bt_list_);
      return;
    }

    for (std::size_t i = 0; i < bt_entries_.size(); ++i) {
      const auto& e = bt_entries_[i];
      auto* row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      gtk_container_set_border_width(GTK_CONTAINER(row_box), 4);
      const std::string shown_name = e.name.empty() ? "(Unnamed device)" : midnight::sanitize_display_text(e.name);
      auto* name_lbl = gtk_label_new(shown_name.c_str());
      gtk_label_set_xalign(GTK_LABEL(name_lbl), 0);
      auto* meta_lbl = gtk_label_new((e.bd_addr + "  ·  " + tag).c_str());
      gtk_box_pack_start(GTK_BOX(row_box), name_lbl, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(row_box), meta_lbl, FALSE, FALSE, 0);
      auto* row = gtk_list_box_row_new();
      gtk_container_add(GTK_CONTAINER(row), row_box);
      g_object_set_data(G_OBJECT(row), "bt-index", GINT_TO_POINTER(static_cast<int>(i)));
      gtk_list_box_insert(GTK_LIST_BOX(bt_list_), row, -1);
    }
    gtk_widget_show_all(bt_list_);
  }

  void bluetooth_page(GtkWidget* grid, const std::vector<std::string>& adapters) {
    auto* top_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto* help = gtk_label_new("Scan, pair, and connect Bluetooth devices through hccontrol and hcsecd.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    bt_spinner_ = gtk_spinner_new();
    gtk_box_pack_start(GTK_BOX(top_bar), help, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(top_bar), bt_spinner_, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), top_bar, 0, row_++, 2, 1);

    bt_adapter_combo_ = gtk_combo_box_text_new();
    for (const auto& a : adapters) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(bt_adapter_combo_), a.c_str(), a.c_str());
    if (auto prefs = midnight::load_bluetooth_prefs(); prefs && !prefs->preferred_adapter.empty()) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(bt_adapter_combo_), prefs->preferred_adapter.c_str());
    }
    if (gtk_combo_box_get_active(GTK_COMBO_BOX(bt_adapter_combo_)) < 0) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(bt_adapter_combo_), 0);
    }
    g_signal_connect(bt_adapter_combo_, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer) {
      const char* id = gtk_combo_box_get_active_id(combo);
      if (!id || !*id) return;
      auto prefs = midnight::load_bluetooth_prefs().value_or(midnight::BluetoothPrefs{});
      prefs.preferred_adapter = id;
      (void)midnight::save_bluetooth_prefs(prefs);
    }), nullptr);
    add(grid, "Bluetooth adapter", bt_adapter_combo_);

    auto* btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    bt_scan_btn_ = gtk_button_new_with_label("Scan");
    bt_paired_btn_ = gtk_button_new_with_label("Load Paired");
    bt_pair_btn_ = gtk_button_new_with_label("Pair…");
    bt_connect_btn_ = gtk_button_new_with_label("Connect");
    bt_disconnect_btn_ = gtk_button_new_with_label("Disconnect");
    bt_forget_btn_ = gtk_button_new_with_label("Forget");
    for (auto* b : {bt_scan_btn_, bt_paired_btn_, bt_pair_btn_, bt_connect_btn_, bt_disconnect_btn_, bt_forget_btn_}) {
      gtk_box_pack_start(GTK_BOX(btns), b, FALSE, FALSE, 0);
    }
    gtk_grid_attach(GTK_GRID(grid), btns, 0, row_++, 2, 1);

    auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, -1, 180);
    bt_list_ = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(bt_list_), GTK_SELECTION_SINGLE);
    gtk_container_add(GTK_CONTAINER(scroll), bt_list_);
    gtk_grid_attach(GTK_GRID(grid), scroll, 0, row_++, 2, 1);

    auto selected_bt = [this]() -> const midnight::BluetoothScanEntry* {
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(bt_list_));
      if (!row) return nullptr;
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "bt-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= bt_entries_.size()) return nullptr;
      return &bt_entries_[static_cast<std::size_t>(idx)];
    };

    g_signal_connect(bt_scan_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const char* node = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->bt_adapter_combo_));
      if (!node || !*node) return;
      gtk_label_set_text(GTK_LABEL(self->status_), "Scanning for Bluetooth devices...");
      self->run_device_helper("action=bt-scan\nnode=" + std::string(node) + "\n",
          [self](bool ok, const std::string& out, const std::string& err) {
            if (!ok) { self->fail("Bluetooth scan failed:\n" + err); return; }
            self->populate_bt_list(out, "Discovered");
            gtk_label_set_text(GTK_LABEL(self->status_), "Bluetooth scan complete.");
          });
    }), this);

    g_signal_connect(bt_paired_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      self->run_device_helper("action=bt-list-paired\n",
          [self](bool ok, const std::string& out, const std::string& err) {
            if (!ok) { self->fail("Could not load paired devices:\n" + err); return; }
            self->populate_bt_list(out, "Paired");
            gtk_label_set_text(GTK_LABEL(self->status_), "Loaded paired Bluetooth devices.");
          });
    }), this);

    g_signal_connect(bt_pair_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->bt_list_));
      if (!row) { self->fail("Select a Bluetooth device to pair."); return; }
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "bt-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->bt_entries_.size()) return;
      const auto entry = self->bt_entries_[static_cast<std::size_t>(idx)];
      const char* node = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->bt_adapter_combo_));
      if (!node || !*node) return;

      auto* dialog = gtk_dialog_new_with_buttons("Pair Bluetooth Device", GTK_WINDOW(self->window_),
          GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Pair & Connect", GTK_RESPONSE_ACCEPT, nullptr);
      auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
      auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
      gtk_container_set_border_width(GTK_CONTAINER(box), 12);
      gtk_container_add(GTK_CONTAINER(area), box);
      auto* lbl = gtk_label_new(("PIN code for " + entry.bd_addr + " (leave empty for no PIN):").c_str());
      auto* pin_entry = gtk_entry_new();
      gtk_entry_set_text(GTK_ENTRY(pin_entry), "0000");
      gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(box), pin_entry, FALSE, FALSE, 0);
      gtk_widget_show_all(dialog);
      const int resp = gtk_dialog_run(GTK_DIALOG(dialog));
      const std::string pin = gtk_entry_get_text(GTK_ENTRY(pin_entry));
      gtk_widget_destroy(dialog);
      if (resp != GTK_RESPONSE_ACCEPT) return;
      if (!midnight::is_valid_bt_pin(pin)) { self->fail("Invalid PIN (max 16 printable ASCII chars)."); return; }

      std::string req = "action=bt-pair\nnode=" + std::string(node) +
          "\naddr=" + entry.bd_addr +
          "\nname_hex=" + midnight::hex_encode(entry.name) +
          "\npin_hex=" + midnight::hex_encode(pin) + "\n";
      self->run_device_helper(req, [self, entry](bool ok, const std::string&, const std::string& err) {
        if (!ok) { self->fail("Bluetooth pairing failed:\n" + err); return; }
        gtk_label_set_text(GTK_LABEL(self->status_), ("Paired and connected to " + entry.bd_addr + ".").c_str());
      });
    }), this);

    g_signal_connect(bt_connect_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->bt_list_));
      if (!row) { self->fail("Select a Bluetooth device."); return; }
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "bt-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->bt_entries_.size()) return;
      const auto entry = self->bt_entries_[static_cast<std::size_t>(idx)];
      const char* node = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->bt_adapter_combo_));
      if (!node || !*node) return;
      self->run_device_helper("action=bt-connect\nnode=" + std::string(node) + "\naddr=" + entry.bd_addr + "\n",
          [self, entry](bool ok, const std::string&, const std::string& err) {
            if (!ok) { self->fail("Bluetooth connect failed:\n" + err); return; }
            gtk_label_set_text(GTK_LABEL(self->status_), ("Connected to " + entry.bd_addr + ".").c_str());
          });
    }), this);

    g_signal_connect(bt_disconnect_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->bt_list_));
      if (!row) { self->fail("Select a Bluetooth device."); return; }
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "bt-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->bt_entries_.size()) return;
      const auto entry = self->bt_entries_[static_cast<std::size_t>(idx)];
      const char* node = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->bt_adapter_combo_));
      if (!node || !*node) return;
      self->run_device_helper("action=bt-disconnect\nnode=" + std::string(node) + "\naddr=" + entry.bd_addr + "\n",
          [self, entry](bool ok, const std::string&, const std::string& err) {
            if (!ok) { self->fail("Bluetooth disconnect failed:\n" + err); return; }
            gtk_label_set_text(GTK_LABEL(self->status_), ("Disconnected " + entry.bd_addr + ".").c_str());
          });
    }), this);

    g_signal_connect(bt_forget_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->bt_list_));
      if (!row) { self->fail("Select a Bluetooth device."); return; }
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "bt-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->bt_entries_.size()) return;
      const auto entry = self->bt_entries_[static_cast<std::size_t>(idx)];
      self->run_device_helper("action=bt-unpair\naddr=" + entry.bd_addr + "\n",
          [self, entry](bool ok, const std::string&, const std::string& err) {
            if (!ok) { self->fail("Could not forget Bluetooth device:\n" + err); return; }
            gtk_label_set_text(GTK_LABEL(self->status_), ("Removed " + entry.bd_addr + " from hcsecd.conf.").c_str());
          });
    }), this);

    (void)selected_bt;
    populate_bt_list("", "");
  }

  static bool run_xrandr(const std::vector<std::string>& args, std::string& out, std::string& err_msg) {
    gchar* xrandr_bin = g_find_program_in_path("xrandr");
    if (!xrandr_bin) {
      err_msg = "xrandr was not found in PATH.";
      return false;
    }
    std::vector<gchar*> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(xrandr_bin);
    for (const auto& a : args) argv.push_back(const_cast<gchar*>(a.c_str()));
    argv.push_back(nullptr);

    GError* error = nullptr;
    gchar* stdout_buf = nullptr;
    gchar* stderr_buf = nullptr;
    gint exit_status = 0;
    const gboolean spawned = g_spawn_sync(nullptr, argv.data(), nullptr, G_SPAWN_DEFAULT,
        nullptr, nullptr, &stdout_buf, &stderr_buf, &exit_status, &error);
    g_free(xrandr_bin);
    if (!spawned) {
      err_msg = error ? error->message : "Failed to run xrandr.";
      g_clear_error(&error);
      return false;
    }
    out = stdout_buf ? stdout_buf : "";
    err_msg = stderr_buf ? stderr_buf : "";
    g_free(stdout_buf);
    g_free(stderr_buf);
    return exit_status == 0;
  }

  const midnight::DisplayOutput* selected_display_output() const {
    const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(disp_output_combo_));
    if (!id || !*id) return nullptr;
    for (const auto& o : disp_outputs_) {
      if (o.name == id) return &o;
    }
    return nullptr;
  }

  void populate_display_rates(const midnight::DisplayOutput& out, const std::string& res_id) {
    disp_reloading_ = true;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(disp_rate_combo_));
    std::string active_rate;
    std::string pref_rate;
    for (const auto& m : out.modes) {
      if (m.resolution() != res_id) continue;
      for (const auto& r : m.rates) {
        std::string label = r.text + " Hz";
        if (r.preferred) label += " (preferred)";
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_rate_combo_), r.text.c_str(), label.c_str());
        if (r.current && active_rate.empty()) active_rate = r.text;
        if (r.preferred && pref_rate.empty()) pref_rate = r.text;
      }
      break;
    }
    if (!active_rate.empty()) gtk_combo_box_set_active_id(GTK_COMBO_BOX(disp_rate_combo_), active_rate.c_str());
    else if (!pref_rate.empty()) gtk_combo_box_set_active_id(GTK_COMBO_BOX(disp_rate_combo_), pref_rate.c_str());
    else gtk_combo_box_set_active(GTK_COMBO_BOX(disp_rate_combo_), 0);
    disp_reloading_ = false;
  }

  void load_display_output_controls(const midnight::DisplayOutput& out) {
    disp_reloading_ = true;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(disp_enabled_check_), out.active);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(disp_primary_check_), out.primary);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(disp_rotate_combo_), out.rotation.c_str());
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(disp_x_spin_), out.x);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(disp_y_spin_), out.y);

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(disp_mode_combo_));
    std::string cur_res;
    for (const auto& m : out.modes) {
      const std::string res = m.resolution();
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_mode_combo_), res.c_str(), res.c_str());
      if (m.current && cur_res.empty()) cur_res = res;
    }
    if (!cur_res.empty()) gtk_combo_box_set_active_id(GTK_COMBO_BOX(disp_mode_combo_), cur_res.c_str());
    else if (!out.modes.empty()) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(disp_mode_combo_), 0);
      cur_res = out.modes.front().resolution();
    }
    disp_reloading_ = false;
    if (!cur_res.empty()) populate_display_rates(out, cur_res);

    const bool only_one = disp_outputs_.size() <= 1;
    gtk_widget_set_sensitive(disp_enabled_check_, !only_one);
    const bool en = out.active;
    for (auto* w : {disp_primary_check_, disp_mode_combo_, disp_rate_combo_,
                    disp_rotate_combo_, disp_x_spin_, disp_y_spin_}) {
      gtk_widget_set_sensitive(w, en);
    }
  }

  void refresh_displays() {
    disp_reloading_ = true;
    const char* prev_id_c = gtk_combo_box_get_active_id(GTK_COMBO_BOX(disp_output_combo_));
    const std::string prev_id = prev_id_c ? prev_id_c : "";
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(disp_output_combo_));
    disp_outputs_.clear();

    std::string out, err;
    if (!run_xrandr({"--query"}, out, err)) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_output_combo_), "", "xrandr unavailable");
      gtk_combo_box_set_active(GTK_COMBO_BOX(disp_output_combo_), 0);
      gtk_widget_set_sensitive(disp_apply_btn_, FALSE);
      disp_reloading_ = false;
      return;
    }

    for (auto& o : midnight::parse_xrandr_query(out)) {
      if (o.connected) disp_outputs_.push_back(std::move(o));
    }
    if (disp_outputs_.empty()) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_output_combo_), "", "No connected displays");
      gtk_combo_box_set_active(GTK_COMBO_BOX(disp_output_combo_), 0);
      gtk_widget_set_sensitive(disp_apply_btn_, FALSE);
      disp_reloading_ = false;
      return;
    }

    gtk_widget_set_sensitive(disp_apply_btn_, TRUE);
    for (const auto& o : disp_outputs_) {
      std::string label = midnight::sanitize_display_text(o.name);
      if (o.active) label += " (" + std::to_string(o.width) + "x" + std::to_string(o.height) + ")";
      if (o.primary) label += " [primary]";
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_output_combo_), o.name.c_str(), label.c_str());
    }
    disp_reloading_ = false;

    if (!prev_id.empty()) gtk_combo_box_set_active_id(GTK_COMBO_BOX(disp_output_combo_), prev_id.c_str());
    if (gtk_combo_box_get_active(GTK_COMBO_BOX(disp_output_combo_)) < 0) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(disp_output_combo_), 0);
    }
    if (const auto* sel = selected_display_output()) load_display_output_controls(*sel);
  }

  bool confirm_display_changes() {
    auto* dialog = gtk_message_dialog_new(GTK_WINDOW(window_), GTK_DIALOG_MODAL,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Keep these display settings?");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Reverting to previous display settings in 15 seconds.");
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Revert", GTK_RESPONSE_CANCEL,
        "_Keep Changes", GTK_RESPONSE_ACCEPT, nullptr);

    struct Countdown {
      GtkWidget* dlg;
      int remaining{15};
    } cd{dialog, 15};

    const guint timer_id = g_timeout_add_seconds(1, +[](gpointer data) -> gboolean {
      auto* c = static_cast<Countdown*>(data);
      --c->remaining;
      if (c->remaining <= 0) {
        gtk_dialog_response(GTK_DIALOG(c->dlg), GTK_RESPONSE_CANCEL);
        return G_SOURCE_REMOVE;
      }
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(c->dlg),
          "Reverting to previous display settings in %d seconds.", c->remaining);
      return G_SOURCE_CONTINUE;
    }, &cd);

    const int resp = gtk_dialog_run(GTK_DIALOG(dialog));
    g_source_remove(timer_id);
    gtk_widget_destroy(dialog);
    return resp == GTK_RESPONSE_ACCEPT;
  }

  void display_page(GtkWidget* grid) {
    auto* help = gtk_label_new("Configure screen resolution, refresh rate, rotation, and monitor position via RandR.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    gtk_grid_attach(GTK_GRID(grid), help, 0, row_++, 2, 1);

    disp_output_combo_ = gtk_combo_box_text_new();
    add(grid, "Display output", disp_output_combo_);

    disp_enabled_check_ = gtk_check_button_new_with_label("Enable this display");
    gtk_grid_attach(GTK_GRID(grid), disp_enabled_check_, 0, row_++, 2, 1);

    disp_primary_check_ = gtk_check_button_new_with_label("Set as primary display");
    gtk_grid_attach(GTK_GRID(grid), disp_primary_check_, 0, row_++, 2, 1);

    disp_mode_combo_ = gtk_combo_box_text_new();
    add(grid, "Resolution", disp_mode_combo_);

    disp_rate_combo_ = gtk_combo_box_text_new();
    add(grid, "Refresh rate", disp_rate_combo_);

    disp_rotate_combo_ = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_rotate_combo_), "normal", "Normal (0°)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_rotate_combo_), "left", "Left (90° CCW)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_rotate_combo_), "right", "Right (90° CW)");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(disp_rotate_combo_), "inverted", "Inverted (180°)");
    add(grid, "Rotation", disp_rotate_combo_);

    auto* pos_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    disp_x_spin_ = gtk_spin_button_new_with_range(0, 32767, 1);
    disp_y_spin_ = gtk_spin_button_new_with_range(0, 32767, 1);
    gtk_box_pack_start(GTK_BOX(pos_box), gtk_label_new("X:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pos_box), disp_x_spin_, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(pos_box), gtk_label_new("Y:"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pos_box), disp_y_spin_, TRUE, TRUE, 0);
    add(grid, "Position", pos_box);

    auto* btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    disp_apply_btn_ = gtk_button_new_with_label("Apply Display Settings");
    auto* disp_refresh_btn = gtk_button_new_with_label("Refresh");
    gtk_box_pack_start(GTK_BOX(btns), disp_apply_btn_, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(btns), disp_refresh_btn, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), btns, 0, row_++, 2, 1);

    g_signal_connect(disp_refresh_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Settings*>(data)->refresh_displays();
    }), this);

    g_signal_connect(disp_output_combo_, "changed", G_CALLBACK(+[](GtkComboBox*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      if (self->disp_reloading_) return;
      if (const auto* sel = self->selected_display_output()) self->load_display_output_controls(*sel);
    }), this);

    g_signal_connect(disp_mode_combo_, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      if (self->disp_reloading_) return;
      const char* res = gtk_combo_box_get_active_id(combo);
      const auto* sel = self->selected_display_output();
      if (sel && res && *res) self->populate_display_rates(*sel, res);
    }), this);

    g_signal_connect(disp_enabled_check_, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const bool en = gtk_toggle_button_get_active(b);
      for (auto* w : {self->disp_primary_check_, self->disp_mode_combo_, self->disp_rate_combo_,
                      self->disp_rotate_combo_, self->disp_x_spin_, self->disp_y_spin_}) {
        gtk_widget_set_sensitive(w, en);
      }
    }), this);

    g_signal_connect(disp_apply_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const auto* cur = self->selected_display_output();
      if (!cur) return;

      midnight::DisplayApplyRequest prev;
      prev.output = cur->name;
      prev.enabled = cur->active;
      prev.primary = cur->primary;
      prev.rotation = cur->rotation;
      prev.x = cur->x;
      prev.y = cur->y;
      prev.set_position = cur->active;
      for (const auto& m : cur->modes) {
        if (m.current) {
          prev.mode = m.resolution();
          for (const auto& r : m.rates) {
            if (r.current) { prev.rate = r.text; break; }
          }
          break;
        }
      }

      midnight::DisplayApplyRequest next;
      next.output = cur->name;
      next.enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->disp_enabled_check_));
      next.primary = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->disp_primary_check_));
      const char* mode_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->disp_mode_combo_));
      const char* rate_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->disp_rate_combo_));
      const char* rot_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(self->disp_rotate_combo_));
      if (mode_id) next.mode = mode_id;
      if (rate_id) next.rate = rate_id;
      next.rotation = rot_id ? rot_id : "normal";
      next.x = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->disp_x_spin_));
      next.y = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(self->disp_y_spin_));
      next.set_position = true;

      auto args = midnight::build_xrandr_args(next);
      if (!args) { self->fail(args.error()); return; }
      std::string out;
      std::string err;
      if (!run_xrandr(*args, out, err)) {
        self->fail("Could not apply display settings:\n" + err);
        return;
      }

      if (!self->confirm_display_changes()) {
        if (auto rev_args = midnight::build_xrandr_args(prev)) {
          (void)run_xrandr(*rev_args, out, err);
        }
        self->refresh_displays();
        gtk_label_set_text(GTK_LABEL(self->status_), "Display settings reverted.");
      } else {
        if (auto saved = midnight::save_display_setting(next); !saved) {
          self->fail("Applied display settings, but could not save displays.ini:\n" + saved.error());
        } else {
          gtk_label_set_text(GTK_LABEL(self->status_),
              ("Display settings applied and saved for " + cur->name + ".").c_str());
        }
        self->refresh_displays();
      }
    }), this);

    refresh_displays();
  }

  void shortcut_page(GtkWidget* grid) {
    auto* help = gtk_label_new("Type a shortcut such as Ctrl+Alt+Left or Super+D. Use None to disable it. Changes apply to the running desktop after Apply.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    gtk_grid_attach(GTK_GRID(grid), help, 0, row_++, 2, 1);
    const auto defaults = midnight::default_shortcuts();
    for (std::size_t i = 0; i < shortcut_entries_.size(); ++i) {
      const auto action = static_cast<midnight::ShortcutAction>(i);
      auto* widget = gtk_entry_new();
      char* configured = g_key_file_get_string(file_.get(), "Shortcuts", midnight::shortcut_key(action), nullptr);
      const auto value = configured ? std::string(configured) : midnight::format_shortcut(defaults[i]);
      g_free(configured);
      gtk_entry_set_text(GTK_ENTRY(widget), value.c_str());
      gtk_widget_set_tooltip_text(widget, "Ctrl, Alt, Super and Shift modifiers; letters, digits, F1-F35, arrows, Tab, and common navigation keys. None disables.");
      add(grid, midnight::shortcut_label(action), widget);
      shortcut_entries_[i] = widget;
      g_signal_connect(widget, "changed", G_CALLBACK(+[](GtkEditable* editable, gpointer data) {
        auto* self = static_cast<Settings*>(data);
        for (std::size_t index = 0; index < self->shortcut_entries_.size(); ++index)
          if (self->shortcut_entries_[index] == GTK_WIDGET(editable)) self->shortcut_changed_[index] = true;
      }), this);
    }
    auto* reset = gtk_button_new_with_label("Reset shortcuts to defaults");
    gtk_grid_attach(GTK_GRID(grid), reset, 0, row_++, 2, 1);
    g_signal_connect(reset, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const auto defaults = midnight::default_shortcuts();
      for (std::size_t i = 0; i < self->shortcut_entries_.size(); ++i) {
        gtk_entry_set_text(GTK_ENTRY(self->shortcut_entries_[i]), midnight::format_shortcut(defaults[i]).c_str());
        self->shortcut_changed_[i] = true;
      }
    }), this);
  }

  std::expected<midnight::Shortcuts, std::string> edited_shortcuts() const {
    midnight::Shortcuts shortcuts{};
    for (std::size_t i = 0; i < shortcuts.size(); ++i) {
      const auto action = static_cast<midnight::ShortcutAction>(i);
      const auto parsed = midnight::parse_shortcut(gtk_entry_get_text(GTK_ENTRY(shortcut_entries_[i])));
      if (!parsed) return std::unexpected(std::string(midnight::shortcut_label(action)) + ": " + parsed.error());
      shortcuts[i] = *parsed;
    }
    for (std::size_t i = 0; i < shortcuts.size(); ++i)
      for (std::size_t j = i + 1; j < shortcuts.size(); ++j)
        if (shortcuts[i] && shortcuts[i] == shortcuts[j])
          return std::unexpected(std::string(midnight::shortcut_label(static_cast<midnight::ShortcutAction>(i))) +
              " conflicts with " + midnight::shortcut_label(static_cast<midnight::ShortcutAction>(j)));
    return shortcuts;
  }

  static std::vector<std::filesystem::path> startup_roots() {
    std::vector<std::filesystem::path> roots{g_get_user_config_dir()};
    for (auto dirs = g_get_system_config_dirs(); dirs && *dirs; ++dirs) roots.emplace_back(*dirs);
    return roots;
  }

  void refresh_startup_applications() {
    auto* children = gtk_container_get_children(GTK_CONTAINER(startup_list_));
    for (auto* item = children; item; item = item->next) gtk_widget_destroy(GTK_WIDGET(item->data));
    g_list_free(children);
    const auto applications = midnight::startup_applications(startup_roots());
    if (applications.empty()) {
      auto* empty = gtk_label_new("No startup applications were found.");
      gtk_label_set_xalign(GTK_LABEL(empty), 0);
      gtk_box_pack_start(GTK_BOX(startup_list_), empty, FALSE, FALSE, 0);
    }
    for (const auto& application : applications) {
      auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      auto* check = gtk_check_button_new();
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), application.enabled);
      gtk_widget_set_sensitive(check, application.available);
      gtk_widget_set_tooltip_text(check, application.available ?
          "Start this application at the next login" : "This entry does not apply to Midnight Workspace");
      auto* details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      auto* name = gtk_label_new(application.name.c_str());
      gtk_label_set_xalign(GTK_LABEL(name), 0);
      gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
      gtk_widget_set_tooltip_text(name, application.name.c_str());
      auto* command = gtk_label_new((application.command + "  ·  " +
          (application.user_entry ? "User" : "System")).c_str());
      gtk_label_set_xalign(GTK_LABEL(command), 0);
      gtk_label_set_ellipsize(GTK_LABEL(command), PANGO_ELLIPSIZE_END);
      gtk_widget_set_tooltip_text(command, application.path.c_str());
      gtk_box_pack_start(GTK_BOX(details), name, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(details), command, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(row), check, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(row), details, TRUE, TRUE, 0);
      auto* copy = new midnight::StartupApplication(application);
      g_object_set_data_full(G_OBJECT(check), "startup-application", copy,
          +[](gpointer data) { delete static_cast<midnight::StartupApplication*>(data); });
      g_signal_connect(check, "toggled", G_CALLBACK(+[](GtkToggleButton* toggle, gpointer data) {
        auto* self = static_cast<Settings*>(data);
        const auto* selected = static_cast<midnight::StartupApplication*>(
            g_object_get_data(G_OBJECT(toggle), "startup-application"));
        const auto result = midnight::set_startup_application_enabled(*selected,
            gtk_toggle_button_get_active(toggle), g_get_user_config_dir());
        if (!result) self->fail(result.error());
        else gtk_label_set_text(GTK_LABEL(self->status_), "Startup change saved; it takes effect at the next login.");
        self->refresh_startup_applications();
      }), this);
      if (application.user_entry) {
        auto* remove = gtk_button_new_with_label("Remove…");
        auto* remove_copy = new midnight::StartupApplication(application);
        g_object_set_data_full(G_OBJECT(remove), "startup-application", remove_copy,
            +[](gpointer data) { delete static_cast<midnight::StartupApplication*>(data); });
        g_signal_connect(remove, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
          auto* self = static_cast<Settings*>(data);
          const auto* selected = static_cast<midnight::StartupApplication*>(
              g_object_get_data(G_OBJECT(button), "startup-application"));
          auto* dialog = gtk_message_dialog_new(GTK_WINDOW(self->window_), GTK_DIALOG_MODAL,
              GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
              "Remove the user startup entry for %s?", selected->name.c_str());
          gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
              "This deletes %s. If a system entry has the same filename, it will become active again.",
              selected->path.c_str());
          gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL,
              "_Remove", GTK_RESPONSE_ACCEPT, nullptr);
          const bool confirmed = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
          gtk_widget_destroy(dialog);
          if (!confirmed) return;
          const auto result = midnight::remove_startup_application(*selected, g_get_user_config_dir());
          if (!result) self->fail(result.error());
          else gtk_label_set_text(GTK_LABEL(self->status_), "Startup entry removed; the change takes effect at the next login.");
          self->refresh_startup_applications();
        }), this);
        gtk_box_pack_start(GTK_BOX(row), remove, FALSE, FALSE, 0);
      }
      gtk_box_pack_start(GTK_BOX(startup_list_), row, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(startup_list_);
  }

  void startup_applications_page(GtkWidget* grid) {
    auto* help = gtk_label_new("Choose what starts at the next login. Changes on this page save immediately. System entries are disabled through a user override.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    gtk_grid_attach(GTK_GRID(grid), help, 0, row_++, 2, 1);
    startup_list_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_hexpand(startup_list_, TRUE);
    gtk_grid_attach(GTK_GRID(grid), startup_list_, 0, row_++, 2, 1);
    startup_name_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(startup_name_), "Application name");
    add(grid, "_Name", startup_name_);
    startup_command_ = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(startup_command_), "Desktop entry command, e.g. /usr/local/bin/example");
    add(grid, "_Command", startup_command_);
    auto* add_button = gtk_button_new_with_mnemonic("C_reate startup application");
    gtk_grid_attach(GTK_GRID(grid), add_button, 0, row_++, 2, 1);
    g_signal_connect(add_button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Settings*>(data);
      const auto result = midnight::add_startup_application(
          gtk_entry_get_text(GTK_ENTRY(self->startup_name_)),
          gtk_entry_get_text(GTK_ENTRY(self->startup_command_)), g_get_user_config_dir());
      if (!result) { self->fail(result.error()); return; }
      gtk_entry_set_text(GTK_ENTRY(self->startup_name_), "");
      gtk_entry_set_text(GTK_ENTRY(self->startup_command_), "");
      gtk_label_set_text(GTK_LABEL(self->status_), "Startup application added; it starts at the next login.");
      self->refresh_startup_applications();
    }), this);
    refresh_startup_applications();
  }

  bool read_file(std::string& text, bool& exists, std::string& message) const {
    std::unique_ptr<GFile, decltype(&g_object_unref)> source(
        g_file_new_for_path(path_.c_str()), g_object_unref);
    GError* error = nullptr;
    std::unique_ptr<GFileInputStream, decltype(&g_object_unref)> input(
        g_file_read(source.get(), nullptr, &error), g_object_unref);
    if (!input) {
      exists = false;
      if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) { g_error_free(error); text.clear(); return true; }
      message = error->message;
      g_error_free(error);
      return false;
    }
    exists = true;
    // Read one byte beyond the limit to detect growth without loading an
    // arbitrarily large file, including one replaced while Settings is open.
    std::string contents(midnight::max_config_size + 1, '\0');
    gsize size = 0;
    if (!g_input_stream_read_all(G_INPUT_STREAM(input.get()), contents.data(), contents.size(),
            &size, nullptr, &error)) {
      message = error->message;
      g_error_free(error);
      return false;
    }
    if (size > midnight::max_config_size) {
      message = "The settings file exceeds the 1 MiB limit. Shorten it and reopen Settings.";
      return false;
    }
    text.assign(contents.data(), size);
    return true;
  }
  std::string string(const char* group, const char* key, const char* fallback) const {
    gchar* value = g_key_file_get_string(file_.get(), group, key, nullptr);
    std::string result = value ? value : fallback;
    g_free(value);
    return result;
  }
  bool boolean(const char* group, const char* key, bool fallback) const {
    GError* error = nullptr;
    const bool value = g_key_file_get_boolean(file_.get(), group, key, &error);
    if (error) { g_error_free(error); return fallback; }
    return value;
  }
  Binding* bind(GtkWidget* widget, const char* signal, std::function<void(GKeyFile*)> save) {
    auto binding = std::make_unique<Binding>();
    binding->save = std::move(save);
    auto* result = binding.get();
    g_signal_connect(widget, signal, G_CALLBACK(+[](GtkWidget*, gpointer data) {
      static_cast<Binding*>(data)->changed = true;
    }), result);
    bindings_.push_back(std::move(binding));
    return result;
  }
  GtkWidget* page(GtkWidget* notebook, const char* title) {
    auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    auto* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 14);
    gtk_container_add(GTK_CONTAINER(scroll), grid);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), scroll, gtk_label_new(title));
    return grid;
  }
  void add(GtkWidget* grid, const char* title, GtkWidget* widget) {
    auto* label = gtk_label_new_with_mnemonic(title);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), widget);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_grid_attach(GTK_GRID(grid), label, 0, row_, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), widget, 1, row_++, 1, 1);
  }
  void application_defaults(GtkWidget* grid) {
    auto* help = gtk_label_new("Choose applications for web links, HTML files, and other content, then click Apply. The terminal choice also controls the panel button.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    gtk_grid_attach(GTK_GRID(grid), help, 0, row_++, 2, 1);
    for (const auto role : {midnight::AppDefaultRole::browser, midnight::AppDefaultRole::html,
             midnight::AppDefaultRole::mail,
             midnight::AppDefaultRole::calendar, midnight::AppDefaultRole::terminal,
             midnight::AppDefaultRole::files, midnight::AppDefaultRole::text,
             midnight::AppDefaultRole::images, midnight::AppDefaultRole::pdf}) {
      auto* combo = gtk_combo_box_text_new();
      const auto current = midnight::current_app_default(role);
      if (!current) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "", "Choose an application…");
      const auto choices = midnight::app_default_choices(role);
      for (const auto& choice : choices)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), choice.id.c_str(),
            (choice.name + " (" + choice.id + ")").c_str());
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), current ? current->id.c_str() : "");
      add(grid, midnight::app_default_label(role), combo);
      auto binding = std::make_unique<DefaultBinding>();
      binding->role = role;
      binding->combo = combo;
      binding->initial = current ? current->id : "";
      g_signal_connect(combo, "changed", G_CALLBACK(+[](GtkComboBox* selected, gpointer data) {
        auto& binding = *static_cast<DefaultBinding*>(data);
        const char* id = gtk_combo_box_get_active_id(selected);
        binding.changed = id && *id && id != binding.initial;
      }), binding.get());
      default_bindings_.push_back(std::move(binding));
    }
  }
  void checkbox(GtkWidget* grid, const char* title, const char* group, const char* key, bool fallback) {
    auto* check = gtk_check_button_new_with_mnemonic(title);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), boolean(group, key, fallback));
    gtk_grid_attach(GTK_GRID(grid), check, 0, row_++, 2, 1);
    bind(check, "toggled", [check, group, key](GKeyFile* file) {
      g_key_file_set_boolean(file, group, key, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check)));
    });
  }
  void entry(GtkWidget* grid, const char* title, const char* key, const char* fallback) {
    auto* widget = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(widget), string("Workspace", key, fallback).c_str());
    add(grid, title, widget);
    bind(widget, "changed", [widget, key](GKeyFile* file) {
      g_key_file_set_string(file, "Workspace", key, gtk_entry_get_text(GTK_ENTRY(widget)));
    });
  }
  static void save_color(GKeyFile* file, const char* key, GtkWidget* button) {
    GdkRGBA rgba{};
    gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(button), &rgba);
    auto* value = g_strdup_printf("#%02x%02x%02x", static_cast<unsigned>(std::lround(rgba.red * 255)),
        static_cast<unsigned>(std::lround(rgba.green * 255)), static_cast<unsigned>(std::lround(rgba.blue * 255)));
    g_key_file_set_string(file, "Workspace", key, value);
    g_free(value);
  }
  GtkWidget* color_button(const char* key, const char* fallback) {
    GdkRGBA rgba{};
    if (!gdk_rgba_parse(&rgba, string("Workspace", key, fallback).c_str())) gdk_rgba_parse(&rgba, fallback);
    return gtk_color_button_new_with_rgba(&rgba);
  }
  void color(GtkWidget* grid, const char* title, const char* key, const char* fallback) {
    auto* button = color_button(key, fallback);
    add(grid, title, button);
    bind(button, "color-set", [button, key](GKeyFile* file) { save_color(file, key, button); });
  }
  void panel_color(GtkWidget* grid) {
    auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto* enabled = gtk_check_button_new_with_label("Custom");
    auto* button = color_button("panel_color", "#c4c4c4");
    const bool custom = !string("Workspace", "panel_color", "").empty();
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(enabled), custom);
    gtk_widget_set_sensitive(button, custom);
    gtk_box_pack_start(GTK_BOX(box), enabled, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), button, TRUE, TRUE, 0);
    add(grid, "Panel color", box);
    auto save = [enabled, button](GKeyFile* file) {
      if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(enabled))) save_color(file, "panel_color", button);
      else g_key_file_remove_key(file, "Workspace", "panel_color", nullptr);
    };
    bind(enabled, "toggled", save);
    bind(button, "color-set", save);
    g_signal_connect(enabled, "toggled", G_CALLBACK(+[](GtkToggleButton* toggle, gpointer data) {
      gtk_widget_set_sensitive(GTK_WIDGET(data), gtk_toggle_button_get_active(toggle));
    }), button);
  }
  void font(GtkWidget* grid, const char* title, const char* key, const char* fallback) {
    auto* description = pango_font_description_from_string(string("Workspace", key, fallback).c_str());
    const bool default_sizes = !(pango_font_description_get_set_fields(description) & PANGO_FONT_MASK_SIZE);
    if (default_sizes) pango_font_description_set_size(description, 10 * PANGO_SCALE);
    auto* button = gtk_font_button_new();
    gtk_font_chooser_set_font_desc(GTK_FONT_CHOOSER(button), description);
    pango_font_description_free(description);
    gtk_font_button_set_show_size(GTK_FONT_BUTTON(button), !default_sizes);
    if (default_sizes)
      gtk_widget_set_tooltip_text(button, "Default widget sizes are retained until you choose a font. The chooser starts at 10 points.");
    gtk_font_button_set_use_font(GTK_FONT_BUTTON(button), TRUE);
    add(grid, title, button);
    g_signal_connect(button, "font-set", G_CALLBACK(+[](GtkFontButton* selected, gpointer) {
      gtk_font_button_set_show_size(selected, TRUE);
      gtk_widget_set_tooltip_text(GTK_WIDGET(selected), "Font size is saved in points, from 6 to 32.");
    }), nullptr);
    bind(button, "font-set", [button, key](GKeyFile* file) {
      auto* description = gtk_font_chooser_get_font_desc(GTK_FONT_CHOOSER(button));
      if (!description) return;
      if (pango_font_description_get_set_fields(description) & PANGO_FONT_MASK_SIZE) {
        const int size = std::clamp(pango_font_description_get_size(description), 6 * PANGO_SCALE, 32 * PANGO_SCALE);
        pango_font_description_set_size(description, size);
      }
      auto* value = pango_font_description_to_string(description);
      g_key_file_set_string(file, "Workspace", key, value);
      g_free(value);
      pango_font_description_free(description);
    });
  }
  void scaling(GtkWidget* grid) {
    auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto* automatic = gtk_check_button_new_with_mnemonic("A_utomatic");
    auto* value = gtk_spin_button_new_with_range(.75, 3, .05);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(value), 2);
    const auto text = string("Workspace", "ui_scale", "");
    char* end = nullptr;
    const double scale = g_ascii_strtod(text.c_str(), &end);
    const bool custom = end && *end == '\0' && std::isfinite(scale) && scale >= .75 && scale <= 3;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(automatic), !custom);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(value), custom ? scale : 1);
    gtk_widget_set_sensitive(value, custom);
    gtk_box_pack_start(GTK_BOX(box), automatic, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), value, TRUE, TRUE, 0);
    add(grid, "Interface scale", box);
    auto save = [automatic, value](GKeyFile* file) {
      if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(automatic))) g_key_file_remove_key(file, "Workspace", "ui_scale", nullptr);
      else g_key_file_set_double(file, "Workspace", "ui_scale", gtk_spin_button_get_value(GTK_SPIN_BUTTON(value)));
    };
    bind(automatic, "toggled", save);
    bind(value, "value-changed", save);
    g_signal_connect(automatic, "toggled", G_CALLBACK(+[](GtkToggleButton* toggle, gpointer data) {
      gtk_widget_set_sensitive(GTK_WIDGET(data), !gtk_toggle_button_get_active(toggle));
    }), value);
  }
  static gboolean fit_wallpaper_chooser(gpointer data) {
    auto* widget = GTK_WIDGET(data);
    if (!gtk_widget_get_visible(widget)) return G_SOURCE_REMOVE;
    auto* parent = gtk_window_get_transient_for(GTK_WINDOW(widget));
    auto* parent_window = parent ? gtk_widget_get_window(GTK_WIDGET(parent)) : nullptr;
    auto* display = gtk_widget_get_display(widget);
    auto* monitor = parent_window ? gdk_display_get_monitor_at_window(display, parent_window)
                                  : gdk_display_get_primary_monitor(display);
    if (monitor) {
      GdkRectangle area{};
      gdk_monitor_get_workarea(monitor, &area);
      gtk_window_resize(GTK_WINDOW(widget), std::min(760, std::max(1, area.width - 40)),
                        std::min(480, std::max(1, area.height - 80)));
    }
    return G_SOURCE_REMOVE;
  }
  void wallpaper(GtkWidget* grid) {
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    auto* value = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(value), string("Workspace", "desktop_image", midnight::default_desktop_image).c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(value), "No image (desktop color)");
    gtk_widget_set_tooltip_text(value, "Full path or installed wallpaper filename. PNG, JPEG, GIF (first frame), SVG.");
    gtk_box_pack_start(GTK_BOX(box), value, FALSE, FALSE, 0);
    auto* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto* browse = gtk_button_new_with_mnemonic("Choose _image…");
    auto* clear = gtk_button_new_with_label("Clear");
    gtk_box_pack_start(GTK_BOX(buttons), browse, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(buttons), clear, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 0);
    add(grid, "Wallpaper", box);
    bind(value, "changed", [value](GKeyFile* file) {
      g_key_file_set_string(file, "Workspace", "desktop_image", gtk_entry_get_text(GTK_ENTRY(value)));
    });
    g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      gtk_entry_set_text(GTK_ENTRY(data), "");
    }), value);
    g_signal_connect(browse, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
      auto* dialog = gtk_file_chooser_dialog_new("Choose desktop background", GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(button))),
          GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Select", GTK_RESPONSE_ACCEPT, nullptr);
      // The chooser restores its own preferred size while mapping, overriding
      // an earlier default-size request. Resize after that initialization.
      g_signal_connect(dialog, "map", G_CALLBACK(+[](GtkWidget* mapped, gpointer) {
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, fit_wallpaper_chooser,
                        g_object_ref(mapped), g_object_unref);
      }), nullptr);
      gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(dialog), TRUE);
      const char* current = gtk_entry_get_text(GTK_ENTRY(data));
      if (g_path_is_absolute(current) && g_file_test(current, G_FILE_TEST_IS_REGULAR))
        gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(dialog), current);
      else gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), MIDNIGHT_WM_BACKGROUND_DIR);
      auto* filter = gtk_file_filter_new();
      gtk_file_filter_set_name(filter, "Desktop images (PNG, JPEG, GIF, SVG)");
      for (const char* type : {"image/png", "image/jpeg", "image/gif", "image/svg+xml"}) gtk_file_filter_add_mime_type(filter, type);
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
      auto* preview = gtk_image_new();
      gtk_file_chooser_set_preview_widget(GTK_FILE_CHOOSER(dialog), preview);
      g_signal_connect(dialog, "update-preview", G_CALLBACK(+[](GtkFileChooser* chooser, gpointer image) {
        auto* filename = gtk_file_chooser_get_preview_filename(chooser);
        auto* pixbuf = filename ? gdk_pixbuf_new_from_file_at_scale(filename, 240, 160, TRUE, nullptr) : nullptr;
        gtk_image_set_from_pixbuf(GTK_IMAGE(image), pixbuf);
        gtk_file_chooser_set_preview_widget_active(chooser, pixbuf != nullptr);
        if (pixbuf) g_object_unref(pixbuf);
        g_free(filename);
      }), preview);
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        auto* filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (filename) gtk_entry_set_text(GTK_ENTRY(data), filename);
        g_free(filename);
      }
      gtk_widget_destroy(dialog);
    }), value);
  }
  void apply() {
    if (!valid_) return;
    const bool shortcuts_changed = std::ranges::any_of(shortcut_changed_, [](bool changed) { return changed; });
    const bool ini_changed = shortcuts_changed ||
        std::ranges::any_of(bindings_, [](const auto& binding) { return binding->changed; });
    const bool defaults_changed = std::ranges::any_of(default_bindings_, [](const auto& binding) { return binding->changed; });
    if (!ini_changed && !defaults_changed) {
      gtk_label_set_text(GTK_LABEL(status_), "No changes to apply.");
      return;
    }
    if (ini_changed) {
      std::optional<midnight::Shortcuts> shortcuts;
      if (shortcuts_changed) {
        const auto edited = edited_shortcuts();
        if (!edited) { fail(edited.error()); return; }
        shortcuts = *edited;
      }
      std::string current, error;
      bool exists = false;
      if (!read_file(current, exists, error)) { fail(error); return; }
      if (exists != existed_ || current != original_) {
        fail("The settings file changed outside this window. Close and reopen Settings before applying changes.");
        return;
      }
      KeyFile updated(g_key_file_new());
      if (existed_) g_key_file_load_from_data(updated.get(), original_.data(), original_.size(),
          static_cast<GKeyFileFlags>(G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS), nullptr);
      for (auto& binding : bindings_) if (binding->changed) binding->save(updated.get());
      if (shortcuts) {
        const auto builtins = midnight::default_shortcuts();
        for (std::size_t i = 0; i < shortcuts->size(); ++i) {
          if (!shortcut_changed_[i]) continue;
          const auto action = static_cast<midnight::ShortcutAction>(i);
          if ((*shortcuts)[i] == builtins[i])
            g_key_file_remove_key(updated.get(), "Shortcuts", midnight::shortcut_key(action), nullptr);
          else g_key_file_set_string(updated.get(), "Shortcuts", midnight::shortcut_key(action),
              midnight::format_shortcut((*shortcuts)[i]).c_str());
        }
      }
      gsize length = 0;
      auto* data = g_key_file_to_data(updated.get(), &length, nullptr);
      if (length > midnight::max_config_size) {
        g_free(data);
        fail("These changes exceed the 1 MiB settings limit. No changes were saved.");
        return;
      }
      if (g_mkdir_with_parents(path_.parent_path().c_str(), 0700) != 0) {
        g_free(data);
        fail("Could not create the settings directory.");
        return;
      }
      GError* write_error = nullptr;
      const bool saved = g_file_set_contents_full(path_.c_str(), data, static_cast<gssize>(length),
          static_cast<GFileSetContentsFlags>(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE), 0600, &write_error);
      if (!saved) {
        fail(write_error ? write_error->message : "Could not save settings");
        g_clear_error(&write_error);
        g_free(data);
        return;
      }
      original_.assign(data, length);
      existed_ = true;
      file_ = std::move(updated);
      for (auto& binding : bindings_) binding->changed = false;
      shortcut_changed_.fill(false);
      g_free(data);
    }
    if (defaults_changed) {
      std::vector<midnight::AppDefaultSetting> changes;
      for (const auto& binding : default_bindings_) if (binding->changed) {
        const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(binding->combo));
        if (id && *id) changes.push_back({binding->role, id});
      }
      const auto result = midnight::save_app_defaults(changes);
      if (!result) {
        fail((ini_changed ? "Workspace settings saved, but application defaults failed: " :
            "Could not save application defaults: ") + result.error());
        return;
      }
      for (auto& binding : default_bindings_) if (binding->changed) {
        binding->initial = gtk_combo_box_get_active_id(GTK_COMBO_BOX(binding->combo));
        binding->changed = false;
      }
    }
    gtk_label_set_text(GTK_LABEL(status_), ini_changed ?
        "Settings applied. The running Midnight Workspace updates automatically." :
        "Application defaults saved.");
  }
  void fail(const std::string& message) {
    auto* dialog = gtk_message_dialog_new(GTK_WINDOW(window_), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
        GTK_BUTTONS_CLOSE, "%s", message.c_str());
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
  }
};
} // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--version") {
    g_print("midnightbsd-settings %s\n", MIDNIGHT_WM_VERSION);
    return 0;
  }
  gtk_init(&argc, &argv);
  Settings settings;
  gtk_main();
}
