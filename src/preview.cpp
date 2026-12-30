// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause

#include "display_text.hpp"
#include "preview_core.hpp"
#include "wallpaper.hpp"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gtk/gtk.h>
#include <poppler.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#ifndef MIDNIGHT_WM_VERSION
#define MIDNIGHT_WM_VERSION "dev"
#endif

namespace {

struct PreviewApp {
  GtkWidget* window{};
  GtkWidget* stack{};
  GtkWidget* canvas_scroll{};
  GtkWidget* canvas{};
  GtkWidget* text_scroll{};
  GtkWidget* text_view{};
  GtkWidget* empty_label{};
  GtkWidget* status_label{};

  GtkWidget* prev_file_btn{};
  GtkWidget* next_file_btn{};
  GtkWidget* prev_page_btn{};
  GtkWidget* page_label{};
  GtkWidget* next_page_btn{};
  GtkWidget* zoom_out_btn{};
  GtkWidget* zoom_fit_btn{};
  GtkWidget* zoom_100_btn{};
  GtkWidget* zoom_in_btn{};
  GtkWidget* rot_left_btn{};
  GtkWidget* rot_right_btn{};

  midnight::PreviewKind kind{midnight::PreviewKind::unknown};
  std::filesystem::path current_file;
  std::vector<std::filesystem::path> siblings;
  int sibling_index{-1};

  GdkPixbuf* pixbuf{};
  int rotation_deg{0};  // 0, 90, 180, 270

  PopplerDocument* pdf_doc{};
  PopplerPage* pdf_page{};
  int pdf_page_index{0};
  int pdf_num_pages{0};

  bool fit_to_window{true};
  double zoom{1.0};

  ~PreviewApp() { clear_media(); }

  void clear_media() {
    if (pixbuf) { g_object_unref(pixbuf); pixbuf = nullptr; }
    if (pdf_page) { g_object_unref(pdf_page); pdf_page = nullptr; }
    if (pdf_doc) { g_object_unref(pdf_doc); pdf_doc = nullptr; }
    pdf_page_index = 0;
    pdf_num_pages = 0;
    rotation_deg = 0;
  }

  void fail(const std::string& message) {
    auto* dialog = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", message.c_str());
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
  }

  void update_toolbar_visibility() {
    const bool has_file = !current_file.empty();
    const bool is_pdf = kind == midnight::PreviewKind::pdf && pdf_doc != nullptr;
    const bool is_image = kind == midnight::PreviewKind::image && pixbuf != nullptr;
    const bool is_canvas = is_pdf || is_image;

    gtk_widget_set_sensitive(prev_file_btn, has_file && sibling_index > 0);
    gtk_widget_set_sensitive(next_file_btn, has_file && sibling_index >= 0 &&
        static_cast<std::size_t>(sibling_index + 1) < siblings.size());

    gtk_widget_set_visible(prev_page_btn, is_pdf);
    gtk_widget_set_visible(page_label, is_pdf);
    gtk_widget_set_visible(next_page_btn, is_pdf);
    if (is_pdf) {
      gtk_widget_set_sensitive(prev_page_btn, pdf_page_index > 0);
      gtk_widget_set_sensitive(next_page_btn, pdf_page_index + 1 < pdf_num_pages);
      const std::string pg = "Page " + std::to_string(pdf_page_index + 1) + " / " + std::to_string(pdf_num_pages);
      gtk_label_set_text(GTK_LABEL(page_label), pg.c_str());
    }

    gtk_widget_set_visible(zoom_out_btn, is_canvas);
    gtk_widget_set_visible(zoom_fit_btn, is_canvas);
    gtk_widget_set_visible(zoom_100_btn, is_canvas);
    gtk_widget_set_visible(zoom_in_btn, is_canvas);
    gtk_widget_set_visible(rot_left_btn, is_image);
    gtk_widget_set_visible(rot_right_btn, is_image);
  }

  double effective_scale(double content_w, double content_h) const {
    if (!fit_to_window || content_w <= 0 || content_h <= 0) return zoom;
    GtkAllocation alloc{};
    gtk_widget_get_allocation(canvas_scroll, &alloc);
    const double avail_w = std::max(100.0, static_cast<double>(alloc.width) - 24.0);
    const double avail_h = std::max(100.0, static_cast<double>(alloc.height) - 24.0);
    return midnight::clamp_preview_zoom(std::min(avail_w / content_w, avail_h / content_h));
  }

