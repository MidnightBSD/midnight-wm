// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "display_text.hpp"

#include <gtk/gtk.h>

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Candidate {
  bool is_window{};
  std::string id;
  std::string label;
};

std::vector<Candidate> read_candidates(std::string& app_id, std::string& caps_summary) {
  std::vector<Candidate> out;
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) continue;
    std::istringstream iss(line);
    std::string kind;
    if (!std::getline(iss, kind, '\t')) continue;
    if (kind == "A") {
      std::string a, c;
      std::getline(iss, a, '\t');
      std::getline(iss, c);
      app_id = midnight::sanitize_display_text(a);
      caps_summary = midnight::sanitize_display_text(c);
    } else if (kind == "M") {
      std::string idx, name, geom, prim;
      std::getline(iss, idx, '\t');
      std::getline(iss, name, '\t');
      std::getline(iss, geom, '\t');
      std::getline(iss, prim);
      std::string label = "Monitor: " + midnight::sanitize_display_text(name) + " (" +
                          midnight::sanitize_display_text(geom) + (prim == "1" ? ", primary)" : ")");
      out.push_back({false, idx, std::move(label)});
    } else if (kind == "W") {
      std::string wid, title, app;
      std::getline(iss, wid, '\t');
      std::getline(iss, title, '\t');
      std::getline(iss, app);
      std::string clean_title = midnight::sanitize_display_text(title);
      std::string clean_app = midnight::sanitize_display_text(app);
      std::string label = "Window: " + (clean_title.empty() ? "(untitled)" : clean_title);
      if (!clean_app.empty()) label += " [" + clean_app + "]";
      out.push_back({true, wid, std::move(label)});
    }
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  gtk_init(&argc, &argv);

  std::string app_id = "Application";
  std::string caps_summary = "Screen sharing";
  const auto candidates = read_candidates(app_id, caps_summary);
  if (candidates.empty()) return 2;

  auto* dialog = gtk_dialog_new_with_buttons(
      "Share Screen or Remote Control",
      nullptr,
      GTK_DIALOG_MODAL,
      "_Cancel", GTK_RESPONSE_CANCEL,
      "_Share", GTK_RESPONSE_ACCEPT,
      nullptr);
  gtk_window_set_default_size(GTK_WINDOW(dialog), 460, 340);

  auto* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
  gtk_container_set_border_width(GTK_CONTAINER(content), 12);
  gtk_box_set_spacing(GTK_BOX(content), 8);

  const std::string prompt = (app_id.empty() ? "An application" : app_id) +
                             " is requesting: " + caps_summary + ".";
  auto* header = gtk_label_new(prompt.c_str());
  gtk_label_set_line_wrap(GTK_LABEL(header), TRUE);
  gtk_label_set_xalign(GTK_LABEL(header), 0.0f);
  gtk_box_pack_start(GTK_BOX(content), header, FALSE, FALSE, 0);

  auto* list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_SINGLE);
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    auto* lbl = gtk_label_new(candidates[i].label.c_str());
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_margin_start(lbl, 6);
    gtk_widget_set_margin_end(lbl, 6);
    gtk_widget_set_margin_top(lbl, 5);
    gtk_widget_set_margin_bottom(lbl, 5);
    auto* row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), lbl);
    g_object_set_data(G_OBJECT(row), "idx", GSIZE_TO_POINTER(i));
    gtk_container_add(GTK_CONTAINER(list), row);
    if (i == 0) gtk_list_box_select_row(GTK_LIST_BOX(list), GTK_LIST_BOX_ROW(row));
  }

  auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_container_add(GTK_CONTAINER(scroll), list);
  gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0);

  auto* note = gtk_label_new("You can stop sharing at any time from the panel indicator.");
  gtk_label_set_xalign(GTK_LABEL(note), 0.0f);
  gtk_box_pack_start(GTK_BOX(content), note, FALSE, FALSE, 0);

  gtk_widget_show_all(dialog);
  const gint response = gtk_dialog_run(GTK_DIALOG(dialog));
  int exit_code = 1;
  if (response == GTK_RESPONSE_ACCEPT) {
    if (auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list))) {
      const std::size_t idx = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(row), "idx"));
      if (idx < candidates.size()) {
        std::cout << (candidates[idx].is_window ? "window:" : "monitor:") << candidates[idx].id << '\n';
        exit_code = 0;
      }
    }
  }
  gtk_widget_destroy(dialog);
  return exit_code;
}
