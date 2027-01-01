// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause

#include "calendar_core.hpp"
#include "display_text.hpp"

#include <gtk/gtk.h>

#include <ctime>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#ifndef MIDNIGHT_WM_VERSION
#define MIDNIGHT_WM_VERSION "dev"
#endif

namespace {

struct CalendarApp {
  midnight::CalendarStore store;
  std::filesystem::path file_path;
  GtkWidget* window{};
  GtkWidget* gtk_cal{};
  GtkWidget* date_heading{};
  GtkWidget* event_list{};
  GtkWidget* edit_btn{};
  GtkWidget* delete_btn{};
  GtkWidget* status_label{};
  std::vector<midnight::CalendarEntry> day_entries;

  midnight::CalendarDate selected_date() const {
    guint year = 0, month = 0, day = 0;
    gtk_calendar_get_date(GTK_CALENDAR(gtk_cal), &year, &month, &day);
    return midnight::CalendarDate{
        static_cast<int>(year),
        static_cast<int>(month) + 1,
        static_cast<int>(day),
    };
  }

  void fail(const std::string& message) {
    auto* dialog = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", midnight::sanitize_display_text(message).c_str());
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
  }

  void update_month_marks() {
    guint year = 0, month = 0, day = 0;
    gtk_calendar_get_date(GTK_CALENDAR(gtk_cal), &year, &month, &day);
    gtk_calendar_clear_marks(GTK_CALENDAR(gtk_cal));
    const auto marked = store.marked_days_in_month(static_cast<int>(year), static_cast<int>(month) + 1);
    for (int d : marked) {
      gtk_calendar_mark_day(GTK_CALENDAR(gtk_cal), static_cast<guint>(d));
    }
  }

