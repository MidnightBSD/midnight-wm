// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "player_core.hpp"
#include "display_text.hpp"

#include <gdk/gdkx.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string shown(std::string_view text) {
  return midnight::sanitize_display_text(text);
}

struct MediaPlayer {
  GtkApplication* app{};
  GtkWidget* window{};
  GtkWidget* stage_stack{};
  GtkWidget* video_container{};
  GtkWidget* video_widget{};
  GtkWidget* audio_title{};
  GtkWidget* audio_subtitle{};
  GtkWidget* playlist_scroll{};
  GtkWidget* playlist_box{};
  GtkWidget* play_button{};
  GtkWidget* stop_button{};
  GtkWidget* prev_button{};
  GtkWidget* next_button{};
  GtkWidget* mute_button{};
  GtkWidget* fullscreen_button{};
  GtkWidget* seek_scale{};
  GtkWidget* volume_scale{};
  GtkWidget* time_label{};
  GtkWidget* status_label{};

  GstElement* pipeline{};
  GstElement* video_sink{};
  guint bus_watch_id{};
  guint position_timer_id{};

  midnight::Playlist playlist;
  bool playing{};
  bool paused{};
  bool muted{};
  bool seeking{};
  bool fullscreen{};
  bool has_video{};
  bool playlist_visible{true};
  double volume{0.8};
  std::int64_t duration_ns{-1};
  std::string tag_title;
  std::string tag_artist;
  std::string tag_album;
  std::vector<std::filesystem::path> pending_open;

  ~MediaPlayer() { cleanup_pipeline(); }

  void cleanup_pipeline() {
    if (position_timer_id) {
      g_source_remove(position_timer_id);
      position_timer_id = 0;
    }
    if (bus_watch_id) {
      g_source_remove(bus_watch_id);
      bus_watch_id = 0;
    }
    if (pipeline) {
      gst_element_set_state(pipeline, GST_STATE_NULL);
      gst_object_unref(pipeline);
      pipeline = nullptr;
      video_sink = nullptr;
    }
  }

  void set_status(const std::string& text) {
    if (status_label) gtk_label_set_text(GTK_LABEL(status_label), shown(text).c_str());
  }

  void update_audio_card() {
    if (!audio_title || !audio_subtitle) return;
    const auto cur = playlist.current_path();
    const std::string fallback_name = cur ? shown(cur->filename().string()) : "No media loaded";
    const std::string title = tag_title.empty() ? fallback_name : shown(tag_title);
    gtk_label_set_text(GTK_LABEL(audio_title), title.c_str());
    std::string sub;
    if (!tag_artist.empty()) sub += shown(tag_artist);
    if (!tag_album.empty()) {
      if (!sub.empty()) sub += " — ";
      sub += shown(tag_album);
    }
    if (sub.empty() && cur) sub = shown(cur->parent_path().string());
    gtk_label_set_text(GTK_LABEL(audio_subtitle), sub.c_str());
  }

  void update_stage_view() {
    if (!stage_stack) return;
    gtk_stack_set_visible_child_name(GTK_STACK(stage_stack), has_video ? "video" : "audio");
    update_audio_card();
  }

  void update_controls() {
    const bool has_track = playlist.current_path().has_value();
    const bool has_many = playlist.items.size() > 1;
    if (play_button) {
      gtk_button_set_label(GTK_BUTTON(play_button), (playing && !paused) ? "Pause" : "Play");
      gtk_widget_set_sensitive(play_button, has_track);
    }
    if (stop_button) gtk_widget_set_sensitive(stop_button, has_track && (playing || paused));
    if (prev_button) gtk_widget_set_sensitive(prev_button, has_many);
    if (next_button) gtk_widget_set_sensitive(next_button, has_many);
    if (seek_scale) gtk_widget_set_sensitive(seek_scale, has_track && duration_ns > 0);
  }