  void update_canvas_size() {
    double w = 0, h = 0;
    if (kind == midnight::PreviewKind::image && pixbuf) {
      const int pw = gdk_pixbuf_get_width(pixbuf);
      const int ph = gdk_pixbuf_get_height(pixbuf);
      const bool swapped = (rotation_deg == 90 || rotation_deg == 270);
      w = swapped ? ph : pw;
      h = swapped ? pw : ph;
    } else if (kind == midnight::PreviewKind::pdf && pdf_page) {
      poppler_page_get_size(pdf_page, &w, &h);
    } else {
      return;
    }

    if (fit_to_window) {
      gtk_widget_set_size_request(canvas, 1, 1);
    } else {
      gtk_widget_set_size_request(canvas,
          std::max(1, static_cast<int>(std::lround(w * zoom))),
          std::max(1, static_cast<int>(std::lround(h * zoom))));
    }
    gtk_widget_queue_draw(canvas);
    update_status_bar();
  }

  void update_status_bar() {
    if (current_file.empty()) {
      gtk_label_set_text(GTK_LABEL(status_label), "Open an image, PDF, or text file to preview.");
      return;
    }
    std::string text = midnight::sanitize_display_text(current_file.filename().string());
    if (kind == midnight::PreviewKind::image && pixbuf) {
      const int pw = gdk_pixbuf_get_width(pixbuf);
      const int ph = gdk_pixbuf_get_height(pixbuf);
      const double scale = effective_scale(pw, ph);
      text += "  ·  " + std::to_string(pw) + " × " + std::to_string(ph) + " px" +
          "  ·  " + std::to_string(static_cast<int>(std::lround(scale * 100.0))) + "%";
      if (fit_to_window) text += " (Fit)";
    } else if (kind == midnight::PreviewKind::pdf && pdf_page) {
      double pw = 0, ph = 0;
      poppler_page_get_size(pdf_page, &pw, &ph);
      const double scale = effective_scale(pw, ph);
      text += "  ·  PDF (" + std::to_string(pdf_num_pages) + " pages)" +
          "  ·  " + std::to_string(static_cast<int>(std::lround(scale * 100.0))) + "%";
      if (fit_to_window) text += " (Fit)";
    } else if (kind == midnight::PreviewKind::text) {
      text += "  ·  Text";
    }
    gtk_label_set_text(GTK_LABEL(status_label), text.c_str());
  }

  void set_pdf_page(int index) {
    if (!pdf_doc || index < 0 || index >= pdf_num_pages) return;
    if (pdf_page) { g_object_unref(pdf_page); pdf_page = nullptr; }
    pdf_page_index = index;
    pdf_page = poppler_document_get_page(pdf_doc, pdf_page_index);
    update_toolbar_visibility();
    update_canvas_size();
  }