  void update_day_events() {
    const auto date = selected_date();
    const auto day = static_cast<GDateDay>(date.day);
    const auto month = static_cast<GDateMonth>(date.month);
    const auto year = static_cast<GDateYear>(date.year);
    if (g_date_valid_dmy(day, month, year)) {
      auto* gdate = g_date_new_dmy(day, month, year);
      char buf[128]{};
      g_date_strftime(buf, sizeof(buf), "%A, %B %e, %Y", gdate);
      g_date_free(gdate);
      auto* escaped = g_markup_escape_text(buf, -1);
      const std::string markup = std::string("<b>") + escaped + "</b>";
      gtk_label_set_markup(GTK_LABEL(date_heading), markup.c_str());
      g_free(escaped);
    }

    auto* children = gtk_container_get_children(GTK_CONTAINER(event_list));
    for (auto* p = children; p; p = p->next) gtk_widget_destroy(GTK_WIDGET(p->data));
    g_list_free(children);

    day_entries = store.entries_for_date(date);
    if (day_entries.size() > 512) {
      day_entries.resize(512);
      auto* notice = gtk_label_new("Showing the first 512 events.");
      gtk_list_box_insert(GTK_LIST_BOX(event_list), notice, -1);
      auto* row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(event_list), 0);
      g_object_set_data(G_OBJECT(row), "entry-index", GINT_TO_POINTER(-1));
    }
    if (day_entries.empty()) {
      auto* empty = gtk_label_new("No events for this date.");
      gtk_label_set_xalign(GTK_LABEL(empty), 0.0f);
      gtk_widget_set_margin_top(empty, 8);
      gtk_widget_set_margin_start(empty, 8);
      gtk_list_box_insert(GTK_LIST_BOX(event_list), empty, -1);
    } else {
      for (std::size_t i = 0; i < day_entries.size(); ++i) {
        const auto& e = day_entries[i];
        auto* row = gtk_list_box_row_new();
        auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_margin_top(box, 6);
        gtk_widget_set_margin_bottom(box, 6);
        gtk_widget_set_margin_start(box, 8);
        gtk_widget_set_margin_end(box, 8);

        auto preview = midnight::sanitize_display_text(std::string_view(e.description).substr(0, 4096));
        if (e.description.size() > 4096) preview += "…";
        auto* desc = gtk_label_new(preview.c_str());
        gtk_label_set_xalign(GTK_LABEL(desc), 0.0f);
        gtk_label_set_line_wrap(GTK_LABEL(desc), TRUE);

        const std::string meta_text = midnight::sanitize_display_text(e.date_spec) + "  ·  " +
            (e.editable ? "Personal" : midnight::sanitize_display_text(e.source));
        auto* meta = gtk_label_new(nullptr);
        auto* escaped = g_markup_escape_text(meta_text.c_str(), -1);
        const std::string meta_markup = std::string("<small>") + escaped + "</small>";
        gtk_label_set_markup(GTK_LABEL(meta), meta_markup.c_str());
        g_free(escaped);
        gtk_label_set_xalign(GTK_LABEL(meta), 0.0f);

        gtk_box_pack_start(GTK_BOX(box), desc, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), meta, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(row), box);
        g_object_set_data(G_OBJECT(row), "entry-index", GINT_TO_POINTER(static_cast<int>(i)));
        gtk_list_box_insert(GTK_LIST_BOX(event_list), row, -1);
      }
    }
    gtk_widget_show_all(event_list);
    update_selection_buttons();
  }

  void update_selection_buttons() {
    auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(event_list));
    bool can_edit = false;
    if (row) {
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "entry-index"));
      if (idx >= 0 && static_cast<std::size_t>(idx) < day_entries.size()) {
        can_edit = day_entries[static_cast<std::size_t>(idx)].editable;
      }
    }
    gtk_widget_set_sensitive(edit_btn, can_edit);
    gtk_widget_set_sensitive(delete_btn, can_edit);
  }

  void reload_file(const std::filesystem::path& path) {
    if (auto res = store.load(path); !res) {
      fail("Could not load calendar file:\n" + res.error());
      return;
    }
    file_path = store.user_file();
    update_month_marks();
    update_day_events();
    const std::string msg = "File: " + midnight::sanitize_display_text(file_path.string()) + " (" +
        std::to_string(store.all_entries().size()) + " entries loaded)";
    gtk_label_set_text(GTK_LABEL(status_label), msg.c_str());
  }

  void prompt_event_dialog(const midnight::CalendarEntry* existing) {
    std::string first;
    if (existing) {
      first = existing->description.substr(0, existing->description.find('\n'));
      if (first.size() > 65534 || midnight::sanitize_display_text(first) != first) {
        fail("Edit this description in a text editor to preserve its original bytes.");
        return;
      }
    }
    auto* dialog = gtk_dialog_new_with_buttons(
        existing ? "Edit Calendar Event" : "Add Calendar Event",
        GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL,
        existing ? "_Save" : "_Add", GTK_RESPONSE_ACCEPT, nullptr);
    auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    auto* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_container_add(GTK_CONTAINER(area), grid);

    const auto date = selected_date();
    auto* date_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(date_entry),
        existing ? existing->date_spec.c_str()
                 : midnight::format_calendar_date_spec(date.month, date.day).c_str());
    gtk_widget_set_tooltip_text(date_entry,
        "calendar(1) date format: YYYY/MM/DD, MM/DD, */15, 05/MonLast, Easter, Jan 1, etc.");

    auto* desc_entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(desc_entry), 40);
    if (existing) gtk_entry_set_text(GTK_ENTRY(desc_entry), first.c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(desc_entry), "Event description");

    auto* hint = gtk_label_new(existing && !existing->continuations.empty()
        ? "Editing the first line. Continuation lines will be preserved."
        : "Examples: 12/25, 05/MonLast, */01, Easter");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);

    auto add_row = [&](int r, const char* lbl, GtkWidget* w) {
      auto* l = gtk_label_new(lbl);
      gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
      gtk_widget_set_hexpand(w, TRUE);
      gtk_grid_attach(GTK_GRID(grid), l, 0, r, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), w, 1, r, 1, 1);
    };
    add_row(0, "Date spec", date_entry);
    add_row(1, "Description", desc_entry);
    gtk_grid_attach(GTK_GRID(grid), hint, 1, 2, 1, 1);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(desc_entry);

    const int resp = gtk_dialog_run(GTK_DIALOG(dialog));
    const std::string spec = gtk_entry_get_text(GTK_ENTRY(date_entry));
    const std::string desc = gtk_entry_get_text(GTK_ENTRY(desc_entry));
    gtk_widget_destroy(dialog);
    if (resp != GTK_RESPONSE_ACCEPT) return;

    auto edited = store;
    auto res = existing
        ? edited.update_entry(existing->line_index, spec, desc)
        : edited.add_entry(spec, desc);
    if (!res) {
      fail(res.error());
      return;
    }
    if (auto saved = edited.save(); !saved) {
      fail(saved.error());
      return;
    }
    store = std::move(edited);
    update_month_marks();
    update_day_events();
    gtk_label_set_text(GTK_LABEL(status_label),
        (std::string("Saved to ") + midnight::sanitize_display_text(file_path.string())).c_str());
  }

  void import_icalendar(const std::filesystem::path& path) {
    auto staged = store;
    const auto plan = staged.import_icalendar(path);
    if (!plan) {
      fail(plan.error());
      return;
    }
    const auto count = plan->lines.size();
    auto* dialog = gtk_dialog_new_with_buttons("Review iCalendar Import", GTK_WINDOW(window),
        GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Import", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, count > 0);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 620, 400);
    auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area), 12);
    gtk_box_set_spacing(GTK_BOX(area), 8);

    const auto target = "Add to " + midnight::sanitize_display_text(file_path.string());
    auto* destination = gtk_label_new(target.c_str());
    gtk_label_set_xalign(GTK_LABEL(destination), 0);
    gtk_label_set_ellipsize(GTK_LABEL(destination), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_tooltip_text(destination, target.c_str());
    gtk_box_pack_start(GTK_BOX(area), destination, FALSE, FALSE, 0);
    const auto counts = std::format("{} new    {} duplicates    {} cancelled    {} unsupported series    {} invalid",
        count, plan->duplicates, plan->cancelled, plan->unsupported, plan->invalid);
    auto* summary = gtk_label_new(counts.c_str());
    gtk_label_set_xalign(GTK_LABEL(summary), 0);
    gtk_box_pack_start(GTK_BOX(area), summary, FALSE, FALSE, 0);

    auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    auto* preview = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(preview), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(preview), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(preview), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(preview), GTK_WRAP_WORD_CHAR);
    std::string text;
    for (const auto& line : plan->lines) text += line + "\n";
    if (text.empty()) text = "No new reminders to import.";
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(preview)), text.c_str(), -1);
    gtk_container_add(GTK_CONTAINER(scroll), preview);
    gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 0);
    auto* note = gtk_label_new("YYYY/MM/DD is a single date. MM/DD repeats every year.\n"
                               "Times use the original time zone. Alarms and attachments are omitted.");
    gtk_label_set_xalign(GTK_LABEL(note), 0);
    gtk_box_pack_start(GTK_BOX(area), note, FALSE, FALSE, 0);
    gtk_widget_show_all(dialog);
    const int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (response != GTK_RESPONSE_ACCEPT || !count) return;

    if (auto saved = staged.save(); !saved) {
      fail(saved.error());
      return;
    }
    store = std::move(staged);
    update_month_marks();
    update_day_events();
    const auto message = std::format("Imported {} reminder{} into {}", count, count == 1 ? "" : "s",
                                      midnight::sanitize_display_text(file_path.string()));
    gtk_label_set_text(GTK_LABEL(status_label), message.c_str());
  }

  void choose_file(bool importing) {
    auto* dialog = gtk_file_chooser_dialog_new(importing ? "Import iCalendar File" : "Open calendar(1) file",
        GTK_WINDOW(window), GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL,
        importing ? "_Review" : "_Open", GTK_RESPONSE_ACCEPT, nullptr);
    if (importing) {
      auto* filter = gtk_file_filter_new();
      gtk_file_filter_set_name(filter, "iCalendar files (*.ics)");
      gtk_file_filter_add_pattern(filter, "*.ics");
      gtk_file_filter_add_pattern(filter, "*.ICS");
      gtk_file_filter_add_mime_type(filter, "text/calendar");
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
      auto* all = gtk_file_filter_new();
      gtk_file_filter_set_name(all, "All files");
      gtk_file_filter_add_pattern(all, "*");
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all);
    }
    gchar* path = nullptr;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
      path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    gtk_widget_destroy(dialog);
    if (!path) return;
    if (importing) import_icalendar(path);
    else reload_file(path);
    g_free(path);
  }

  void prompt_system_calendars() {
    const auto available = midnight::CalendarStore::list_system_calendars();
    if (available.empty()) {
      fail("No system calendar files were found in /usr/share/calendar.");
      return;
    }
    auto* dialog = gtk_dialog_new_with_buttons("System Calendars (#include)",
        GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 340, 420);
    auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));

    auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    gtk_container_add(GTK_CONTAINER(scroll), box);
    gtk_container_add(GTK_CONTAINER(area), scroll);

    std::vector<std::pair<std::string, GtkWidget*>> checks;
    for (const auto& name : available) {
      auto* chk = gtk_check_button_new_with_label(midnight::sanitize_display_text(name).c_str());
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chk), store.has_include(name));
      gtk_box_pack_start(GTK_BOX(box), chk, FALSE, FALSE, 0);
      checks.emplace_back(name, chk);
    }
    gtk_widget_show_all(dialog);

    const int resp = gtk_dialog_run(GTK_DIALOG(dialog));
    if (resp == GTK_RESPONSE_ACCEPT) {
      auto edited = store;
      bool changed = false;
      for (const auto& [name, chk] : checks) {
        const bool enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(chk));
        if (enabled != store.has_include(name)) {
          changed = true;
          if (auto r = edited.set_include(name, enabled); !r) {
            fail(r.error());
            gtk_widget_destroy(dialog);
            return;
          }
        }
      }
      if (!changed) {
        gtk_widget_destroy(dialog);
        return;
      }
      if (auto saved = edited.save(); !saved) {
        fail(saved.error());
      } else {
        store = std::move(edited);
        update_month_marks();
        update_day_events();
        gtk_label_set_text(GTK_LABEL(status_label),
            (std::string("Updated includes in ") + midnight::sanitize_display_text(file_path.string())).c_str());
      }
    }
    gtk_widget_destroy(dialog);
  }

  void jump_to_today() {
    const std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_r(&now, &tm_now);
    gtk_calendar_select_month(GTK_CALENDAR(gtk_cal),
        static_cast<guint>(tm_now.tm_mon),
        static_cast<guint>(tm_now.tm_year + 1900));
    gtk_calendar_select_day(GTK_CALENDAR(gtk_cal), static_cast<guint>(tm_now.tm_mday));
    update_month_marks();
    update_day_events();
  }

  void build_ui(GtkApplication* app) {
    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "MidnightBSD Calendar");
    gtk_window_set_icon_name(GTK_WINDOW(window), "x-office-calendar");
    gtk_window_set_default_size(GTK_WINDOW(window), 720, 460);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    gtk_container_set_border_width(GTK_CONTAINER(window), 10);
    g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget* w, gpointer data) {
      auto* self = static_cast<CalendarApp*>(data);
      if (self->window == w) self->window = nullptr;
    }), this);

    auto* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add(GTK_CONTAINER(window), root);

    // Toolbar
    auto* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(root), bar, FALSE, FALSE, 0);

    auto* today_btn = gtk_button_new_with_mnemonic("_Today");
    auto* add_btn = gtk_button_new_with_mnemonic("_Add Event…");
    auto* includes_btn = gtk_button_new_with_mnemonic("_Calendars…");
    auto* import_btn = gtk_button_new_with_mnemonic("_Import…");
    gtk_widget_set_tooltip_text(import_btn, "Import an iCalendar (.ics) file");
    auto* open_btn = gtk_button_new_with_mnemonic("_Open…");
    auto* reload_btn = gtk_button_new_with_mnemonic("_Reload");
    gtk_box_pack_start(GTK_BOX(bar), today_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), add_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), includes_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), import_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), reload_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), open_btn, FALSE, FALSE, 0);

    // Split pane: GtkCalendar left, events right
    auto* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_position(GTK_PANED(paned), 280);
    gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);

    gtk_cal = gtk_calendar_new();
    gtk_paned_pack1(GTK_PANED(paned), gtk_cal, FALSE, FALSE);

    auto* right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(right, 8);
    gtk_paned_pack2(GTK_PANED(paned), right, TRUE, FALSE);

    date_heading = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(date_heading), 0.0f);
    gtk_box_pack_start(GTK_BOX(right), date_heading, FALSE, FALSE, 0);

    auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    event_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(event_list), GTK_SELECTION_SINGLE);
    gtk_container_add(GTK_CONTAINER(scroll), event_list);
    gtk_box_pack_start(GTK_BOX(right), scroll, TRUE, TRUE, 0);

    auto* action_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    edit_btn = gtk_button_new_with_mnemonic("_Edit…");
    delete_btn = gtk_button_new_with_mnemonic("_Delete");
    gtk_box_pack_start(GTK_BOX(action_row), edit_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(action_row), delete_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right), action_row, FALSE, FALSE, 0);

    status_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_box_pack_start(GTK_BOX(root), status_label, FALSE, FALSE, 0);

    // Signals
    g_signal_connect(today_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<CalendarApp*>(data)->jump_to_today();
    }), this);
    g_signal_connect(add_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<CalendarApp*>(data)->prompt_event_dialog(nullptr);
    }), this);
    g_signal_connect(includes_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<CalendarApp*>(data)->prompt_system_calendars();
    }), this);
    g_signal_connect(reload_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<CalendarApp*>(data);
      self->reload_file(self->file_path);
    }), this);
    g_signal_connect(open_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<CalendarApp*>(data)->choose_file(false);
    }), this);
    g_signal_connect(import_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<CalendarApp*>(data)->choose_file(true);
    }), this);

    g_signal_connect(gtk_cal, "day-selected", G_CALLBACK(+[](GtkCalendar*, gpointer data) {
      static_cast<CalendarApp*>(data)->update_day_events();
    }), this);
    g_signal_connect(gtk_cal, "month-changed", G_CALLBACK(+[](GtkCalendar*, gpointer data) {
      auto* self = static_cast<CalendarApp*>(data);
      self->update_month_marks();
      self->update_day_events();
    }), this);
    g_signal_connect(event_list, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow*, gpointer data) {
      static_cast<CalendarApp*>(data)->update_selection_buttons();
    }), this);

    g_signal_connect(edit_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<CalendarApp*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->event_list));
      if (!row) return;
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "entry-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->day_entries.size()) return;
      const auto& entry = self->day_entries[static_cast<std::size_t>(idx)];
      if (entry.editable) self->prompt_event_dialog(&entry);
    }), this);

    g_signal_connect(delete_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<CalendarApp*>(data);
      auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->event_list));
      if (!row) return;
      const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "entry-index"));
      if (idx < 0 || static_cast<std::size_t>(idx) >= self->day_entries.size()) return;
      const auto& entry = self->day_entries[static_cast<std::size_t>(idx)];
      if (!entry.editable) return;
      auto edited = self->store;
      if (auto r = edited.remove_entry(entry.line_index); !r) {
        self->fail(r.error());
        return;
      }
      if (auto saved = edited.save(); !saved) {
        self->fail(saved.error());
        return;
      }
      self->store = std::move(edited);
      self->update_month_marks();
      self->update_day_events();
      gtk_label_set_text(GTK_LABEL(self->status_label),
          (std::string("Deleted event from ") + midnight::sanitize_display_text(self->file_path.string())).c_str());
    }), this);

    if (file_path.empty()) file_path = midnight::CalendarStore::default_user_calendar_path();
    reload_file(file_path);
    gtk_widget_show_all(window);
  }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--version") {
    g_print("midnightbsd-calendar %s\n", MIDNIGHT_WM_VERSION);
    return 0;
  }
  CalendarApp cal;
  if (argc == 2 && argv[1][0] != '-') {
    cal.file_path = argv[1];
  }
  auto* app = gtk_application_new("org.midnightbsd.Workspace.Calendar", G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication* application, gpointer data) {
    auto* self = static_cast<CalendarApp*>(data);
    if (self->window) {
      gtk_window_present(GTK_WINDOW(self->window));
      return;
    }
    self->build_ui(application);
  }), &cal);
  const int status = g_application_run(G_APPLICATION(app), argc > 1 && argv[1][0] != '-' ? 1 : argc, argv);
  g_object_unref(app);
  return status;
}