  void rebuild_playlist_ui() {
    if (!playlist_box) return;
    GList* children = gtk_container_get_children(GTK_CONTAINER(playlist_box));
    for (GList* l = children; l; l = l->next) gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    for (std::size_t i = 0; i < playlist.items.size(); ++i) {
      const auto& p = playlist.items[i];
      const bool active = playlist.current && *playlist.current == i;
      const std::string text = (active ? "▶ " : "") + shown(p.filename().string());
      auto* label = gtk_label_new(text.c_str());
      gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
      gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
      gtk_widget_set_margin_start(label, 6);
      gtk_widget_set_margin_end(label, 6);
      gtk_widget_set_margin_top(label, 4);
      gtk_widget_set_margin_bottom(label, 4);
      auto* row = gtk_list_box_row_new();
      gtk_container_add(GTK_CONTAINER(row), label);
      g_object_set_data(G_OBJECT(row), "idx", GSIZE_TO_POINTER(i));
      gtk_container_add(GTK_CONTAINER(playlist_box), row);
      if (active) gtk_list_box_select_row(GTK_LIST_BOX(playlist_box), GTK_LIST_BOX_ROW(row));
    }
    gtk_widget_show_all(playlist_box);
    update_controls();
  }

  void ensure_pipeline() {
    if (pipeline) return;
    pipeline = gst_element_factory_make("playbin", "midnight-player");
    if (!pipeline) {
      set_status("GStreamer playbin element is unavailable.");
      return;
    }

    video_sink = gst_element_factory_make("gtksink", nullptr);
    if (video_sink) {
      GtkWidget* sink_widget = nullptr;
      g_object_get(video_sink, "widget", &sink_widget, nullptr);
      if (sink_widget) {
        video_widget = sink_widget;
        g_object_set(pipeline, "video-sink", video_sink, nullptr);
      } else {
        gst_object_unref(video_sink);
        video_sink = nullptr;
      }
    }
    if (!video_widget) {
      video_widget = gtk_drawing_area_new();
    }

    GList* old = gtk_container_get_children(GTK_CONTAINER(video_container));
    for (GList* l = old; l; l = l->next) gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(old);
    gtk_widget_add_events(video_widget, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(video_widget, "button-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventButton* ev, gpointer data) -> gboolean {
      if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
        static_cast<MediaPlayer*>(data)->toggle_fullscreen();
        return TRUE;
      }
      return FALSE;
    }), this);
    gtk_box_pack_start(GTK_BOX(video_container), video_widget, TRUE, TRUE, 0);
    gtk_widget_show(video_widget);

    g_object_set(pipeline, "volume", volume, "mute", muted ? TRUE : FALSE, nullptr);

    GstBus* bus = gst_element_get_bus(pipeline);
    if (!video_sink) {
      gst_bus_set_sync_handler(bus, +[](GstBus*, GstMessage* msg, gpointer data) -> GstBusSyncReply {
        if (!gst_is_video_overlay_prepare_window_handle_message(msg)) return GST_BUS_PASS;
        auto* self = static_cast<MediaPlayer*>(data);
        if (self->video_widget && gtk_widget_get_realized(self->video_widget)) {
          GdkWindow* gdk_win = gtk_widget_get_window(self->video_widget);
          if (GDK_IS_X11_WINDOW(gdk_win)) {
            gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(GST_MESSAGE_SRC(msg)),
                static_cast<guintptr>(GDK_WINDOW_XID(gdk_win)));
          }
        }
        gst_message_unref(msg);
        return GST_BUS_DROP;
      }, this, nullptr);
    }
    bus_watch_id = gst_bus_add_watch(bus, +[](GstBus*, GstMessage* msg, gpointer data) -> gboolean {
      static_cast<MediaPlayer*>(data)->on_bus_message(msg);
      return TRUE;
    }, this);
    gst_object_unref(bus);

    position_timer_id = g_timeout_add(250, +[](gpointer data) -> gboolean {
      static_cast<MediaPlayer*>(data)->update_position();
      return G_SOURCE_CONTINUE;
    }, this);
  }

  void on_bus_message(GstMessage* msg) {
    switch (GST_MESSAGE_TYPE(msg)) {
      case GST_MESSAGE_EOS:
        if (playlist.next(false)) {
          play_current();
        } else {
          stop();
          set_status("Finished playback.");
        }
        break;
      case GST_MESSAGE_ERROR: {
        GError* err = nullptr;
        gchar* dbg = nullptr;
        gst_message_parse_error(msg, &err, &dbg);
        const std::string text = err ? err->message : "Playback error.";
        g_clear_error(&err);
        g_free(dbg);
        stop();
        set_status("Error: " + text);
        break;
      }
      case GST_MESSAGE_TAG: {
        GstTagList* tags = nullptr;
        gst_message_parse_tag(msg, &tags);
        if (tags) {
          gchar* val = nullptr;
          if (gst_tag_list_get_string(tags, GST_TAG_TITLE, &val) && val) {
            tag_title = val;
            g_free(val);
          }
          if (gst_tag_list_get_string(tags, GST_TAG_ARTIST, &val) && val) {
            tag_artist = val;
            g_free(val);
          }
          if (gst_tag_list_get_string(tags, GST_TAG_ALBUM, &val) && val) {
            tag_album = val;
            g_free(val);
          }
          gst_tag_list_unref(tags);
          update_audio_card();
        }
        break;
      }
      case GST_MESSAGE_STATE_CHANGED:
        if (GST_MESSAGE_SRC(msg) == GST_OBJECT(pipeline)) {
          GstState old_s{}, new_s{}, pending_s{};
          gst_message_parse_state_changed(msg, &old_s, &new_s, &pending_s);
          if (new_s == GST_STATE_PLAYING || new_s == GST_STATE_PAUSED) {
            gint n_video = 0;
            g_object_get(pipeline, "n-video", &n_video, nullptr);
            has_video = n_video > 0;
            update_stage_view();
          }
        }
        break;
      default:
        break;
    }
  }

  void update_position() {
    if (!pipeline || (!playing && !paused) || seeking) return;
    gint64 pos = -1, dur = -1;
    if (gst_element_query_duration(pipeline, GST_FORMAT_TIME, &dur) && dur > 0) duration_ns = dur;
    if (!gst_element_query_position(pipeline, GST_FORMAT_TIME, &pos) || pos < 0) pos = 0;

    const auto pos_sec = static_cast<std::int64_t>(pos / GST_SECOND);
    const auto dur_sec = duration_ns > 0 ? static_cast<std::int64_t>(duration_ns / GST_SECOND) : 0;
    if (time_label) {
      gtk_label_set_text(GTK_LABEL(time_label),
          std::format("{} / {}", midnight::format_media_time(pos_sec), midnight::format_media_time(dur_sec)).c_str());
    }
    if (seek_scale && duration_ns > 0) {
      const double frac = std::clamp(static_cast<double>(pos) / static_cast<double>(duration_ns), 0.0, 1.0);
      gtk_range_set_value(GTK_RANGE(seek_scale), frac * 100.0);
    }
    update_controls();
  }

  void play_current() {
    const auto cur = playlist.current_path();
    if (!cur) return;
    ensure_pipeline();
    if (!pipeline) return;

    gst_element_set_state(pipeline, GST_STATE_NULL);
    tag_title.clear();
    tag_artist.clear();
    tag_album.clear();
    duration_ns = -1;
    has_video = midnight::detect_media_kind(*cur) == midnight::MediaKind::video;
    update_stage_view();

    std::error_code ec;
    const auto abs = std::filesystem::weakly_canonical(*cur, ec);
    const auto& target = ec ? *cur : abs;
    gchar* uri = g_filename_to_uri(target.c_str(), nullptr, nullptr);
    if (!uri) {
      set_status("Cannot open file URI.");
      return;
    }
    g_object_set(pipeline, "uri", uri, nullptr);
    g_free(uri);

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
      playing = false;
      paused = false;
      set_status("Could not start playback. Check installed GStreamer codecs.");
    } else {
      playing = true;
      paused = false;
      set_status("Playing: " + shown(cur->filename().string()));
      if (window) gtk_window_set_title(GTK_WINDOW(window), (shown(cur->filename().string()) + " — Midnight Media Player").c_str());
    }
    rebuild_playlist_ui();
  }

  void toggle_play_pause() {
    if (!playlist.current_path()) return;
    if (!pipeline || (!playing && !paused)) {
      play_current();
      return;
    }
    if (paused) {
      gst_element_set_state(pipeline, GST_STATE_PLAYING);
      paused = false;
      playing = true;
      if (auto cur = playlist.current_path()) set_status("Playing: " + shown(cur->filename().string()));
    } else {
      gst_element_set_state(pipeline, GST_STATE_PAUSED);
      paused = true;
      set_status("Paused.");
    }
    update_controls();
  }

  void stop() {
    if (pipeline) gst_element_set_state(pipeline, GST_STATE_NULL);
    playing = false;
    paused = false;
    duration_ns = -1;
    if (seek_scale) gtk_range_set_value(GTK_RANGE(seek_scale), 0.0);
    if (time_label) gtk_label_set_text(GTK_LABEL(time_label), "00:00 / 00:00");
    if (window) gtk_window_set_title(GTK_WINDOW(window), "Midnight Media Player");
    update_controls();
  }

  void toggle_mute() {
    muted = !muted;
    if (pipeline) g_object_set(pipeline, "mute", muted ? TRUE : FALSE, nullptr);
    if (mute_button) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mute_button), muted);
  }

  void set_volume(double v) {
    volume = midnight::clamp_volume(v);
    if (pipeline) g_object_set(pipeline, "volume", volume, nullptr);
  }

  void seek_seconds(std::int64_t delta_sec) {
    if (!pipeline || (!playing && !paused) || duration_ns <= 0) return;
    gint64 pos = 0;
    if (!gst_element_query_position(pipeline, GST_FORMAT_TIME, &pos)) return;
    const gint64 target = std::clamp<gint64>(pos + delta_sec * GST_SECOND, 0, duration_ns);
    gst_element_seek_simple(pipeline, GST_FORMAT_TIME,
        static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), target);
    update_position();
  }

  void toggle_fullscreen() {
    if (!window) return;
    fullscreen = !fullscreen;
    if (fullscreen) gtk_window_fullscreen(GTK_WINDOW(window));
    else gtk_window_unfullscreen(GTK_WINDOW(window));
  }

  void enqueue_paths(const std::vector<std::filesystem::path>& paths, bool replace = false) {
    std::vector<std::filesystem::path> collected;
    for (const auto& p : paths) {
      auto items = midnight::collect_media_files(p);
      collected.insert(collected.end(), items.begin(), items.end());
    }
    if (collected.empty()) {
      set_status("No supported media files found.");
      return;
    }
    if (replace) {
      stop();
      playlist.clear();
    }
    const bool was_empty = !playlist.current_path().has_value();
    const auto first = playlist.add_items(collected);
    if (was_empty && first) {
      playlist.select(*first);
      play_current();
    } else {
      rebuild_playlist_ui();
      set_status(std::format("Added {} item{} to playlist.", collected.size(), collected.size() == 1 ? "" : "s"));
    }
  }

  void open_files_dialog(bool folder) {
    auto* dialog = gtk_file_chooser_dialog_new(
        folder ? "Open Media Folder" : "Open Media Files",
        GTK_WINDOW(window),
        folder ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER : GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Open", GTK_RESPONSE_ACCEPT, nullptr);
    if (!folder) {
      gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);
      auto* all_media = gtk_file_filter_new();
      gtk_file_filter_set_name(all_media, "Media files (audio & video)");
      for (const char* pat : {"*.mp3", "*.flac", "*.ogg", "*.oga", "*.opus", "*.wav", "*.m4a", "*.aac",
                              "*.mp4", "*.mkv", "*.webm", "*.avi", "*.mov", "*.m4v", "*.mpg", "*.mpeg", "*.ogv"}) {
        gtk_file_filter_add_pattern(all_media, pat);
      }
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all_media);
      auto* all_files = gtk_file_filter_new();
      gtk_file_filter_set_name(all_files, "All files");
      gtk_file_filter_add_pattern(all_files, "*");
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all_files);
    }
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      GSList* list = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dialog));
      std::vector<std::filesystem::path> chosen;
      for (GSList* l = list; l; l = l->next) {
        if (l->data) {
          chosen.emplace_back(static_cast<const char*>(l->data));
          g_free(l->data);
        }
      }
      g_slist_free(list);
      enqueue_paths(chosen, !playing && !paused && playlist.items.empty());
    }
    gtk_widget_destroy(dialog);
  }

  void build_ui() {
    if (window) {
      gtk_window_present(GTK_WINDOW(window));
      return;
    }
    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Midnight Media Player");
    gtk_window_set_icon_name(GTK_WINDOW(window), "multimedia-player");
    gtk_window_set_default_size(GTK_WINDOW(window), 920, 600);

    g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer data) {
      auto* self = static_cast<MediaPlayer*>(data);
      self->cleanup_pipeline();
      self->window = nullptr;
    }), this);

    g_signal_connect(window, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer data) -> gboolean {
      auto* self = static_cast<MediaPlayer*>(data);
      if ((ev->state & GDK_CONTROL_MASK) && ev->keyval == GDK_KEY_o) {
        self->open_files_dialog(false);
        return TRUE;
      }
      switch (ev->keyval) {
        case GDK_KEY_space: self->toggle_play_pause(); return TRUE;
        case GDK_KEY_Left: self->seek_seconds(-10); return TRUE;
        case GDK_KEY_Right: self->seek_seconds(10); return TRUE;
        case GDK_KEY_Up:
          self->set_volume(self->volume + 0.05);
          if (self->volume_scale) gtk_range_set_value(GTK_RANGE(self->volume_scale), self->volume * 100.0);
          return TRUE;
        case GDK_KEY_Down:
          self->set_volume(self->volume - 0.05);
          if (self->volume_scale) gtk_range_set_value(GTK_RANGE(self->volume_scale), self->volume * 100.0);
          return TRUE;
        case GDK_KEY_m: case GDK_KEY_M: self->toggle_mute(); return TRUE;
        case GDK_KEY_f: case GDK_KEY_F: case GDK_KEY_F11: self->toggle_fullscreen(); return TRUE;
        case GDK_KEY_Escape:
          if (self->fullscreen) { self->toggle_fullscreen(); return TRUE; }
          break;
        default: break;
      }
      return FALSE;
    }), this);

    GtkTargetEntry targets[] = {{const_cast<gchar*>("text/uri-list"), 0, 0}};
    gtk_drag_dest_set(window, GTK_DEST_DEFAULT_ALL, targets, 1, GDK_ACTION_COPY);
    g_signal_connect(window, "drag-data-received",
        G_CALLBACK(+[](GtkWidget*, GdkDragContext*, gint, gint, GtkSelectionData* sel, guint, guint, gpointer data) {
      gchar** uris = gtk_selection_data_get_uris(sel);
      if (!uris) return;
      std::vector<std::filesystem::path> paths;
      for (gchar** p = uris; *p; ++p) {
        if (gchar* file = g_filename_from_uri(*p, nullptr, nullptr)) {
          paths.emplace_back(file);
          g_free(file);
        }
      }
      g_strfreev(uris);
      static_cast<MediaPlayer*>(data)->enqueue_paths(paths);
    }), this);

    auto* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(root), 8);
    gtk_container_add(GTK_CONTAINER(window), root);

    // Top toolbar
    auto* top_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(root), top_bar, FALSE, FALSE, 0);
    auto* open_btn = gtk_button_new_with_mnemonic("_Open Files…");
    g_signal_connect(open_btn, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      static_cast<MediaPlayer*>(d)->open_files_dialog(false);
    }), this);
    gtk_box_pack_start(GTK_BOX(top_bar), open_btn, FALSE, FALSE, 0);

    auto* folder_btn = gtk_button_new_with_mnemonic("Open _Folder…");
    g_signal_connect(folder_btn, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      static_cast<MediaPlayer*>(d)->open_files_dialog(true);
    }), this);
    gtk_box_pack_start(GTK_BOX(top_bar), folder_btn, FALSE, FALSE, 0);

    auto* clear_btn = gtk_button_new_with_mnemonic("_Clear Playlist");
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      auto* self = static_cast<MediaPlayer*>(d);
      self->stop();
      self->playlist.clear();
      self->rebuild_playlist_ui();
      self->set_status("Playlist cleared.");
    }), this);
    gtk_box_pack_start(GTK_BOX(top_bar), clear_btn, FALSE, FALSE, 0);

    auto* playlist_toggle = gtk_toggle_button_new_with_mnemonic("_Playlist");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(playlist_toggle), TRUE);
    g_signal_connect(playlist_toggle, "toggled", G_CALLBACK(+[](GtkToggleButton* btn, gpointer d) {
      auto* self = static_cast<MediaPlayer*>(d);
      self->playlist_visible = gtk_toggle_button_get_active(btn);
      if (self->playlist_scroll) gtk_widget_set_visible(self->playlist_scroll, self->playlist_visible);
    }), this);
    gtk_box_pack_end(GTK_BOX(top_bar), playlist_toggle, FALSE, FALSE, 0);

    // Center paned: stage + playlist
    auto* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_position(GTK_PANED(paned), 660);
    gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);

    stage_stack = gtk_stack_new();
    gtk_paned_pack1(GTK_PANED(paned), stage_stack, TRUE, FALSE);

    video_container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_stack_add_named(GTK_STACK(stage_stack), video_container, "video");

    auto* audio_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_valign(audio_box, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(audio_box, GTK_ALIGN_CENTER);
    auto* icon = gtk_image_new_from_icon_name("audio-x-generic", GTK_ICON_SIZE_DIALOG);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 72);
    gtk_box_pack_start(GTK_BOX(audio_box), icon, FALSE, FALSE, 0);
    audio_title = gtk_label_new("No media loaded");
    gtk_label_set_line_wrap(GTK_LABEL(audio_title), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(audio_title), 48);
    gtk_box_pack_start(GTK_BOX(audio_box), audio_title, FALSE, FALSE, 0);
    audio_subtitle = gtk_label_new("Open an audio or video file (MP3, FLAC, OGG, MP4, MKV, WebM, …)");
    gtk_label_set_line_wrap(GTK_LABEL(audio_subtitle), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(audio_subtitle), 56);
    gtk_box_pack_start(GTK_BOX(audio_box), audio_subtitle, FALSE, FALSE, 0);
    gtk_stack_add_named(GTK_STACK(stage_stack), audio_box, "audio");
    gtk_stack_set_visible_child_name(GTK_STACK(stage_stack), "audio");

    playlist_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(playlist_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(playlist_scroll, 220, -1);
    playlist_box = gtk_list_box_new();
    gtk_container_add(GTK_CONTAINER(playlist_scroll), playlist_box);
    gtk_paned_pack2(GTK_PANED(paned), playlist_scroll, FALSE, FALSE);

    g_signal_connect(playlist_box, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer d) {
      if (!row) return;
      auto* self = static_cast<MediaPlayer*>(d);
      const std::size_t idx = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(row), "idx"));
      if (self->playlist.select(idx)) self->play_current();
    }), this);

    // Seek bar
    auto* seek_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(root), seek_box, FALSE, FALSE, 0);
    seek_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 0.5);
    gtk_scale_set_draw_value(GTK_SCALE(seek_scale), FALSE);
    gtk_box_pack_start(GTK_BOX(seek_box), seek_scale, TRUE, TRUE, 0);
    time_label = gtk_label_new("00:00 / 00:00");
    gtk_box_pack_start(GTK_BOX(seek_box), time_label, FALSE, FALSE, 0);

    g_signal_connect(seek_scale, "change-value",
        G_CALLBACK(+[](GtkRange*, GtkScrollType, gdouble value, gpointer d) -> gboolean {
      auto* self = static_cast<MediaPlayer*>(d);
      if (self->pipeline && self->duration_ns > 0) {
        self->seeking = true;
        const double frac = std::clamp(value / 100.0, 0.0, 1.0);
        const gint64 target = static_cast<gint64>(frac * static_cast<double>(self->duration_ns));
        gst_element_seek_simple(self->pipeline, GST_FORMAT_TIME,
            static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), target);
        self->seeking = false;
      }
      return FALSE;
    }), this);

    // Transport + volume bar
    auto* controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(root), controls, FALSE, FALSE, 0);

    prev_button = gtk_button_new_with_label("Previous");
    g_signal_connect(prev_button, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      auto* self = static_cast<MediaPlayer*>(d);
      if (self->playlist.previous(true)) self->play_current();
    }), this);
    gtk_box_pack_start(GTK_BOX(controls), prev_button, FALSE, FALSE, 0);

    play_button = gtk_button_new_with_label("Play");
    g_signal_connect(play_button, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      static_cast<MediaPlayer*>(d)->toggle_play_pause();
    }), this);
    gtk_box_pack_start(GTK_BOX(controls), play_button, FALSE, FALSE, 0);

    stop_button = gtk_button_new_with_label("Stop");
    g_signal_connect(stop_button, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      static_cast<MediaPlayer*>(d)->stop();
    }), this);
    gtk_box_pack_start(GTK_BOX(controls), stop_button, FALSE, FALSE, 0);

    next_button = gtk_button_new_with_label("Next");
    g_signal_connect(next_button, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      auto* self = static_cast<MediaPlayer*>(d);
      if (self->playlist.next(true)) self->play_current();
    }), this);
    gtk_box_pack_start(GTK_BOX(controls), next_button, FALSE, FALSE, 0);

    fullscreen_button = gtk_button_new_with_label("Fullscreen");
    g_signal_connect(fullscreen_button, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) {
      static_cast<MediaPlayer*>(d)->toggle_fullscreen();
    }), this);
    gtk_box_pack_end(GTK_BOX(controls), fullscreen_button, FALSE, FALSE, 0);

    volume_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(volume_scale), FALSE);
    gtk_widget_set_size_request(volume_scale, 110, -1);
    gtk_range_set_value(GTK_RANGE(volume_scale), volume * 100.0);
    g_signal_connect(volume_scale, "value-changed", G_CALLBACK(+[](GtkRange* r, gpointer d) {
      static_cast<MediaPlayer*>(d)->set_volume(gtk_range_get_value(r) / 100.0);
    }), this);
    gtk_box_pack_end(GTK_BOX(controls), volume_scale, FALSE, FALSE, 0);

    mute_button = gtk_toggle_button_new_with_label("Mute");
    g_signal_connect(mute_button, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer d) {
      auto* self = static_cast<MediaPlayer*>(d);
      self->muted = gtk_toggle_button_get_active(b);
      if (self->pipeline) g_object_set(self->pipeline, "mute", self->muted ? TRUE : FALSE, nullptr);
    }), this);
    gtk_box_pack_end(GTK_BOX(controls), mute_button, FALSE, FALSE, 0);

    status_label = gtk_label_new("Ready.");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(root), status_label, FALSE, FALSE, 0);

    gtk_widget_show_all(window);
    update_controls();

    if (!pending_open.empty()) {
      auto files = std::move(pending_open);
      pending_open.clear();
      enqueue_paths(files);
    }
  }
};

}  // namespace

int main(int argc, char** argv) {
  gst_init(&argc, &argv);
  auto* app = gtk_application_new("org.midnightbsd.Workspace.Player", G_APPLICATION_HANDLES_OPEN);
  MediaPlayer player;
  player.app = app;

  g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication*, gpointer data) {
    static_cast<MediaPlayer*>(data)->build_ui();
  }), &player);

  g_signal_connect(app, "open", G_CALLBACK(+[](GtkApplication*, GFile** files, gint n_files, gchar*, gpointer data) {
    auto* self = static_cast<MediaPlayer*>(data);
    std::vector<std::filesystem::path> paths;
    for (gint i = 0; i < n_files; ++i) {
      if (gchar* p = g_file_get_path(files[i])) {
        paths.emplace_back(p);
        g_free(p);
      }
    }
    if (!self->window) {
      self->pending_open = std::move(paths);
      self->build_ui();
    } else {
      self->enqueue_paths(paths);
    }
  }), &player);

  const int status = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  return status;
}