  void open_file(const std::filesystem::path& path) {
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(path, ec);
    const auto target = ec ? path : canon;
    if (!std::filesystem::is_regular_file(target, ec)) {
      fail("Cannot open file:\n" + midnight::sanitize_display_text(path.string()));
      return;
    }

    auto detected = midnight::detect_preview_kind(target);
    if (detected == midnight::PreviewKind::unknown) {
      if (gdk_pixbuf_get_file_info(target.c_str(), nullptr, nullptr) != nullptr) {
        detected = midnight::PreviewKind::image;
      } else {
        detected = midnight::PreviewKind::text;
      }
    }

    clear_media();
    kind = detected;
    current_file = target;
    siblings = midnight::list_sibling_preview_files(target);
    sibling_index = -1;
    for (std::size_t i = 0; i < siblings.size(); ++i) {
      if (siblings[i] == target) { sibling_index = static_cast<int>(i); break; }
    }

    if (kind == midnight::PreviewKind::image) {
      int w = 0, h = 0;
      auto* fmt = gdk_pixbuf_get_file_info(target.c_str(), &w, &h);
      if (fmt && w > 0 && h > 0 && !midnight::safe_image_dimensions(w, h)) {
        fail("Image dimensions exceed the safe decoding limit (8192 px / 32 MP).");
        clear_media();
        current_file.clear();
        kind = midnight::PreviewKind::unknown;
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
        update_toolbar_visibility();
        update_status_bar();
        return;
      }
      GError* err = nullptr;
      pixbuf = gdk_pixbuf_new_from_file(target.c_str(), &err);
      if (!pixbuf) {
        fail(err ? err->message : "Could not decode image.");
        g_clear_error(&err);
        current_file.clear();
        kind = midnight::PreviewKind::unknown;
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
        update_toolbar_visibility();
        update_status_bar();
        return;
      }
      fit_to_window = true;
      gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(zoom_fit_btn), TRUE);
      gtk_stack_set_visible_child_name(GTK_STACK(stack), "canvas");
      update_canvas_size();
    } else if (kind == midnight::PreviewKind::pdf) {
      GFile* gf = g_file_new_for_path(target.c_str());
      GError* err = nullptr;
      pdf_doc = poppler_document_new_from_gfile(gf, nullptr, nullptr, &err);
      g_object_unref(gf);
      if (!pdf_doc) {
        fail(err ? err->message : "Could not open PDF document.");
        g_clear_error(&err);
        current_file.clear();
        kind = midnight::PreviewKind::unknown;
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
        update_toolbar_visibility();
        update_status_bar();
        return;
      }
      pdf_num_pages = poppler_document_get_n_pages(pdf_doc);
      if (pdf_num_pages <= 0) {
        fail("PDF document has no pages.");
        clear_media();
        current_file.clear();
        kind = midnight::PreviewKind::unknown;
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
        update_toolbar_visibility();
        update_status_bar();
        return;
      }
      fit_to_window = true;
      gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(zoom_fit_btn), TRUE);
      gtk_stack_set_visible_child_name(GTK_STACK(stack), "canvas");
      set_pdf_page(0);
    } else {
      auto content = midnight::read_preview_text(target);
      if (!content) {
        fail(content.error());
        current_file.clear();
        kind = midnight::PreviewKind::unknown;
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
        update_toolbar_visibility();
        update_status_bar();
        return;
      }
      auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view));
      gtk_text_buffer_set_text(buffer, content->data(), static_cast<gint>(content->size()));
      gtk_stack_set_visible_child_name(GTK_STACK(stack), "text");
    }

    const std::string title = midnight::sanitize_display_text(target.filename().string()) + " — MidnightBSD Preview";
    gtk_window_set_title(GTK_WINDOW(window), title.c_str());
    update_toolbar_visibility();
    update_status_bar();
  }

  void open_dialog() {
    auto* dialog = gtk_file_chooser_dialog_new("Open File", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, nullptr);

    auto* all_supported = gtk_file_filter_new();
    gtk_file_filter_set_name(all_supported, "All Supported (Images, PDF, Text)");
    for (const char* pat : {"*.png", "*.jpg", "*.jpeg", "*.gif", "*.svg", "*.webp",
                            "*.bmp", "*.tif", "*.tiff", "*.pdf", "*.txt", "*.md", "*.log", "*.ini", "*.conf"}) {
      gtk_file_filter_add_pattern(all_supported, pat);
    }
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all_supported);

    auto* img_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(img_filter, "Images");
    gtk_file_filter_add_pixbuf_formats(img_filter);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), img_filter);

    auto* pdf_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(pdf_filter, "PDF Documents");
    gtk_file_filter_add_mime_type(pdf_filter, "application/pdf");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), pdf_filter);

    auto* all_files = gtk_file_filter_new();
    gtk_file_filter_set_name(all_files, "All Files");
    gtk_file_filter_add_pattern(all_files, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all_files);

    if (!current_file.empty()) {
      gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), current_file.parent_path().c_str());
    }
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      gchar* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
      if (path) {
        open_file(path);
        g_free(path);
      }
    }
    gtk_widget_destroy(dialog);
  }

  void step_zoom(bool zoom_in) {
    if (kind != midnight::PreviewKind::image && kind != midnight::PreviewKind::pdf) return;
    if (fit_to_window) {
      double w = 1, h = 1;
      if (kind == midnight::PreviewKind::image && pixbuf) {
        const bool swapped = (rotation_deg == 90 || rotation_deg == 270);
        w = swapped ? gdk_pixbuf_get_height(pixbuf) : gdk_pixbuf_get_width(pixbuf);
        h = swapped ? gdk_pixbuf_get_width(pixbuf) : gdk_pixbuf_get_height(pixbuf);
      } else if (kind == midnight::PreviewKind::pdf && pdf_page) {
        poppler_page_get_size(pdf_page, &w, &h);
      }
      zoom = effective_scale(w, h);
      fit_to_window = false;
      gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(zoom_fit_btn), FALSE);
    }
    zoom = midnight::next_preview_zoom(zoom, zoom_in);
    update_canvas_size();
  }

  void draw_canvas(cairo_t* cr) {
    GtkAllocation alloc{};
    gtk_widget_get_allocation(canvas, &alloc);

    cairo_set_source_rgb(cr, 0.16, 0.16, 0.18);
    cairo_paint(cr);

    if (kind == midnight::PreviewKind::image && pixbuf) {
      const double pw = gdk_pixbuf_get_width(pixbuf);
      const double ph = gdk_pixbuf_get_height(pixbuf);
      const bool swapped = (rotation_deg == 90 || rotation_deg == 270);
      const double dw = swapped ? ph : pw;
      const double dh = swapped ? pw : ph;
      const double scale = effective_scale(dw, dh);

      const double drawn_w = dw * scale;
      const double drawn_h = dh * scale;
      const double ox = std::max(0.0, (alloc.width - drawn_w) * 0.5);
      const double oy = std::max(0.0, (alloc.height - drawn_h) * 0.5);

      cairo_save(cr);
      cairo_translate(cr, ox + drawn_w * 0.5, oy + drawn_h * 0.5);
      cairo_rotate(cr, rotation_deg * (std::numbers::pi / 180.0));
      cairo_scale(cr, scale, scale);
      cairo_translate(cr, -pw * 0.5, -ph * 0.5);
      gdk_cairo_set_source_pixbuf(cr, pixbuf, 0, 0);
      cairo_paint(cr);
      cairo_restore(cr);
    } else if (kind == midnight::PreviewKind::pdf && pdf_page) {
      double pw = 0, ph = 0;
      poppler_page_get_size(pdf_page, &pw, &ph);
      const double scale = effective_scale(pw, ph);
      const double drawn_w = pw * scale;
      const double drawn_h = ph * scale;
      const double ox = std::max(0.0, (alloc.width - drawn_w) * 0.5);
      const double oy = std::max(0.0, (alloc.height - drawn_h) * 0.5);

      cairo_save(cr);
      cairo_translate(cr, ox, oy);
      cairo_scale(cr, scale, scale);
      cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
      cairo_rectangle(cr, 0, 0, pw, ph);
      cairo_fill(cr);
      poppler_page_render(pdf_page, cr);
      cairo_restore(cr);
    }
  }

  void build_ui(GtkApplication* app) {
    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "MidnightBSD Preview");
    gtk_window_set_icon_name(GTK_WINDOW(window), "image-x-generic");
    gtk_window_set_default_size(GTK_WINDOW(window), 900, 680);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget* w, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      if (self->window == w) self->window = nullptr;
    }), this);

    auto* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window), root);

    auto* toolbar = gtk_toolbar_new();
    gtk_toolbar_set_style(GTK_TOOLBAR(toolbar), GTK_TOOLBAR_BOTH_HORIZ);
    gtk_box_pack_start(GTK_BOX(root), toolbar, FALSE, FALSE, 0);

    auto add_tool = [&](const char* icon, const char* label, const char* tip, GCallback cb) {
      auto* item = gtk_tool_button_new(gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_SMALL_TOOLBAR), label);
      gtk_tool_item_set_is_important(item, label && *label);
      if (tip) gtk_widget_set_tooltip_text(GTK_WIDGET(item), tip);
      g_signal_connect(item, "clicked", cb, this);
      gtk_toolbar_insert(GTK_TOOLBAR(toolbar), item, -1);
      return GTK_WIDGET(item);
    };

    add_tool("document-open", "Open", "Open file (Ctrl+O)", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      static_cast<PreviewApp*>(data)->open_dialog();
    }));
    prev_file_btn = add_tool("go-previous", nullptr, "Previous file in folder", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      if (self->sibling_index > 0) self->open_file(self->siblings[static_cast<std::size_t>(self->sibling_index - 1)]);
    }));
    next_file_btn = add_tool("go-next", nullptr, "Next file in folder", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      if (self->sibling_index >= 0 && static_cast<std::size_t>(self->sibling_index + 1) < self->siblings.size()) {
        self->open_file(self->siblings[static_cast<std::size_t>(self->sibling_index + 1)]);
      }
    }));

    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), gtk_separator_tool_item_new(), -1);

    prev_page_btn = add_tool("go-up", nullptr, "Previous PDF page (Page Up)", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      self->set_pdf_page(self->pdf_page_index - 1);
    }));
    auto* page_item = gtk_tool_item_new();
    page_label = gtk_label_new("");
    gtk_widget_set_margin_start(page_label, 6);
    gtk_widget_set_margin_end(page_label, 6);
    gtk_container_add(GTK_CONTAINER(page_item), page_label);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), page_item, -1);
    next_page_btn = add_tool("go-down", nullptr, "Next PDF page (Page Down)", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      self->set_pdf_page(self->pdf_page_index + 1);
    }));

    zoom_out_btn = add_tool("zoom-out", nullptr, "Zoom Out (Ctrl+-)", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      static_cast<PreviewApp*>(data)->step_zoom(false);
    }));
    auto* fit_item = gtk_toggle_tool_button_new();
    gtk_tool_button_set_icon_widget(GTK_TOOL_BUTTON(fit_item),
        gtk_image_new_from_icon_name("zoom-fit-best", GTK_ICON_SIZE_SMALL_TOOLBAR));
    gtk_tool_button_set_label(GTK_TOOL_BUTTON(fit_item), "Fit");
    gtk_tool_item_set_is_important(fit_item, TRUE);
    gtk_widget_set_tooltip_text(GTK_WIDGET(fit_item), "Fit to window (Ctrl+F)");
    gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(fit_item), TRUE);
    g_signal_connect(fit_item, "toggled", G_CALLBACK(+[](GtkToggleToolButton* b, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      self->fit_to_window = gtk_toggle_tool_button_get_active(b);
      self->update_canvas_size();
    }), this);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), fit_item, -1);
    zoom_fit_btn = GTK_WIDGET(fit_item);

    zoom_100_btn = add_tool("zoom-original", "100%", "Actual size (Ctrl+0)", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      self->fit_to_window = false;
      self->zoom = 1.0;
      gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(self->zoom_fit_btn), FALSE);
      self->update_canvas_size();
    }));
    zoom_in_btn = add_tool("zoom-in", nullptr, "Zoom In (Ctrl+=)", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      static_cast<PreviewApp*>(data)->step_zoom(true);
    }));

    rot_left_btn = add_tool("object-rotate-left", nullptr, "Rotate Left", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      self->rotation_deg = (self->rotation_deg + 270) % 360;
      self->update_canvas_size();
    }));
    rot_right_btn = add_tool("object-rotate-right", nullptr, "Rotate Right", G_CALLBACK(+[](GtkToolButton*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      self->rotation_deg = (self->rotation_deg + 90) % 360;
      self->update_canvas_size();
    }));

    // Stack: empty / canvas / text
    stack = gtk_stack_new();
    gtk_box_pack_start(GTK_BOX(root), stack, TRUE, TRUE, 0);

    empty_label = gtk_label_new("Click Open (Ctrl+O) or pass a file path to preview images, PDFs, or text.");
    gtk_stack_add_named(GTK_STACK(stack), empty_label, "empty");

    canvas_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    canvas = gtk_drawing_area_new();
    gtk_container_add(GTK_CONTAINER(canvas_scroll), canvas);
    gtk_stack_add_named(GTK_STACK(stack), canvas_scroll, "canvas");
    g_signal_connect(canvas, "draw", G_CALLBACK(+[](GtkWidget*, cairo_t* cr, gpointer data) -> gboolean {
      static_cast<PreviewApp*>(data)->draw_canvas(cr);
      return TRUE;
    }), this);
    g_signal_connect(canvas_scroll, "size-allocate", G_CALLBACK(+[](GtkWidget*, GdkRectangle*, gpointer data) {
      auto* self = static_cast<PreviewApp*>(data);
      if (self->fit_to_window) self->update_status_bar();
    }), this);

    text_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(text_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(text_view), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text_view), 10);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(text_view), 10);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(text_view), 8);
    gtk_container_add(GTK_CONTAINER(text_scroll), text_view);
    gtk_stack_add_named(GTK_STACK(stack), text_scroll, "text");

    status_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0.0f);
    gtk_widget_set_margin_start(status_label, 8);
    gtk_widget_set_margin_end(status_label, 8);
    gtk_widget_set_margin_top(status_label, 4);
    gtk_widget_set_margin_bottom(status_label, 4);
    gtk_box_pack_start(GTK_BOX(root), status_label, FALSE, FALSE, 0);

    g_signal_connect(window, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer data) -> gboolean {
      auto* self = static_cast<PreviewApp*>(data);
      const bool ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
      if (ctrl && (ev->keyval == GDK_KEY_o || ev->keyval == GDK_KEY_O)) { self->open_dialog(); return TRUE; }
      if (ctrl && (ev->keyval == GDK_KEY_q || ev->keyval == GDK_KEY_Q)) { gtk_widget_destroy(self->window); return TRUE; }
      if (ctrl && (ev->keyval == GDK_KEY_equal || ev->keyval == GDK_KEY_plus || ev->keyval == GDK_KEY_KP_Add)) {
        self->step_zoom(true); return TRUE;
      }
      if (ctrl && (ev->keyval == GDK_KEY_minus || ev->keyval == GDK_KEY_KP_Subtract)) {
        self->step_zoom(false); return TRUE;
      }
      if (ctrl && ev->keyval == GDK_KEY_0) {
        self->fit_to_window = false;
        self->zoom = 1.0;
        gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(self->zoom_fit_btn), FALSE);
        self->update_canvas_size();
        return TRUE;
      }
      if (ctrl && (ev->keyval == GDK_KEY_f || ev->keyval == GDK_KEY_F)) {
        gtk_toggle_tool_button_set_active(GTK_TOGGLE_TOOL_BUTTON(self->zoom_fit_btn), TRUE);
        return TRUE;
      }
      if (self->kind == midnight::PreviewKind::pdf) {
        if (ev->keyval == GDK_KEY_Page_Down) { self->set_pdf_page(self->pdf_page_index + 1); return TRUE; }
        if (ev->keyval == GDK_KEY_Page_Up) { self->set_pdf_page(self->pdf_page_index - 1); return TRUE; }
      }
      if (self->kind != midnight::PreviewKind::text) {
        if (ev->keyval == GDK_KEY_Left && self->sibling_index > 0) {
          self->open_file(self->siblings[static_cast<std::size_t>(self->sibling_index - 1)]);
          return TRUE;
        }
        if (ev->keyval == GDK_KEY_Right && self->sibling_index >= 0 &&
            static_cast<std::size_t>(self->sibling_index + 1) < self->siblings.size()) {
          self->open_file(self->siblings[static_cast<std::size_t>(self->sibling_index + 1)]);
          return TRUE;
        }
      }
      return FALSE;
    }), this);

    gtk_widget_show_all(window);
    gtk_stack_set_visible_child_name(GTK_STACK(stack), "empty");
    update_toolbar_visibility();
    update_status_bar();
  }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--version") {
    g_print("midnightbsd-preview %s\n", MIDNIGHT_WM_VERSION);
    return 0;
  }
  auto* app = gtk_application_new("org.midnightbsd.Workspace.Preview", G_APPLICATION_HANDLES_OPEN);
  PreviewApp preview;
  g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication* application, gpointer data) {
    auto* self = static_cast<PreviewApp*>(data);
    if (!self->window) self->build_ui(application);
    else gtk_window_present(GTK_WINDOW(self->window));
  }), &preview);
  g_signal_connect(app, "open", G_CALLBACK(+[](GtkApplication* application, GFile** files, gint n_files,
                                               const gchar*, gpointer data) {
    auto* self = static_cast<PreviewApp*>(data);
    if (!self->window) self->build_ui(application);
    else gtk_window_present(GTK_WINDOW(self->window));
    if (n_files > 0 && files[0]) {
      gchar* path = g_file_get_path(files[0]);
      if (path) {
        self->open_file(path);
        g_free(path);
      }
    }
  }), &preview);
  const int status = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  return status;
}
