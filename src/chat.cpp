// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_core.hpp"
#include "chat_attachments.hpp"
#include "chat_transcript.hpp"
#include "chat_tools.hpp"
#include "display_text.hpp"
#include <cmath>
#include <gtk/gtk.h>
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace {
using namespace midnight::chat;
std::string contents(GtkWidget* view) {
  auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
  GtkTextIter first, last; gtk_text_buffer_get_bounds(buffer, &first, &last);
  auto* text = gtk_text_buffer_get_text(buffer, &first, &last, FALSE);
  std::string result(text); g_free(text); return result;
}
void accessible(GtkWidget* w, const char* name) { atk_object_set_name(gtk_widget_get_accessible(w), name); }
// Saved credentials stay out of GTK's editable buffer. Only a replacement
// entered in this dialog can change them, unless explicitly removed.
void setup_secret(GtkWidget* widget, bool saved) {
  auto* field = GTK_ENTRY(widget);
  gtk_entry_set_visibility(field, FALSE);
  gtk_entry_set_input_purpose(field, GTK_INPUT_PURPOSE_PASSWORD);
  gtk_entry_set_placeholder_text(field, saved ? "Saved — leave blank to keep" : "Enter API key");
}
std::string edited_secret(GtkWidget* widget, const std::string& saved, const std::string& label) {
  const char* first = gtk_entry_get_text(GTK_ENTRY(widget));
  if (!*first) return saved;
  // GtkEntry provides UTF-8. Discard clipboard padding only at the edges.
  // Never join separate lines or silently remove characters inside a key.
  const auto padding = [](gunichar c) {
    return g_unichar_isspace(c) || c == 0x200b || c == 0xfeff || c == 0x2060;
  };
  while (*first && padding(g_utf8_get_char(first))) first = g_utf8_next_char(first);
  const char* end = first;
  for (auto* p = first; *p; p = g_utf8_next_char(p))
    if (!padding(g_utf8_get_char(p))) end = g_utf8_next_char(p);
  std::string value(first, end);
  if (value.empty()) throw std::runtime_error(label + " contains only whitespace. Paste the key or clear the field.");
  if (value.find_first_not_of('*') == std::string::npos ||
      value.find("•") != std::string::npos || value.find("●") != std::string::npos)
    throw std::runtime_error(label + " appears masked. Paste the actual key or leave the field blank to keep the saved key.");
  for (unsigned char c : value)
    if (c < 33 || c > 126)
      throw std::runtime_error(label + " contains a space, line break or non-ASCII character. Copy just the key on one line.");
  return value;
}
struct Chat;
struct Job {
  Chat* owner{};
  Settings settings;
  Thread thread;
  bool listing{}, compacting{}, detecting{};
  DailyBudget daily;
  ContextInfo context;
  std::vector<std::string> models;
  std::string error, replacement;
  std::mutex preview_mutex;
  std::string pending;
  bool reset_preview{};
  guint preview_timer{};
  void queue_text(std::string_view text) {
    std::lock_guard lock(preview_mutex);
    if (text.empty()) { reset_preview = true; pending.clear(); }
    else pending += text;
  }
};
struct Chat {
  GtkApplication* app{};
  GtkWidget *window{}, *list{}, *transcript{}, *input{}, *status{}, *send{}, *stop{}, *model{}, *refresh{}, *detect{}, *settings_button{}, *stats_button{}, *remove{}, *reset{}, *compact_button{};
  GtkWidget *stats_window{}, *stats_summary{};
  GtkListStore* stats_store{};
  std::map<std::string, ModelStats> model_stats;
  std::filesystem::path settings_path{std::filesystem::path(g_get_user_config_dir()) / "midnightbsd-chat/settings.json"};
  std::filesystem::path history_path{std::filesystem::path(g_get_user_data_dir()) / "midnightbsd-chat/conversations.json"};
  Settings settings;
  ServerProfiles profiles;
  GtkWidget *tls_warning{};
  GtkWidget *server{}, *add_server{}, *remove_server{};
  bool selecting_server{}, selecting_project{};
  GtkWidget *project_picker{}, *project_options{}, *new_chat{}, *temporary_chat{};
  std::string project_id;
  // Transcript scrolling. render() arms follow_transcript so the view pins to
  // the newest message while GtkTextView lays the replaced buffer out; the
  // user scrolling away clears it until the next render.
  GtkAdjustment* transcript_scroll{};
  GtkWidget *search_chats{}, *archived{}, *manage{}, *pin_item{}, *archive_item{};
  GtkWidget *attach{}, *file_bar{}, *file_list{}, *prompts{};
  std::map<std::string, std::vector<Attachment>> pending_files;
  GtkWidget *find_bar{}, *find_entry{}, *find_result{};
  bool follow_transcript{}, scrolling_transcript{};
  std::vector<Thread> threads;
  std::string selected, active, preview;
  Transcript display;
  std::vector<GtkWidget*> turn_rows;
  GtkWidget* markdown{};
  int popup_offset{-1};
  std::unordered_map<std::string, std::string> drafts;
  guint deadline{};
  bool timed_out{};
  GCancellable* cancellable{};
  bool history_ok{true}, settings_ok{true}, rebuilding{}, startup_failed{};
  ~Chat() { if (cancellable) g_object_unref(cancellable); }
  Thread* current() {
    auto it = std::find_if(threads.begin(), threads.end(), [&](const auto& t) { return t.id == selected && t.project_id == project_id; });
    return it == threads.end() ? nullptr : &*it;
  }
  void message(const std::string& text) { if (window) gtk_label_set_text(GTK_LABEL(status), text.c_str()); }
  // Called on the worker thread after each summarized turn; the label updates
  // on the GTK thread while the job is still running.
  void report_progress(std::size_t done, std::size_t total) {
    struct Update { Chat* self; std::size_t done, total; };
    g_main_context_invoke_full(nullptr, G_PRIORITY_DEFAULT, +[](gpointer p) -> gboolean {
      auto& u = *static_cast<Update*>(p);
      if (u.self->window && u.self->cancellable)
        u.self->message("Summarizing older context… " + std::to_string(u.done) + " of " + std::to_string(u.total) +
            " earlier messages folded into the summary. The full transcript is retained.");
      return G_SOURCE_REMOVE;
    }, new Update{this, done, total}, +[](gpointer p) { delete static_cast<Update*>(p); });
  }
  void error_dialog(const std::string& text) {
    auto* d = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", text.c_str());
    gtk_dialog_run(GTK_DIALOG(d)); gtk_widget_destroy(d);
  }
  bool persist() {
    if (!history_ok) return false;
    try { save_threads(history_path, threads); return true; }
    catch (const std::exception& e) { message(std::string("Could not save conversations: ") + e.what()); return false; }
  }
  static ServerProfile& chosen(ServerProfiles& profiles) {
    auto it = std::find_if(profiles.servers.begin(), profiles.servers.end(),
        [&](const auto& item) { return item.id == profiles.selected; });
    if (it == profiles.servers.end()) throw std::runtime_error("The selected server is missing.");
    return *it;
  }
  ServerProfiles edited_profiles() const {
    auto next = profiles;
    chosen(next).settings = settings;
    chosen(next).settings.model = gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(model))));
    return next;
  }
  void refresh_servers() {
    selecting_server = true;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(server));
    for (const auto& item : profiles.servers)
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(server), item.id.c_str(), item.name.c_str());
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(server), profiles.selected.c_str());
    selecting_server = false;
  }
  void commit_profiles(ServerProfiles next) {
    forget_context_limits();
    save_server_profiles(settings_path, next);
    profiles = std::move(next); settings = chosen(profiles).settings;
    refresh_servers();
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(model));
    gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(model))), settings.model.c_str());
    sensitivity();
  }
  void switch_server(const std::string& id) {
    if (id == profiles.selected) return;
    if (cancellable || !settings_ok) {
      selecting_server = true;
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(server), profiles.selected.c_str());
      selecting_server = false; return;
    }
    try {
      auto next = edited_profiles(); next.selected = id;
      commit_profiles(std::move(next));
      message("Server selected. Review the destination before sharing your conversation.");
    } catch (const std::exception& error) {
      selecting_server = true;
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(server), profiles.selected.c_str());
      selecting_server = false; message(error.what());
    }
  }
  void delete_server() {
    if (cancellable || !settings_ok || profiles.servers.size() <= 1 ||
        !confirm("Remove this server and its saved credentials? Conversations will remain.", "Remove server")) return;
    try {
      auto next = profiles;
      std::erase_if(next.servers, [&](const auto& item) { return item.id == next.selected; });
      next.selected = next.servers.front().id;
      commit_profiles(std::move(next));
      message("Server removed. The current conversation and draft are unchanged.");
    } catch (const std::exception& error) { error_dialog(error.what()); }
  }
  DailyBudget budget() const { return {history_path.parent_path() / "daily-usage.json", profiles.daily_limit}; }
  void sensitivity() {
    if (!window) return;
    gtk_widget_set_visible(tls_warning, settings.ignore_tls_errors);
    const bool busy = cancellable != nullptr;
    gtk_widget_set_sensitive(server, settings_ok && !busy);
    gtk_widget_set_sensitive(add_server, settings_ok && !busy && profiles.servers.size() < max_servers);
    gtk_widget_set_sensitive(remove_server, settings_ok && !busy && profiles.servers.size() > 1);
    const auto* project = profiles.project(project_id);
    const bool bound = project_id.empty() || project;
    for (auto* row : turn_rows) gtk_widget_set_sensitive(row, !busy && bound && history_ok && settings_ok);
    gtk_widget_set_sensitive(new_chat, history_ok && bound);
    gtk_widget_set_sensitive(temporary_chat, history_ok && bound);
    gtk_widget_set_sensitive(project_picker, !busy && settings_ok && history_ok);
    gtk_widget_set_sensitive(project_options, !busy && settings_ok && history_ok && bound);
    gtk_widget_set_sensitive(attach, !busy && current() && (project_id.empty() || (project && project->reads)));
    gtk_widget_set_sensitive(prompts, bound && !busy && current() && settings_ok);
    gtk_widget_set_sensitive(file_bar, !busy);
    gtk_widget_set_sensitive(send, history_ok && bound && !busy && current());
    gtk_widget_set_sensitive(stop, busy);
    gtk_widget_set_sensitive(detect, settings_ok && !busy);
    gtk_widget_set_sensitive(refresh, settings_ok && !busy);
    gtk_widget_set_sensitive(settings_button, settings_ok && !busy);
    gtk_widget_set_sensitive(model, settings_ok && !busy);
    auto* thread = current();
    gtk_widget_set_sensitive(manage, history_ok && thread && !busy);
    gtk_menu_item_set_label(GTK_MENU_ITEM(pin_item), thread && thread->pinned ? "Unpin" : "Pin");
    gtk_menu_item_set_label(GTK_MENU_ITEM(archive_item), thread && thread->archived ? "Restore" : "Archive");
    gtk_widget_set_sensitive(input, bound && thread != nullptr);
    gtk_widget_set_sensitive(remove, history_ok && current() && selected != active);
    gtk_widget_set_sensitive(reset, history_ok && current() && selected != active);
    gtk_widget_set_sensitive(compact_button, bound && history_ok && !busy && current() &&
        current()->messages.size() >= current()->compacted + 4);
  }
  // The worker only touches the job queue. One GTK timer drains it in
  // batches and is removed before the job is released.
  void flush_preview(Job& job) {
    std::string text;
    bool reset;
    {
      std::lock_guard lock(job.preview_mutex);
      text.swap(job.pending);
      reset = job.reset_preview;
      job.reset_preview = false;
    }
    if (reset) clear_preview();
    if (text.empty()) {
      if (selected == active && !preview.empty()) display.update_preview(preview, {});
      return;
    }
    if (preview.empty()) message("Receiving reply…");
    preview += text;
    if (selected == active) {
      display.update_preview(preview, text);
      scroll_transcript_to_end();
    }
  }
  void clear_preview() {
    if (window && selected == active && !preview.empty()) display.clear_preview();
    preview.clear();
  }
  void render(bool preserve_scroll = false) {
    const bool keep = preserve_scroll && !follow_transcript && transcript_scroll;
    const double position = keep ? gtk_adjustment_get_value(transcript_scroll) : 0;
    auto* t = current();
    turn_rows.clear();
    display.render(t, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(markdown)),
        [&](std::size_t index) { return turn_buttons(*t, index); });
    if (t && t->id == active) display.update_preview(preview, preview);
    auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(transcript));
    GtkTextIter end; gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_place_cursor(buffer, &end);
    follow_transcript = !keep;
    if (keep) gtk_adjustment_set_value(transcript_scroll, position);
    else {
      scroll_transcript_to_end();
      // Revalidate the final line after GTK lays out the embedded buttons.
      gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(transcript), gtk_text_buffer_get_insert(buffer),
          0, TRUE, 0, 1);
    }
    sensitivity();
  }
  // The buffer's new height arrives through later adjustment "changed"
  // signals as the text view validates lines, so this runs from that signal
  // as well as directly after render().
  void scroll_transcript_to_end() {
    if (!transcript_scroll || !follow_transcript) return;
    scrolling_transcript = true;
    gtk_adjustment_set_value(transcript_scroll,
        gtk_adjustment_get_upper(transcript_scroll) - gtk_adjustment_get_page_size(transcript_scroll));
    scrolling_transcript = false;
  }
  void rebuild(bool refresh = true) {
    rebuilding = true;
    const std::string query = gtk_entry_get_text(GTK_ENTRY(search_chats));
    const bool archive = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(archived));
    std::vector<const Thread*> visible;
    for (const auto& t : threads)
      if (t.project_id == project_id && (query.empty() ? t.archived == archive : t.matches(query))) visible.push_back(&t);
    std::stable_partition(visible.begin(), visible.end(), [](auto* t) { return t->pinned; });
    if (std::none_of(visible.begin(), visible.end(), [&](auto* t) { return t->id == selected; })) {
      select(visible.empty() ? "" : visible.front()->id);
      refresh = true;
    }
    auto* children = gtk_container_get_children(GTK_CONTAINER(list));
    for (auto* p = children; p; p = p->next) gtk_widget_destroy(GTK_WIDGET(p->data));
    g_list_free(children);
    for (const auto* item : visible) {
      const auto& t = *item;
      std::string title = t.pinned ? "★ " : "";
      if (t.archived) title += "[Archived] ";
      if (t.temporary) title += "[Temporary] ";
      title += midnight::sanitize_display_text(t.title);
      auto* label = gtk_label_new(title.c_str());
      gtk_widget_set_tooltip_text(label, title.c_str());
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
      gtk_widget_set_margin_start(label, 8); gtk_widget_set_margin_end(label, 8);
      gtk_widget_set_margin_top(label, 10); gtk_widget_set_margin_bottom(label, 10);
      auto* row = gtk_list_box_row_new(); gtk_container_add(GTK_CONTAINER(row), label);
      g_object_set_data_full(G_OBJECT(row), "thread", g_strdup(t.id.c_str()), g_free);
      gtk_container_add(GTK_CONTAINER(list), row);
      if (t.id == selected) gtk_list_box_select_row(GTK_LIST_BOX(list), GTK_LIST_BOX_ROW(row));
    }
    gtk_widget_show_all(list);
    rebuilding = false;
    if (refresh) render();
  }
  void select(const std::string& id) {
    if (id != selected && find_bar) {
      gtk_widget_hide(find_bar);
      gtk_entry_set_text(GTK_ENTRY(find_entry), "");
    }
    if (current()) {
      auto text = contents(input);
      if (text.empty()) drafts.erase(selected);
      else drafts[selected] = std::move(text);
    }
    selected = id;
    refresh_files();
    const auto draft = drafts.find(id);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)),
        draft == drafts.end() ? "" : draft->second.c_str(), -1);
  }
  void insert_thread(Thread t) {
    if (!history_ok || t.project_id != project_id || (!project_id.empty() && !profiles.project(project_id))) return;
    threads.insert(threads.begin(), std::move(t));
    if (!threads.front().temporary && !persist()) { threads.erase(threads.begin()); return; }
    rebuilding = true;
    gtk_entry_set_text(GTK_ENTRY(search_chats), "");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(archived), FALSE);
    select(threads.front().id);
    rebuild();
    gtk_widget_grab_focus(input);
  }
  void new_thread(bool temporary = false) {
    char* id = g_uuid_string_random();
    Thread t; t.id = id; t.temporary = temporary; t.project_id = project_id; g_free(id);
    insert_thread(std::move(t));
  }
  void branch_here(std::size_t index) {
    auto* t = current();
    if (!t || cancellable || index >= t->messages.size()) return;
    insert_thread(t->branch(index));
  }
  enum class Metadata { Rename, Pin, Archive };
  void change_metadata(Metadata action, const std::string& title = {}) {
    auto* t = current();
    if (!t || cancellable || !history_ok) return;
    if (action == Metadata::Rename && (!has_message_text(title) || title.size() > max_title_bytes ||
        midnight::sanitize_display_text(title) != title))
      throw std::runtime_error("Use a visible, single-line conversation name of up to 256 bytes.");
    const auto old_title = t->title;
    const bool renamed = t->renamed;
    if (action == Metadata::Rename) { t->title = title; t->renamed = true; }
    if (action == Metadata::Pin) t->pinned = !t->pinned;
    if (action == Metadata::Archive) t->archived = !t->archived;
    if (!t->temporary && !persist()) {
      t->title = old_title; t->renamed = renamed;
      if (action == Metadata::Pin) t->pinned = !t->pinned;
      if (action == Metadata::Archive) t->archived = !t->archived;
      return;
    }
    rebuild(false);
    sensitivity();
  }
  void rename_thread() {
    if (!current() || cancellable) return;
    const auto source = selected;
    auto* d = gtk_dialog_new_with_buttons("Rename conversation", GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Rename", GTK_RESPONSE_OK, nullptr);
    auto* entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(entry), 40);
    gtk_entry_set_max_length(GTK_ENTRY(entry), max_title_bytes);
    gtk_entry_set_text(GTK_ENTRY(entry), current()->title.c_str());
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
    gtk_container_set_border_width(GTK_CONTAINER(d), 10);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), entry);
    gtk_widget_show(entry);
    gtk_widget_grab_focus(entry);
    while (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
      const std::string title = gtk_entry_get_text(GTK_ENTRY(entry));
      if (selected != source) break;
      try { change_metadata(Metadata::Rename, title); break; }
      catch (const std::exception& e) { error_dialog(e.what()); }
    }
    gtk_widget_destroy(d);
  }
  void export_thread(bool formatted) {
    if (!current() || cancellable) return;
    const auto id = selected;
    if (current()->temporary && !confirm("Save a copy of this temporary conversation to disk?")) return;
    auto* chooser = gtk_file_chooser_dialog_new(formatted ? "Export Markdown" : "Export plain text",
        GTK_WINDOW(window), GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL,
        "_Export", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(chooser), TRUE);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), formatted ? "conversation.md" : "conversation.txt");
    GFile* file = nullptr;
    if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT)
      file = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(chooser));
    gtk_widget_destroy(chooser);
    if (!file) return;
    if (current() && selected == id) write_export(file, formatted);
    g_object_unref(file);
  }
  void write_export(GFile* file, bool formatted) {
    const auto data = export_transcript(*current(), formatted);
    GError* error = nullptr;
    const auto flags = static_cast<GFileCreateFlags>(G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION);
    if (!g_file_replace_contents(file, data.data(), data.size(), nullptr, FALSE, flags, nullptr, nullptr, &error)) {
      error_dialog(error->message); g_error_free(error);
    } else message("Exported the selected messages without tool traces or alternate replies.");
  }
  // Keep long endpoints and untrusted arguments readable inside the screen.
  GtkWidget* permission_dialog(const char* title, const std::string& details, const std::string& diff = {}) {
    auto* d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Decline", GTK_RESPONSE_CANCEL, nullptr);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
    auto* view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), details.c_str(), -1);
    auto* area = scroll(view);
    if (!diff.empty()) {
      gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
      auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
      GdkRGBA plus{0.15, 0.76, 0.29, 0.25}, minus{0.93, 0.17, 0.18, 0.25};
      auto* added = gtk_text_buffer_create_tag(buffer, "added", "paragraph-background-rgba", &plus, nullptr);
      auto* removed = gtk_text_buffer_create_tag(buffer, "removed", "paragraph-background-rgba", &minus, nullptr);
      GtkTextIter end;
      gtk_text_buffer_get_end_iter(buffer, &end);
      gtk_text_buffer_insert(buffer, &end, "\n\n", 2);
      std::string_view lines(diff);
      while (!lines.empty()) {
        auto line = lines.substr(0, lines.find('\n'));
        auto* tag = line.starts_with('+') ? added : line.starts_with('-') ? removed : nullptr;
        if (tag) gtk_text_buffer_insert_with_tags(buffer, &end, line.data(), line.size(), tag, nullptr);
        else gtk_text_buffer_insert(buffer, &end, line.data(), line.size());
        gtk_text_buffer_insert(buffer, &end, "\n", 1);
        lines.remove_prefix(std::min(lines.size(), line.size() + 1));
      }
    }
    gtk_widget_set_size_request(area, diff.empty() ? 490 : 620, diff.empty() ? 190 : 400);
    gtk_container_set_border_width(GTK_CONTAINER(area), 10);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), area);
    gtk_widget_show_all(area);
    return d;
  }
  bool approve_send(Thread& t, bool compacting, const std::vector<Attachment>* files = nullptr) {
    const auto url = endpoint(settings);
    const auto destination = t.project_id + "\n" + profiles.selected + "\n" + url + "\n" + settings.model +
        (settings.ignore_tls_errors ? "\ninsecure" : "\nverified");
    if (!files && t.approved_destination == destination) return true;
    std::string notice;
    if (const auto* p = profiles.project(t.project_id)) notice += "\nProject: " + p->name;
    if (files) {
      notice += "\n\nInclude these attachments for this reply, including any tool rounds?";
      for (const auto& f : *files) notice += "\n• " + f.name + " (~" + std::to_string(f.tokens) + " tokens)";
      notice += "\nOnly attach files you trust. Answers may quote their contents.";
    }
    const std::string action = compacting ? "Summarize earlier messages" : "Send this message and active conversation";
    auto* d = permission_dialog("Send conversation?", action + " to " + midnight::sanitize_display_text(chosen(profiles).name) +
        " (" + midnight::sanitize_display_text(settings.model) + ")?\n" + midnight::sanitize_display_text(url) + notice +
        "\n\nThis can include earlier replies, summaries and tool results. The server may retain them." +
        (settings.ignore_tls_errors ? "\nWarning: TLS certificate verification is disabled." : "") +
        (url.starts_with("http://") ? "\nWarning: This connection uses unencrypted HTTP." : "") +
        (files ? "" : "\nRemember applies only to this chat and destination until exit."));
    if (!files) gtk_dialog_add_button(GTK_DIALOG(d), "_Remember and send", GTK_RESPONSE_ACCEPT);
    gtk_dialog_add_button(GTK_DIALOG(d), "_Send once", GTK_RESPONSE_OK);
    const int response = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    if (files) return response == GTK_RESPONSE_OK;
    if (response == GTK_RESPONSE_ACCEPT) t.approved_destination = destination;
    else if (response == GTK_RESPONSE_OK) t.approved_destination.clear();
    return response == GTK_RESPONSE_OK || response == GTK_RESPONSE_ACCEPT;
  }
  // The worker waits only for the GTK dialog. Cancellation always declines.
  bool confirm_tool(const Job& job, GCancellable* cancel, const ToolUse& tool, bool local) {
    const bool web = tool.name == "web_search";
    const auto& s = job.settings;
    const std::string name = web ? "web search" : midnight::sanitize_display_text(tool.name);
    std::string details = "Allow " + name + "?\n";
    if (workspace_tool(tool.name)) details += tool.result + "\n";
    if (tool.name == "man_page") details += "Read an installed manual page using mandoc.\n";
    if (web) {
      details += "Query will be sent to " + (s.search_provider == "brave" ? std::string("Brave Search") : midnight::sanitize_display_text(s.search_url));
      if (local) details += "\nThis query may contain earlier local tool results.";
      details += "\n";
    }
    details += "Results will be sent to " + midnight::sanitize_display_text(endpoint(s));
    if (tool.diff.empty()) details += "\n\nArguments\n" + midnight::sanitize_display_text(tool.arguments);
    else details += "\nReview all changes below. Applying writes to disk immediately, even in a temporary chat.";
    struct Ask {
      Chat* self; GCancellable* cancel; bool web; std::string details, diff;
      std::mutex mutex; std::condition_variable wake; bool done{}, allowed{};
    } ask{this, cancel, web, std::move(details), tool.diff, {}, {}, false, false};
    g_main_context_invoke(nullptr, +[](gpointer p) -> gboolean {
      auto& a = *static_cast<Ask*>(p);
      int response = GTK_RESPONSE_CANCEL;
      if (a.self->window && !g_cancellable_is_cancelled(a.cancel)) {
        const char* title = !a.diff.empty() ? "Review file changes" : a.web ? "Allow web search?" : "Allow local tool?";
        auto* d = a.self->permission_dialog(title, a.details, a.diff);
        gtk_dialog_add_button(GTK_DIALOG(d), a.diff.empty() ? "_Allow once" : "_Apply changes", GTK_RESPONSE_OK);
        gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
        const gulong handler = g_cancellable_connect(a.cancel, G_CALLBACK(+[](GCancellable*, gpointer dialog) {
          gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
        }), d, nullptr);
        response = gtk_dialog_run(GTK_DIALOG(d));
        g_cancellable_disconnect(a.cancel, handler);
        gtk_widget_destroy(d);
      }
      std::lock_guard lock(a.mutex);
      a.allowed = response == GTK_RESPONSE_OK && !g_cancellable_is_cancelled(a.cancel);
      a.done = true;
      a.wake.notify_all();
      return G_SOURCE_REMOVE;
    }, &ask);
    std::unique_lock lock(ask.mutex);
    ask.wake.wait(lock, [&] { return ask.done; });
    return ask.allowed;
  }
  bool confirm(const char* text, const char* title = "Confirm conversation change") {
    auto* d = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "%s", text);
    gtk_window_set_title(GTK_WINDOW(d), title);
    const auto result = gtk_dialog_run(GTK_DIALOG(d)); gtk_widget_destroy(d); return result == GTK_RESPONSE_OK;
  }
  void delete_thread() {
    const auto source = selected;
    if (!current() || selected == active || !confirm(current()->temporary ?
        "Discard this temporary conversation?" : "Delete this conversation and its saved transcript?")) return;
    if (source != selected) return;
    const bool temporary = current()->temporary;
    const auto old = threads;
    std::erase_if(threads, [&](const auto& t) { return t.id == selected; });
    if (!temporary && !persist()) { threads = old; return; }
    drafts.erase(selected);
    pending_files.erase(selected);
    select(""); rebuild();
    if (!project_id.empty() && !profiles.project(project_id)) refresh_projects();
  }
  void reset_context() {
    const auto source = selected;
    auto* t = current();
    if (!t || selected == active || !confirm("Start fresh context in this conversation? Earlier messages remain visible but will no longer be sent to the model.")) return;
    if (source != selected) return;
    const auto old = *t; t->summary.clear(); t->summary_start = 0; t->summary_model.clear(); t->summary_context = 0;
    t->compacted = t->messages.size() - t->messages.size() % 2;
    t->retry_prompt.clear();
    if (!t->temporary && !persist()) *t = old;
    render();
  }
  void change_version(std::size_t position) {
    auto* t = current();
    if (!t || cancellable || !t->can_regenerate()) return;
    const auto old = *t;
    t->select_version(position);
    if (!t->temporary && !persist()) { *t = old; return; }
    rebuild();
    message("Selected version will be used in follow-up messages.");
  }
  void edit_question() {
    auto* t = current();
    if (!t || cancellable || !t->can_regenerate()) return;
    const auto id = t->id;
    auto* dialog = gtk_dialog_new_with_buttons("Edit and resend", GTK_WINDOW(window),
        GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Resend", GTK_RESPONSE_OK, nullptr);
    auto* editor = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor), GTK_WRAP_WORD_CHAR);
    accessible(editor, "Edit question");
    const auto& prompt = t->retry_prompt.empty() ? t->messages[t->messages.size() - 2].text : t->retry_prompt;
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), prompt.c_str(), -1);
    auto* area = scroll(editor);
    gtk_widget_set_size_request(area, 460, 160);
    gtk_container_set_border_width(GTK_CONTAINER(area), 10);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), area);
    gtk_widget_show_all(area);
    gtk_widget_grab_focus(editor);
    std::string replacement;
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
      auto text = contents(editor);
      if (text.size() <= max_message_bytes && has_message_text(text)) {
        replacement = std::move(text);
        break;
      }
      error_dialog("Enter a nonblank question of at most 256 KiB.");
    }
    gtk_widget_destroy(dialog);
    if (window && selected == id && !replacement.empty()) start(false, false, replacement);
  }
  // Once later turns depend on a response, review earlier versions without
  // changing the context or invalidating an existing summary.
  void view_versions(std::size_t index) {
    const auto* t = current();
    if (!t || cancellable) return;
    const auto& versions = t->versions.at(index);
    auto position = versions.selected;
    auto* dialog = gtk_dialog_new_with_buttons("Response history", GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Previous", 1, "_Next", 2, "_Close", GTK_RESPONSE_CLOSE, nullptr);
    auto* view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    auto* area = scroll(view);
    gtk_widget_set_size_request(area, 520, 320);
    gtk_container_set_border_width(GTK_CONTAINER(area), 10);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), area);
    gtk_widget_show_all(area);
    for (;;) {
      const auto* other = position == versions.selected ? nullptr :
          &versions.others.at(position < versions.selected ? position : position - 1);
      const auto& prompt = other ? other->prompt : t->messages[index - 1].text;
      const auto& answer = other ? other->answer : t->messages[index];
      std::string text = "Version " + std::to_string(position + 1) + " / " +
          std::to_string(versions.others.size() + 1) + (other ? "" : " (selected)") + "\n\nYou\n" + prompt;
      for (const auto& tool : answer.tools) text += "\n\nTool: " + tool.name + "\n" + tool.arguments + "\n" + tool.result;
      text += "\n\nAssistant\n" + answer.text;
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text.c_str(), -1);
      gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), 1, position > 0);
      gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), 2, position < versions.others.size());
      const int response = gtk_dialog_run(GTK_DIALOG(dialog));
      if (response == 1 && position) --position;
      else if (response == 2 && position < versions.others.size()) ++position;
      else break;
    }
    gtk_widget_destroy(dialog);
  }
  GtkWidget* turn_buttons(Thread& t, std::size_t index) {
    const bool last = index + 1 == t.messages.size();
    const bool pending = t.messages[index].role == "user";
    const auto history = t.versions.find(index);
    const bool editable = last && t.can_regenerate();
    if (pending && !last) return nullptr;
    auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    turn_rows.push_back(row);
    const auto action = [&](const char* label, std::function<void()> fn) {
      auto* b = gtk_button_new_with_label(label);
      gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
      gtk_box_pack_start(GTK_BOX(row), b, FALSE, FALSE, 0);
      using Action = std::function<void()>;
      g_object_set_data_full(G_OBJECT(b), "turn-action", new Action(std::move(fn)),
          +[](gpointer p) { delete static_cast<Action*>(p); });
      g_signal_connect(b, "clicked", G_CALLBACK(+[](GtkWidget* w, gpointer p) {
        auto& self = *static_cast<Chat*>(p);
        if (self.cancellable) return;
        // The action can replace the transcript, destroying its own button.
        auto fn = *static_cast<Action*>(g_object_get_data(G_OBJECT(w), "turn-action"));
        try { fn(); }
        catch (const std::exception& e) { self.error_dialog(e.what()); }
      }), this);
      return b;
    };
    if (!pending) {
      action("Copy response", [this, index] {
        const auto& raw = current()->messages[index].text;
        auto text = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(markdown)) ? format_reply(raw).text : raw;
        gtk_clipboard_set_text(gtk_widget_get_clipboard(transcript, GDK_SELECTION_CLIPBOARD), text.c_str(), -1);
        message("Copied response.");
      });
      if (!last) action("Branch", [this, index] { branch_here(index); });
    }
    if (!editable && !pending) {
      if (history != t.versions.end()) action("View versions", [this, index] { view_versions(index); });
      return row;
    }
    if (history != t.versions.end()) {
      const auto pos = history->second.selected, count = history->second.others.size() + 1;
      auto* prev = action("‹", [this, pos] { if (pos) change_version(pos - 1); });
      accessible(prev, "Previous version");
      gtk_widget_set_sensitive(prev, pos > 0);
      const auto label = std::to_string(pos + 1) + " / " + std::to_string(count);
      gtk_box_pack_start(GTK_BOX(row), gtk_label_new(label.c_str()), FALSE, FALSE, 0);
      auto* next = action("›", [this, pos] { change_version(pos + 1); });
      accessible(next, "Next version");
      gtk_widget_set_sensitive(next, pos + 1 < count);
    }
    const bool retry_edit = editable && !t.retry_prompt.empty() && t.retry_prompt != t.messages[index - 1].text;
    if (pending || (!t.retry_prompt.empty() && !retry_edit)) {
      action("Retry", [this] {
        const auto* t = current();
        start(false, false, t->retry_prompt.empty() ? t->messages.back().text : t->retry_prompt);
      });
    }
    if (editable) {
      action("Regenerate", [this, index] { start(false, false, current()->messages[index - 1].text); });
      action(retry_edit ? "Retry edit…" : "Edit and resend", [this] { edit_question(); });
    }
    return row;
  }
  void start(bool listing, bool compacting = false, std::string resend = {}, bool detecting = false) {
    if (cancellable || !settings_ok || (!listing && !history_ok)) return;
    try {
      auto next = edited_profiles(); save_server_profiles(settings_path, next);
      profiles = std::move(next); settings = chosen(profiles).settings;
    }
    catch (const std::exception& e) { message(e.what()); return; }
    if (detecting && settings.model.empty()) { message("Choose a model to check its context capacity."); return; }
    if (listing) forget_context_limits();
    auto job = std::make_unique<Job>(); job->owner = this; job->settings = settings; job->listing = listing; job->compacting = compacting;
    if (!listing) {
      if (!current() || current()->project_id != project_id) return;
      try { job->settings = profiles.for_conversation(settings, project_id); }
      catch (const std::exception& e) { message(e.what()); return; }
    }
    job->detecting = detecting;
    job->daily = budget();
    if (compacting) {
      auto* t = current(); if (!t || t->messages.size() < t->compacted + 4) return;
      if (!approve_send(*t, true)) return;
      job->thread = *t; active = t->id;
    } else if (!listing) {
      auto* t = current(); if (!t) return;
      const bool explicit_retry = !resend.empty();
      const auto text = explicit_retry ? resend : contents(input);
      const bool pending = t->messages.size() % 2 != 0;
      // Explicit Retry leaves any draft in the editor alone.
      if (text.empty() && !pending) {
        if (pending_files.contains(t->id)) message("Add a question before sending attachments.");
        return;
      }
      if (text.size() > max_message_bytes) { message("Message exceeds 256 KiB. Shorten it before sending."); return; }
      if (!has_message_text(text.empty() ? t->messages.back().text : text)) {
        message("Message cannot be blank."); return;
      }
      if (!pending && !explicit_retry && t->messages.size() >= max_thread_messages) {
        message("Conversation message limit reached. Start a new conversation."); return;
      }
      if (settings.model.empty()) { message("Choose a model or refresh the model list first."); return; }
      const auto queued = pending_files.find(t->id);
      const auto* files = queued == pending_files.end() || (explicit_retry && !pending) ? nullptr : &queued->second;
      if (!approve_send(*t, false, files) || current() != t) return;
      if (explicit_retry && !pending) {
        // Leave the selected answer and any unsent draft intact until success.
        job->thread = *t;
        job->thread.prepare_replacement(text);
        job->replacement = text;
        active = t->id;
      } else {
        const auto old = *t;
        t->retry_prompt.clear();
        // Retry keeps the last unanswered turn; editing replaces it without adding duplicate user turns.
        if (!text.empty()) {
          if (!pending || t->messages.back().text != text) {
            Message question{"user", text, {}, g_get_real_time() / G_USEC_PER_SEC};
            if (pending) t->messages.back() = std::move(question);
            else t->messages.push_back(std::move(question));
          }
          if (t->messages.size() == 1) t->update_title();
        }
        if (!t->temporary && !persist()) { *t = old; return; }
        job->thread = *t; active = t->id;
        if (files) job->thread.messages.back().files = *files;
        if (!explicit_retry) gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "", -1);
        rebuild();
      }
    }
    cancellable = g_cancellable_new(); timed_out = false; sensitivity();
    if (!listing && !compacting && job->settings.streaming) {
      job->preview_timer = g_timeout_add(40, +[](gpointer data) -> gboolean {
        auto& job = *static_cast<Job*>(data);
        auto& self = *job.owner;
        if (self.window && !g_cancellable_is_cancelled(self.cancellable)) self.flush_preview(job);
        return G_SOURCE_CONTINUE;
      }, job.get());
    }
    deadline = g_timeout_add_seconds(settings.request_timeout, +[](gpointer p) -> gboolean {
      auto& s = *static_cast<Chat*>(p); s.deadline = 0; s.timed_out = true;
      g_cancellable_cancel(s.cancellable); return G_SOURCE_REMOVE;
    }, this);
    message(detecting ? "Checking model context capacity…" : compacting ? "Compacting older context… The full transcript will be retained." : listing ? "Loading models…" : (tools_enabled(job->settings) ? "Waiting for the model… Enabled tools may run; results will appear in the transcript." : "Waiting for the model… Older context will be summarized if needed."));
    // Hold the application until completion, even if its last window closes.
    g_application_hold(G_APPLICATION(app));
    auto* task = g_task_new(nullptr, cancellable, +[](GObject*, GAsyncResult* result, gpointer data) {
      auto& self = *static_cast<Chat*>(data);
      auto* job = static_cast<Job*>(g_task_get_task_data(G_TASK(result)));
      const bool cancelled = g_cancellable_is_cancelled(self.cancellable);
      if (self.deadline) { g_source_remove(self.deadline); self.deadline = 0; }
      if (job->preview_timer) g_source_remove(job->preview_timer);
      const bool visible = self.active == self.selected;
      if (cancelled || !job->error.empty()) self.clear_preview();
      else self.preview.clear();
      const bool failed_replacement = (cancelled || !job->error.empty()) && !job->replacement.empty();
      if (failed_replacement) {
        for (auto& thread : self.threads)
          if (thread.id == self.active) thread.retry_prompt = job->replacement;
      }
      g_clear_object(&self.cancellable); self.active.clear();
      if (self.window) {
        if (job->context.requests) {
          record_model_stats(self.model_stats, job->settings.model, job->context,
              !job->compacting && !cancelled && job->error.empty());
          self.refresh_stats();
        }
        if (failed_replacement && visible) self.render(true);
        if (failed_replacement && cancelled)
          self.message(self.timed_out ? "Request timed out. Previous answer kept." : "Stopped. Previous answer kept.");
        else if (cancelled) self.message(self.timed_out ? "Request timed out after " + std::to_string(job->settings.request_timeout) + " seconds. Increase the request timeout in Settings or retry." : job->compacting ? "Compaction stopped. Earlier context and the transcript are preserved." : "Stopped. The unanswered message is available; Send / Retry tries again.");
        else if (!job->error.empty()) self.message(job->error + " The conversation has been preserved.");
        else if (job->detecting) {
          const auto& info = job->context;
          self.message(midnight::sanitize_display_text(job->settings.model) + " — " +
              (info.reported ? "Server reports " + std::to_string(info.reported) + " context tokens." :
                  "Server did not report context capacity.") +
              (info.tokens < 2048 ? " Chat requires at least 2048." :
                  " Chat will use up to " + std::to_string(info.tokens) + " tokens, including up to " +
                  std::to_string(std::min(job->settings.selected_model().reply, info.tokens / 2)) + " for the reply.") + "\n" + info.capabilities.describe());
        }
        else if (job->listing) {
          gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(self.model));
          for (const auto& name : job->models) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(self.model), name.c_str());
          gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(self.model))), self.settings.model.c_str());
          self.message(job->models.empty() ? "No models reported. You can type a model name." : "Models loaded. Choose a model from the dropdown.");
        } else {
          auto it = std::find_if(self.threads.begin(), self.threads.end(), [&](const auto& t) { return t.id == job->thread.id; });
          const bool summarized = it != self.threads.end() && job->thread.compacted > it->compacted;
          if (!job->compacting && job->replacement.empty() && self.pending_files.erase(job->thread.id))
            self.refresh_files();
          if (it != self.threads.end()) std::swap(*it, job->thread);
          if ((it != self.threads.end() && it->temporary) || self.persist()) {
            std::string summary = job->compacting ? "Context compacted."
                : summarized ? "Reply received; older context compacted." : "Reply received.";
            if (job->context.requests) {
              summary += " (";
              bool need_comma = false;
              if (job->context.input_tokens > 0) {
                summary += std::to_string(job->context.input_tokens) + " in";
                need_comma = true;
              }
              if (job->context.output_tokens > 0) {
                if (need_comma) summary += ", ";
                summary += std::to_string(job->context.output_tokens) + " out";
                need_comma = true;
              }
              if (job->context.tokens_per_second > 0.0) {
                if (need_comma) summary += ", ";
                char rate[32];
                std::snprintf(rate, sizeof(rate), "%.1f tok/s", job->context.tokens_per_second);
                summary += rate;
              }
              if (job->context.first_token_seconds > 0) {
                char delay[48];
                std::snprintf(delay, sizeof(delay), ", first token %.2f s", job->context.first_token_seconds);
                summary += delay;
              }
              if (job->context.estimated) summary += ", estimated tokens";
              if (job->context.priced) summary += ", est. " + usd(job->context.cost_usd);
              summary += ")";
            }
            self.message(summary + " Context: " + std::to_string(job->context.used) + " of " + std::to_string(job->context.tokens) + ", " +
                job->context.source + "; " + job->context.tokenizer + ".");
          } else if (!job->replacement.empty() && it != self.threads.end()) {
            std::swap(*it, job->thread);
            it->retry_prompt = job->replacement;
          }
          if (!job->replacement.empty() && it != self.threads.end() && it->title != job->thread.title)
            self.rebuild();
          else if (visible) self.render(true);
        }
        self.sensitivity();
      }
      g_application_release(G_APPLICATION(self.app));
    }, this);
    g_task_set_task_data(task, job.release(), +[](gpointer p) { delete static_cast<Job*>(p); });
    // Complete only after the worker has stopped touching its data.
    g_task_set_return_on_cancel(task, FALSE);
    g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
      auto& job = *static_cast<Job*>(data);
      try {
        const Progress progress = [&job](std::size_t done, std::size_t total) { job.owner->report_progress(done, total); };
        if (job.detecting) job.context = context_limit(job.settings, cancel, true);
        else if (job.listing) job.models = models(job.settings, cancel);
        else if (job.compacting) job.thread = compact(job.settings, std::move(job.thread), cancel, &job.context, progress, &job.daily);
        else job.thread = complete(job.settings, std::move(job.thread), cancel, &job.context,
            [&job, cancel](const ToolUse& tool, bool local) {
              return job.owner->confirm_tool(job, cancel, tool, local);
            }, progress, &job.daily, [&job](std::string_view text) { job.queue_text(text); });
      } catch (const std::exception& e) { job.error = e.what(); }
      g_task_return_boolean(task, TRUE);
    });
    g_object_unref(task);
  }
  void configure(bool adding = false) {
    if (cancellable || !settings_ok || (adding && profiles.servers.size() >= max_servers)) return;
    auto edited = edited_profiles();
    const auto initial = adding ? Settings{} : chosen(edited).settings;
    std::string initial_name;
    if (adding) {
      int index = 1;
      do { initial_name = "Server " + std::to_string(index++); }
      while (std::any_of(profiles.servers.begin(), profiles.servers.end(),
          [&](const auto& item) { return item.name == initial_name; }));
    } else initial_name = chosen(edited).name;
    auto* dialog = gtk_dialog_new_with_buttons(adding ? "Add server" : "Chat Settings", GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_OK, nullptr);
    auto* notebook = gtk_notebook_new();
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), notebook);
    auto* grid = gtk_grid_new(); gtk_grid_set_row_spacing(GTK_GRID(grid), 10); gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), grid, gtk_label_new("Connection"));
    auto entry = [&](const char* label, const std::string& value, int row) {
      auto* w = gtk_entry_new(); gtk_entry_set_text(GTK_ENTRY(w), value.c_str()); gtk_entry_set_width_chars(GTK_ENTRY(w), 36);
      auto* l = gtk_label_new_with_mnemonic(label); gtk_label_set_mnemonic_widget(GTK_LABEL(l), w); gtk_widget_set_halign(l, GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1); gtk_grid_attach(GTK_GRID(grid), w, 1, row, 1, 1); return w;
    };
    auto* name = entry("Server _name", initial_name, 0);
    gtk_entry_set_max_length(GTK_ENTRY(name), 64);
    accessible(name, "Server name");
    auto* provider_combo = gtk_combo_box_text_new();
    for (const auto& preset : provider_presets())
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(provider_combo), preset.id, preset.label);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(provider_combo), initial.provider.c_str());
    accessible(provider_combo, "Provider");
    auto* provider_label = gtk_label_new_with_mnemonic("Pr_ovider");
    gtk_label_set_mnemonic_widget(GTK_LABEL(provider_label), provider_combo);
    gtk_widget_set_halign(provider_label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), provider_label, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), provider_combo, 1, 1, 1, 1);
    auto* url = entry("Base _URL", initial.url, 2);
    auto* port = entry("_Port (0 = URL default)", std::to_string(initial.port), 3);
    auto* auth = gtk_check_button_new_with_mnemonic("Use _bearer token authentication");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auth), initial.authenticate);
    gtk_grid_attach(GTK_GRID(grid), auth, 0, 4, 2, 1);
    struct PresetWidgets { GtkWidget *url, *port, *auth; };
    PresetWidgets preset_widgets{url, port, auth};
    g_signal_connect(provider_combo, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer raw) {
      const char* id = gtk_combo_box_get_active_id(combo);
      if (!id) return;
      const auto* preset = find_provider_preset(id);
      if (!preset) return;
      auto* w = static_cast<PresetWidgets*>(raw);
      if (std::string_view(preset->id) == "custom") {
        gtk_entry_set_text(GTK_ENTRY(w->url), "");
        gtk_entry_set_text(GTK_ENTRY(w->port), "");
        return;
      }
      gtk_entry_set_text(GTK_ENTRY(w->url), preset->url);
      gtk_entry_set_text(GTK_ENTRY(w->port), std::to_string(preset->port).c_str());
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->auth), preset->authenticate);
    }), &preset_widgets);
    auto* token = entry("_Token", "", 5);
    setup_secret(token, !initial.token.empty());
    g_object_bind_property(auth, "active", token, "sensitive", G_BINDING_SYNC_CREATE);
    gtk_widget_set_tooltip_text(auth, "Turning off authentication and saving removes the saved bearer token.");
    auto* tls_ca = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(tls_ca), initial.tls_ca_file.c_str());
    gtk_entry_set_width_chars(GTK_ENTRY(tls_ca), 28);
    gtk_entry_set_placeholder_text(GTK_ENTRY(tls_ca), "/path/to/ca.pem (optional)");
    accessible(tls_ca, "TLS CA certificate file");
    auto* tls_ca_label = gtk_label_new_with_mnemonic("TLS CA c_ertificate (PEM)");
    gtk_label_set_mnemonic_widget(GTK_LABEL(tls_ca_label), tls_ca);
    gtk_widget_set_halign(tls_ca_label, GTK_ALIGN_START);
    auto* tls_ca_browse = gtk_button_new_with_label("Browse...");
    accessible(tls_ca_browse, "Browse for TLS CA certificate file");
    auto* tls_ca_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(tls_ca_box), tls_ca, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(tls_ca_box), tls_ca_browse, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), tls_ca_label, 0, 6, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), tls_ca_box, 1, 6, 1, 1);
    struct BrowseTlsData { GtkWidget* parent; GtkWidget* entry; };
    BrowseTlsData browse_tls_data{dialog, tls_ca};
    g_signal_connect(tls_ca_browse, "clicked", G_CALLBACK(+[](GtkButton*, gpointer raw) {
      auto* data = static_cast<BrowseTlsData*>(raw);
      auto* chooser = gtk_file_chooser_dialog_new("Select TLS CA Certificate (PEM)", GTK_WINDOW(data->parent),
          GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, nullptr);
      auto* filter = gtk_file_filter_new();
      gtk_file_filter_set_name(filter, "PEM certificates (*.pem, *.crt, *.cer)");
      gtk_file_filter_add_pattern(filter, "*.pem");
      gtk_file_filter_add_pattern(filter, "*.crt");
      gtk_file_filter_add_pattern(filter, "*.cer");
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), filter);
      auto* all_filter = gtk_file_filter_new();
      gtk_file_filter_set_name(all_filter, "All files");
      gtk_file_filter_add_pattern(all_filter, "*");
      gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), all_filter);
      const std::string current = gtk_entry_get_text(GTK_ENTRY(data->entry));
      if (!current.empty()) gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(chooser), current.c_str());
      if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
        if (auto* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser))) {
          gtk_entry_set_text(GTK_ENTRY(data->entry), path);
          g_free(path);
        }
      }
      gtk_widget_destroy(chooser);
    }), &browse_tls_data);
    auto* ignore_tls = gtk_check_button_new_with_mnemonic("_Ignore TLS certificate errors (insecure)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ignore_tls), initial.ignore_tls_errors);
    gtk_grid_attach(GTK_GRID(grid), ignore_tls, 0, 7, 2, 1);
    auto* context = entry("_Context tokens", std::to_string(initial.context), 8);
    auto* reply = entry("Maximum _reply tokens", std::to_string(initial.reply), 9);
    auto* timeout = entry("Request _deadline (seconds)", std::to_string(initial.request_timeout), 10);
    accessible(timeout, "Request timeout (seconds)");
    auto* streaming = gtk_check_button_new_with_mnemonic("Stream replies as they arri_ve");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(streaming), initial.streaming);
    gtk_grid_attach(GTK_GRID(grid), streaming, 0, 11, 2, 1);
    auto* note = gtk_label_new("Context is a fallback and cap; reported smaller limits apply automatically.\nOlder turns compact before the budget is full. Estimates are conservative.\nTokens are saved in a private file; HTTP sends them without encryption.");
    gtk_label_set_line_wrap(GTK_LABEL(note), TRUE); gtk_label_set_max_width_chars(GTK_LABEL(note), 58);
    gtk_grid_attach(GTK_GRID(grid), note, 0, 12, 2, 1);
    auto* tools = gtk_grid_new(); gtk_grid_set_row_spacing(GTK_GRID(tools), 10); gtk_grid_set_column_spacing(GTK_GRID(tools), 12);
    gtk_container_set_border_width(GTK_CONTAINER(tools), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), tools, gtk_label_new("Tools"));
    const auto toggle = [&](const char* label, bool enabled, int row) {
      auto* w = gtk_check_button_new_with_mnemonic(label);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w), enabled);
      gtk_grid_attach(GTK_GRID(tools), w, 0, row, 2, 1); return w;
    };
    auto* files = toggle("_File search (indexed filenames only)", initial.file_search, 0);
    auto* system = toggle("System _information (OS, CPU, memory, disk, processes, uptime)", initial.system_information, 1);
#if defined(__linux__)
    auto* packages = toggle("_Package searches (apt/dpkg, read-only)", initial.package_queries, 2);
#elif defined(__FreeBSD__) && !defined(__MidnightBSD__)
    auto* packages = toggle("_Package searches (pkg, read-only)", initial.package_queries, 2);
#else
    auto* packages = toggle("_Mport package searches (read-only)", initial.package_queries, 2);
#endif
    auto* web = toggle("_Web search", initial.web_search, 3);
    auto* provider = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(provider), "brave", "Brave Search");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(provider), "searxng", "SearXNG");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(provider), initial.search_provider.c_str());
    accessible(provider, "Web search provider");
    gtk_grid_attach(GTK_GRID(tools), gtk_label_new("Search provider"), 0, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(tools), provider, 1, 4, 1, 1);
    auto* search_url = gtk_entry_new(); accessible(search_url, "SearXNG search URL");
    gtk_entry_set_text(GTK_ENTRY(search_url), initial.search_url.c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(search_url), "http://localhost:8080/search");
    gtk_grid_attach(GTK_GRID(tools), gtk_label_new("SearXNG search URL"), 0, 5, 1, 1);
    gtk_grid_attach(GTK_GRID(tools), search_url, 1, 5, 1, 1);
    auto* search_token = gtk_entry_new(); accessible(search_token, "Brave API key");
    setup_secret(search_token, !initial.search_token.empty());
    gtk_grid_attach(GTK_GRID(tools), gtk_label_new("Brave API key"), 0, 6, 1, 1);
    auto* key_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(key_box), search_token, TRUE, TRUE, 0);
    auto* forget_key = gtk_check_button_new_with_label("Remove saved key");
    gtk_widget_set_tooltip_text(forget_key, "Removing the key also turns off web search if Brave is selected.");
    gtk_box_pack_start(GTK_BOX(key_box), forget_key, FALSE, FALSE, 0);
    gtk_widget_set_no_show_all(forget_key, initial.search_token.empty());
    g_object_bind_property(forget_key, "active", search_token, "sensitive",
        static_cast<GBindingFlags>(G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN));
    gtk_grid_attach(GTK_GRID(tools), key_box, 1, 6, 1, 1);
    const auto limit = [&](const char* label, int value, int row) {
      auto* spin = gtk_spin_button_new_with_range(1, row == 7 ? 32 : 64, 1);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), value); accessible(spin, label);
      gtk_grid_attach(GTK_GRID(tools), gtk_label_new(label), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(tools), spin, 1, row, 1, 1); return spin;
    };
    auto* rounds = limit("Maximum tool rounds per reply", initial.tool_rounds, 7);
    auto* calls = limit("Maximum tool calls per reply", initial.tool_calls, 8);
    auto* manual = toggle("Local manual pages (read-only)", initial.man_page, 9);
    auto* disclosure = gtk_label_new("Tools are optional and run as your user. Local results are sent to the configured chat server. Web queries go to the selected search provider. Chat asks before each tool call. API keys are saved in private local settings. Package searches do not install, remove, or update packages. Temporary chats keep the transcript in memory only.");
    gtk_label_set_line_wrap(GTK_LABEL(disclosure), TRUE); gtk_label_set_max_width_chars(GTK_LABEL(disclosure), 58);
    gtk_grid_attach(GTK_GRID(tools), disclosure, 0, 10, 2, 1);
    auto* usage = gtk_grid_new();
    gtk_container_set_border_width(GTK_CONTAINER(usage), 16);
    gtk_grid_set_row_spacing(GTK_GRID(usage), 12);
    gtk_grid_set_column_spacing(GTK_GRID(usage), 12);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), usage, gtk_label_new("Usage"));
    auto spin = [](GtkWidget* page, int row, const char* label, double value, bool price) {
      auto* field = gtk_spin_button_new_with_range(0, price ? 2000 : 2000000000, price ? 0.01 : 1000);
      gtk_spin_button_set_digits(GTK_SPIN_BUTTON(field), price ? 6 : 0);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(field), value);
      auto* caption = gtk_label_new_with_mnemonic(label);
      gtk_label_set_mnemonic_widget(GTK_LABEL(caption), field);
      gtk_widget_set_halign(caption, GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(page), caption, 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(page), field, 1, row, 1, 1);
      return field;
    };
    auto* daily = spin(usage, 0, "Daily tokens across a_ll servers", profiles.daily_limit, false);
    auto* in_price = spin(usage, 1, "Input USD per million to_kens", initial.input_price / 1e6, true);
    auto* out_price = spin(usage, 2, "Output USD per million toke_ns", initial.output_price / 1e6, true);
    auto* hint = gtk_label_new("Zero daily tokens means unlimited. Usage resets at local midnight and includes summaries and temporary chats. Prices are the server defaults. The Model tab overrides them for one model. Leave both prices at zero to disable cost estimates. Actual provider bills may differ.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 54);
    gtk_grid_attach(GTK_GRID(usage), hint, 0, 3, 2, 1);

    const auto options = initial.selected_model();
    auto* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(page), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), page, gtk_label_new("Model"));
    auto* model_name = gtk_label_new(initial.model.empty() ? "Select a model in the main window first." :
        midnight::sanitize_display_text(initial.model).c_str());
    gtk_label_set_ellipsize(GTK_LABEL(model_name), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign(GTK_LABEL(model_name), 0);
    gtk_box_pack_start(GTK_BOX(page), model_name, FALSE, FALSE, 0);
    auto* custom = gtk_check_button_new_with_mnemonic("_Override server defaults for this model");
    gtk_widget_set_sensitive(custom, !initial.model.empty());
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(custom), initial.overrides.contains(initial.model));
    gtk_box_pack_start(GTK_BOX(page), custom, FALSE, FALSE, 0);
    auto* fields = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(fields), 10);
    gtk_grid_set_column_spacing(GTK_GRID(fields), 12);
    gtk_box_pack_start(GTK_BOX(page), fields, FALSE, FALSE, 0);
    g_object_bind_property(custom, "active", fields, "sensitive", G_BINDING_SYNC_CREATE);
    auto* cap = spin(fields, 0, "Model conte_xt tokens", options.context, false);
    auto* reserve = spin(fields, 1, "Model reply tokens", options.reply, false);
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(cap), 2048, 131072);
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(reserve), 128, 16384);
    gtk_spin_button_set_increments(GTK_SPIN_BUTTON(cap), 1024, 4096);
    gtk_spin_button_set_increments(GTK_SPIN_BUTTON(reserve), 128, 1024);
    auto* model_in = spin(fields, 2, "Input USD per million tokens", options.input_price / 1e6, true);
    auto* model_out = spin(fields, 3, "Output USD per million tokens", options.output_price / 1e6, true);
    auto sampling = [&](int row, const char* name, int value, double upper) {
      auto* toggle = gtk_check_button_new_with_label(name);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle), value >= 0);
      auto* field = gtk_spin_button_new_with_range(0, upper, 0.05);
      gtk_spin_button_set_digits(GTK_SPIN_BUTTON(field), 3);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(field), value < 0 ? 1.0 : value / 1000.0);
      g_object_bind_property(toggle, "active", field, "sensitive", G_BINDING_SYNC_CREATE);
      gtk_grid_attach(GTK_GRID(fields), toggle, 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(fields), field, 1, row, 1, 1);
      return [toggle, field] {
        gtk_spin_button_update(GTK_SPIN_BUTTON(field));
        return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(toggle)) ?
            int(std::lround(1000 * gtk_spin_button_get_value(GTK_SPIN_BUTTON(field)))) : -1;
      };
    };
    auto temperature = sampling(4, "Temperature", options.temperature, 2);
    auto top_p = sampling(5, "Top-p", options.top_p, 1);
    auto* note_model = gtk_label_new("Leave sampling unchecked for provider defaults. Lower temperature reduces variation. Top-p limits the candidate pool. Capacity checks supported features and context limits.");
    gtk_label_set_line_wrap(GTK_LABEL(note_model), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(note_model), 54);
    gtk_box_pack_start(GTK_BOX(page), note_model, FALSE, FALSE, 0);
    auto* instructions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(instructions), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), instructions, gtk_label_new("Instructions"));
    auto editor = [&](const char* title, const std::string& value) {
      auto* label = gtk_label_new(title);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_box_pack_start(GTK_BOX(instructions), label, FALSE, FALSE, 0);
      auto* view = gtk_text_view_new();
      accessible(view, title);
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), value.c_str(), -1);
      auto* area = scroll(view);
      gtk_widget_set_size_request(area, 350, 105);
      gtk_box_pack_start(GTK_BOX(instructions), area, TRUE, TRUE, 0);
      return view;
    };
    auto* server_instructions = editor("Server system instructions", initial.instructions);
    auto* model_instructions = editor("Model system instructions", options.instructions);
    g_object_bind_property(custom, "active", model_instructions, "sensitive", G_BINDING_SYNC_CREATE);
    auto* instruction_hint = gtk_label_new("Enable the override on the Model tab to replace server instructions for this model. Blank model instructions use the server default. Instructions are sent with chat requests, including temporary chats. Do not include secrets.");
    gtk_label_set_line_wrap(GTK_LABEL(instruction_hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(instruction_hint), 54);
    gtk_box_pack_start(GTK_BOX(instructions), instruction_hint, FALSE, FALSE, 0);
    auto* workspace = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(workspace), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), workspace, gtk_label_new("Workspace"));
    auto pack = [&](GtkWidget* w) { gtk_box_pack_start(GTK_BOX(workspace), w, FALSE, FALSE, 0); };
    pack(gtk_label_new("Trusted working directory for this server"));
    auto* folder = gtk_entry_new();
    accessible(folder, "Working directory");
    gtk_entry_set_placeholder_text(GTK_ENTRY(folder), "Absolute path to a trusted project folder");
    gtk_entry_set_text(GTK_ENTRY(folder), initial.workspace.c_str());
    pack(folder);
    auto* reads = gtk_check_button_new_with_label("Allow directory listings, file reads and text searches");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reads), initial.workspace_files);
    pack(reads);
    auto* edits = gtk_check_button_new_with_label("Allow new files and patches after diff review");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(edits), initial.workspace_edits);
    pack(edits);
    auto* commands = gtk_combo_box_text_new();
    accessible(commands, "Command access");
    for (auto* item : {"Commands disabled", "Read-only diagnostics", "Ask before each shell or Git command"})
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(commands), item);
    gtk_combo_box_set_active(GTK_COMBO_BOX(commands), initial.command_mode);
    pack(commands);
    auto* warning = gtk_label_new("These defaults apply only to No project. Project permissions are set in the sidebar. Every call requires approval. Results go to the model and may be saved in history. Diagnostics allow only pwd, id, uptime, uname -a and df -h. Full shell and Git access can run arbitrary code as you, read credentials, change files outside this folder and use the network. Review every command. Stop cannot undo changes.");
    gtk_label_set_line_wrap(GTK_LABEL(warning), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(warning), 54);
    pack(warning);
    gtk_widget_show_all(dialog);
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
      try {
        auto integer = [](GtkWidget* w) {
          std::string text = gtk_entry_get_text(GTK_ENTRY(w)); std::size_t n{};
          int result = std::stoi(text, &n);
          if (n != text.size()) throw std::runtime_error("Use whole numbers for port, token limits and timeout.");
          return result;
        };
        Settings next = initial;
        if (const char* pid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(provider_combo))) next.provider = pid;
        next.url = gtk_entry_get_text(GTK_ENTRY(url)); next.port = integer(port);
        next.authenticate = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(auth));
        next.token = next.authenticate ? edited_secret(token, initial.token, "Bearer token") : "";
        next.tls_ca_file = gtk_entry_get_text(GTK_ENTRY(tls_ca));
        next.streaming = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(streaming));
        next.ignore_tls_errors = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ignore_tls));
        if (!next.tls_ca_file.empty()) {
          GError* tls_error = nullptr;
          if (auto* db = g_tls_file_database_new(next.tls_ca_file.c_str(), &tls_error)) g_object_unref(db);
          else {
            std::string msg = tls_error ? tls_error->message : "Invalid TLS CA certificate file.";
            g_clear_error(&tls_error);
            throw std::runtime_error("TLS CA certificate failed: " + msg);
          }
        }
        next.context = integer(context); next.reply = integer(reply);
        next.request_timeout = integer(timeout);
        next.tool_rounds = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(rounds));
        next.tool_calls = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(calls));
        next.file_search = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(files));
        next.system_information = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(system));
        next.workspace = gtk_entry_get_text(GTK_ENTRY(folder));
        next.workspace_files = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(reads));
        next.workspace_edits = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(edits));
        next.command_mode = gtk_combo_box_get_active(GTK_COMBO_BOX(commands));
        next.man_page = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(manual));
        next.package_queries = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(packages));
        next.web_search = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(web));
        next.search_provider = gtk_combo_box_get_active_id(GTK_COMBO_BOX(provider));
        next.search_url = gtk_entry_get_text(GTK_ENTRY(search_url));
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(forget_key))) {
          next.search_token.clear();
          if (next.search_provider == "brave") next.web_search = false;
        } else {
          next.search_token = edited_secret(search_token, initial.search_token, "Brave API key");
        }
        if (next.ignore_tls_errors && !initial.ignore_tls_errors &&
            !confirm("Without certificate verification, an impersonator could receive messages and credentials. Continue anyway?", "Disable TLS verification?"))
          continue;
        if (cleartext_credentials(next) &&
            !confirm("This server uses http:// to a remote host, so the bearer token will be sent unencrypted on every request. Use an https:// base URL for remote servers.\n\nSave anyway?", "Unencrypted credentials"))
          continue;
        auto updated = edited;
        for (auto* field : {daily, in_price, out_price}) gtk_spin_button_update(GTK_SPIN_BUTTON(field));
        updated.daily_limit = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(daily));
        next.input_price = static_cast<int>(std::lround(gtk_spin_button_get_value(GTK_SPIN_BUTTON(in_price)) * 1e6));
        next.output_price = static_cast<int>(std::lround(gtk_spin_button_get_value(GTK_SPIN_BUTTON(out_price)) * 1e6));
        next.instructions = contents(server_instructions);
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(custom))) {
          for (auto* field : {cap, reserve, model_in, model_out}) gtk_spin_button_update(GTK_SPIN_BUTTON(field));
          next.overrides[next.model] = {
              gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(cap)),
              gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(reserve)),
              static_cast<int>(std::lround(gtk_spin_button_get_value(GTK_SPIN_BUTTON(model_in)) * 1e6)),
              static_cast<int>(std::lround(gtk_spin_button_get_value(GTK_SPIN_BUTTON(model_out)) * 1e6)),
              temperature(), top_p(), contents(model_instructions)};
        } else next.overrides.erase(next.model);
        if (adding) {
          auto item = new_server_profile(gtk_entry_get_text(GTK_ENTRY(name)));
          item.settings = std::move(next); updated.selected = item.id;
          updated.servers.push_back(std::move(item));
        } else {
          auto& item = chosen(updated);
          item.name = gtk_entry_get_text(GTK_ENTRY(name)); item.settings = std::move(next);
        }
        commit_profiles(std::move(updated));
        // A profile edit can change the account even on the same endpoint.
        for (auto& thread : threads) thread.approved_destination.clear();
        refresh_stats();
        message("Server settings saved. Refresh models to connect to this server."); break;
      } catch (const std::exception& e) { error_dialog(e.what()); }
    }
    gtk_widget_destroy(dialog);
  }
  static std::string usd(double value) {
    char text[48];
    std::snprintf(text, sizeof(text), "$%.6f", value);
    return text;
  }
  void refresh_stats() {
    if (!stats_window || !stats_store || !stats_summary) return;
    gtk_list_store_clear(stats_store);
    std::size_t total_replies = 0, total_samples = 0;
    std::uint64_t total_in = 0, total_out = 0;
    double total_tps_sum = 0.0, total_cost = 0.0;
    bool estimated = false, priced = false, unpriced = false;
    std::uint64_t summary_tokens = 0;
    std::size_t summary_count = 0;
    for (const auto& [name, entry] : model_stats) {
      total_replies += entry.replies;
      summary_tokens += entry.summary_tokens;
      summary_count += entry.summaries;
      total_cost += entry.cost_usd;
      estimated |= entry.estimated;
      priced |= entry.priced;
      unpriced |= entry.unpriced;
      total_in += entry.input_tokens;
      total_out += entry.output_tokens;
      total_tps_sum += entry.tokens_per_second_sum;
      total_samples += entry.tokens_per_second_samples;
      char rate[32] = "-";
      if (entry.tokens_per_second_samples)
        std::snprintf(rate, sizeof(rate), "%.1f", entry.average_tokens_per_second());
      char delay[32] = "-";
      if (entry.first_token_samples)
        std::snprintf(delay, sizeof(delay), "%.2f", entry.first_token_seconds_sum / entry.first_token_samples);
      GtkTreeIter iter;
      gtk_list_store_append(stats_store, &iter);
      gtk_list_store_set(stats_store, &iter,
          0, name.c_str(),
          1, std::to_string(entry.replies).c_str(),
          2, std::to_string(entry.input_tokens).c_str(),
          3, std::to_string(entry.output_tokens).c_str(),
          4, std::to_string(entry.total_tokens()).c_str(),
          5, rate,
          6, std::to_string(entry.summaries).c_str(),
          7, entry.priced ? usd(entry.cost_usd).c_str() : "—",
          8, delay,
          -1);
    }
    std::string summary = "Session total: " + std::to_string(total_replies) +
        (total_replies == 1 ? " reply, " : " replies, ") +
        std::to_string(total_in) + " in, " + std::to_string(total_out) + " out (" +
        std::to_string(total_in + total_out) + " total)";
    if (total_samples) {
      char rate[32];
      std::snprintf(rate, sizeof(rate), ", avg %.1f tok/s", total_tps_sum / static_cast<double>(total_samples));
      summary += rate;
    }
    summary += "\nSummaries: " + std::to_string(summary_count) + " requests, " + std::to_string(summary_tokens) + " tokens included";
    if (estimated) summary += " • Includes estimated tokens";
    if (priced) summary += "\nEstimated cost: " + usd(total_cost) + (unpriced ? " (priced requests only)" : "");
    try {
      summary += "\nToday across servers: " + std::to_string(budget().used()) +
          (profiles.daily_limit ? " / " + std::to_string(profiles.daily_limit) : " (unlimited)") + " tokens";
    } catch (const std::exception& e) { summary += "\nDaily usage unavailable: " + std::string(e.what()); }
    gtk_label_set_text(GTK_LABEL(stats_summary), summary.c_str());
  }
  void show_stats() {
    if (stats_window) {
      refresh_stats();
      gtk_window_present(GTK_WINDOW(stats_window));
      return;
    }
    stats_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(stats_window), "Session Statistics");
    gtk_window_set_icon_name(GTK_WINDOW(stats_window), "midnightbsd-chat");
    gtk_window_set_default_size(GTK_WINDOW(stats_window), 840, 350);
    if (window) gtk_window_set_transient_for(GTK_WINDOW(stats_window), GTK_WINDOW(window));
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_container_add(GTK_CONTAINER(stats_window), box);
    stats_store = gtk_list_store_new(9, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    auto* tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(stats_store));
    g_object_unref(stats_store);
    accessible(tree, "Per-model session statistics");
    const char* headers[] = {"Model", "Replies", "Input tokens", "Output tokens", "Total tokens", "Avg tok/s", "Summaries", "Est. USD", "Avg first token (s)"};
    for (int i = 0; i < 9; ++i) {
      auto* renderer = gtk_cell_renderer_text_new();
      if (i > 0) g_object_set(renderer, "xalign", 1.0f, nullptr);
      auto* col = gtk_tree_view_column_new_with_attributes(headers[i], renderer, "text", i, nullptr);
      if (i == 0) { gtk_tree_view_column_set_expand(col, TRUE); gtk_tree_view_column_set_resizable(col, TRUE); }
      gtk_tree_view_append_column(GTK_TREE_VIEW(tree), col);
    }
    auto* scroller = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroller), tree);
    gtk_box_pack_start(GTK_BOX(box), scroller, TRUE, TRUE, 0);
    stats_summary = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(stats_summary), 0);
    gtk_label_set_line_wrap(GTK_LABEL(stats_summary), TRUE);
    gtk_box_pack_start(GTK_BOX(box), stats_summary, FALSE, FALSE, 0);
    auto* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 0);
    button(buttons, "_Reset stats", +[](Chat& s) { s.model_stats.clear(); s.refresh_stats(); });
    auto* close_btn = gtk_button_new_with_mnemonic("_Close");
    gtk_box_pack_end(GTK_BOX(buttons), close_btn, FALSE, FALSE, 0);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer p) {
      auto& s = *static_cast<Chat*>(p);
      if (s.stats_window) gtk_widget_destroy(s.stats_window);
    }), this);
    g_signal_connect(stats_window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer p) {
      auto& s = *static_cast<Chat*>(p);
      s.stats_window = nullptr;
      s.stats_store = nullptr;
      s.stats_summary = nullptr;
    }), this);
    refresh_stats();
    gtk_widget_show_all(stats_window);
  }
  static GtkWidget* scroll(GtkWidget* child) {
    auto* s = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(s), child); return s;
  }
  GtkWidget* button(GtkWidget* box, const char* label, void (*fn)(Chat&)) {
    auto* w = gtk_button_new_with_mnemonic(label); gtk_box_pack_start(GTK_BOX(box), w, FALSE, FALSE, 0);
    g_object_set_data(G_OBJECT(w), "action", reinterpret_cast<gpointer>(fn));
    g_signal_connect(w, "clicked", G_CALLBACK(+[](GtkWidget* w, gpointer p) {
      auto& self = *static_cast<Chat*>(p);
      auto fn = reinterpret_cast<void (*)(Chat&)>(g_object_get_data(G_OBJECT(w), "action"));
      try { fn(self); }
      catch (const std::exception& error) { self.error_dialog(error.what()); }
    }), this); return w;
  }
  void prompt_dialog() {
    if (!current() || cancellable || !settings_ok) return;
    const auto id = selected;
    auto* dialog = gtk_dialog_new_with_buttons("Prompt templates", GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Delete", 1, "_Save", 2, "_Cancel", GTK_RESPONSE_CANCEL, "_Insert", GTK_RESPONSE_OK, nullptr);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), 12);
    auto* box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_box_set_spacing(GTK_BOX(box), 8);
    auto* picker = gtk_combo_box_text_new_with_entry();
    accessible(picker, "Prompt templates");
    auto* name = gtk_bin_get_child(GTK_BIN(picker));
    accessible(name, "Prompt name");
    gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Select a template or enter a name");
    gtk_entry_set_max_length(GTK_ENTRY(name), 128);
    gtk_box_pack_start(GTK_BOX(box), picker, FALSE, FALSE, 0);
    auto* editor = gtk_text_view_new();
    accessible(editor, "Prompt text");
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor), GTK_WRAP_WORD_CHAR);
    auto* area = scroll(editor);
    gtk_widget_set_size_request(area, 450, 190);
    gtk_box_pack_start(GTK_BOX(box), area, TRUE, TRUE, 0);
    auto* hint = gtk_label_new("Use {{input}} for your draft, or insert at the cursor. Saved prompts are shared across profiles and stored locally, even in temporary chats.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 52);
    gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);
    std::map<std::string, std::string> choices{
        {"Summarize", "Summarize the main points and list any open questions.\n\n{{input}}"},
        {"Explain code", "Explain this code and give a small example of its use.\n\n{{input}}"},
        {"Review writing", "Edit this for clarity and concision while preserving the meaning.\n\n{{input}}"}};
    for (const auto& [key, text] : profiles.prompts) choices[key] = text;
    for (const auto& pair : choices) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(picker), pair.first.c_str());
    struct State { decltype(choices)* entries; GtkTextBuffer* buffer; };
    State state{&choices, gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor))};
    g_signal_connect(picker, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto& state = *static_cast<State*>(data);
      if (gtk_combo_box_get_active(combo) < 0) return;
      const auto* key = gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(combo))));
      if (auto it = state.entries->find(key); it != state.entries->end())
        gtk_text_buffer_set_text(state.buffer, it->second.c_str(), -1);
    }), &state);
    gtk_widget_show_all(box);
    for (;;) {
      const auto response = gtk_dialog_run(GTK_DIALOG(dialog));
      if (id != selected || (response != 1 && response != 2 && response != GTK_RESPONSE_OK)) break;
      std::string title = gtk_entry_get_text(GTK_ENTRY(name));
      auto prompt = contents(editor);
      if (response == GTK_RESPONSE_OK) {
        if (!has_message_text(prompt)) { error_dialog("Enter prompt text."); continue; }
        auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
        auto pos = prompt.find("{{input}}");
        const auto draft = contents(input);
        if (pos != std::string::npos) {
          prompt.replace(pos, 9, draft);
          if (prompt.size() > max_message_bytes) { error_dialog("The expanded prompt is too long."); continue; }
          gtk_text_buffer_set_text(buffer, prompt.c_str(), -1);
        } else {
          if (draft.size() + prompt.size() > max_message_bytes) { error_dialog("The expanded prompt is too long."); continue; }
          gtk_text_buffer_insert_at_cursor(buffer, prompt.c_str(), -1);
        }
        break;
      }
      auto updated = profiles;
      if (response == 1) {
        if (!updated.prompts.erase(title)) { error_dialog("Choose a saved prompt to delete."); continue; }
        if (!confirm("Delete this saved prompt?")) continue;
      } else {
        if (midnight::sanitize_display_text(title) != title) { error_dialog("Choose a single-line prompt name."); continue; }
        if (updated.prompts.contains(title) && !confirm("Replace this saved prompt?")) continue;
        updated.prompts[title] = prompt;
      }
      try {
        save_server_profiles(settings_path, updated);
        profiles.prompts = std::move(updated.prompts);
        message(response == 1 ? "Prompt deleted." : "Prompt saved.");
        break;
      } catch (const std::exception& e) { error_dialog(e.what()); }
    }
    gtk_widget_destroy(dialog);
    if (window) gtk_widget_grab_focus(input);
  }
  void refresh_files() {
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(file_list));
    const auto it = pending_files.find(selected);
    gtk_widget_set_visible(file_bar, it != pending_files.end());
    if (it == pending_files.end()) return;
    std::size_t total = 0, index = 0;
    for (const auto& f : it->second) total += f.tokens;
    for (const auto& f : it->second) {
      const auto label = std::to_string(++index) + "/" + std::to_string(it->second.size()) + "  " +
          f.name + "  ·  ~" + std::to_string(f.tokens) + " tokens" +
          (it->second.size() > 1 ? "  ·  ~" + std::to_string(total) + " total" : "");
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(file_list), label.c_str());
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(file_list), it->second.size() - 1);
  }
  void file_action(bool remove) {
    auto it = pending_files.find(selected);
    auto index = gtk_combo_box_get_active(GTK_COMBO_BOX(file_list));
    if (cancellable || it == pending_files.end() || index < 0 || std::size_t(index) >= it->second.size()) return;
    if (remove) {
      it->second.erase(it->second.begin() + index);
      if (it->second.empty()) pending_files.erase(it);
      refresh_files();
      return;
    }
    const auto& f = it->second[index];
    auto* d = gtk_dialog_new_with_buttons(f.name.c_str(), GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Close", GTK_RESPONSE_CLOSE, nullptr);
    gtk_container_set_border_width(GTK_CONTAINER(d), 10);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), attachment_preview(f));
    gtk_widget_show_all(d);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
  }
  void queue_files(std::vector<std::string> paths) {
    if (!current() || cancellable || paths.empty()) return;
    const auto* project = profiles.project(project_id);
    if (current()->project_id != project_id || (!project_id.empty() && (!project || !project->reads))) {
      message("Enable file reads for this project before attaching files."); return;
    }
    auto existing = pending_files.find(selected);
    if (paths.size() + (existing == pending_files.end() ? 0 : existing->second.size()) > max_attachments) {
      message("Attach at most four files per message."); return;
    }
    struct Load {
      std::vector<std::string> paths;
      std::optional<Project> project;
      std::vector<Attachment> files;
      std::string error;
    };
    active = selected;
    cancellable = g_cancellable_new();
    sensitivity();
    message("Preparing attachments locally…");
    deadline = g_timeout_add_seconds(20, +[](gpointer p) -> gboolean {
      auto& s = *static_cast<Chat*>(p);
      s.deadline = 0;
      g_cancellable_cancel(s.cancellable);
      return G_SOURCE_REMOVE;
    }, this);
    g_application_hold(G_APPLICATION(app));
    auto* task = g_task_new(nullptr, cancellable, +[](GObject*, GAsyncResult* result, gpointer p) {
      auto& s = *static_cast<Chat*>(p);
      auto& load = *static_cast<Load*>(g_task_get_task_data(G_TASK(result)));
      if (s.deadline) { g_source_remove(s.deadline); s.deadline = 0; }
      if (g_cancellable_is_cancelled(s.cancellable)) load.error = "Attachment cancelled or timed out.";
      g_clear_object(&s.cancellable);
      std::size_t total = 0;
      for (const auto& pair : s.pending_files)
        for (const auto& f : pair.second) total += f.data.size();
      for (const auto& f : load.files) total += f.data.size();
      if (total > 16 * 1024 * 1024) load.error = "Remove attachments to stay within 16 MiB across drafts.";
      if (s.window && load.error.empty()) {
        auto& files = s.pending_files[s.active];
        for (auto& file : load.files) files.push_back(std::move(file));
        s.refresh_files();
        s.message("Attachments stay local until approved. Add a question and send. Reattach for later messages.");
      } else if (s.window) s.message(load.error);
      s.active.clear();
      s.sensitivity();
      g_application_release(G_APPLICATION(s.app));
    }, this);
    g_task_set_task_data(task, new Load{std::move(paths), project ? std::optional<Project>(*project) : std::nullopt, {}, {}}, +[](gpointer p) { delete static_cast<Load*>(p); });
    g_task_set_return_on_cancel(task, FALSE);
    g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
      auto& load = *static_cast<Load*>(data);
      try {
        for (const auto& path : load.paths) load.files.push_back(read_attachment(path, cancel, load.project ? &*load.project : nullptr));
      } catch (const std::exception& e) { load.error = e.what(); }
      g_task_return_boolean(task, TRUE);
    });
    g_object_unref(task);
  }
  void choose_files() {
    const auto id = selected;
    auto* d = gtk_file_chooser_dialog_new("Attach text, source, PDF, PNG or JPEG", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Attach", GTK_RESPONSE_OK, nullptr);
    if (auto* p = profiles.project(project_id)) gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), p->root.c_str());
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(d), TRUE);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(d), TRUE);
    std::vector<std::string> paths;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
      auto* files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(d));
      for (auto* item = files; item && paths.size() <= max_attachments; item = item->next)
        paths.emplace_back(static_cast<char*>(item->data));
      g_slist_free_full(files, g_free);
    }
    gtk_widget_destroy(d);
    if (id == selected) queue_files(std::move(paths));
  }
  void build_attachments(GtkWidget* right) {
    file_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(right), file_bar, FALSE, FALSE, 0);
    file_list = gtk_combo_box_text_new();
    accessible(file_list, "Pending attachments");
    auto* cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(file_list));
    if (cells) g_object_set(cells->data, "ellipsize", PANGO_ELLIPSIZE_MIDDLE, "max-width-chars", 36, nullptr);
    g_list_free(cells);
    gtk_box_pack_start(GTK_BOX(file_bar), file_list, TRUE, TRUE, 0);
    button(file_bar, "Preview", +[](Chat& s) { s.file_action(false); });
    button(file_bar, "Remove", +[](Chat& s) { s.file_action(true); });
    gtk_widget_show_all(file_bar);
    gtk_widget_hide(file_bar);
    gtk_widget_set_no_show_all(file_bar, TRUE);
    // Intercept URI lists before GtkTextView can paste local paths as text.
    gtk_drag_dest_add_uri_targets(input);
    g_signal_connect(input, "drag-drop", G_CALLBACK(+[](GtkWidget* w, GdkDragContext* c, int, int, guint time, gpointer) -> gboolean {
      auto target = gdk_atom_intern_static_string("text/uri-list");
      if (!g_list_find(gdk_drag_context_list_targets(c), target)) return FALSE;
      gtk_drag_get_data(w, c, target, time);
      return TRUE;
    }), nullptr);
    g_signal_connect(input, "drag-data-received", G_CALLBACK(+[](GtkWidget* w, GdkDragContext* c, int, int,
        GtkSelectionData* data, guint, guint time, gpointer p) {
      if (gtk_selection_data_get_target(data) != gdk_atom_intern_static_string("text/uri-list")) return;
      g_signal_stop_emission_by_name(w, "drag-data-received");
      auto& s = *static_cast<Chat*>(p);
      std::vector<std::string> paths;
      bool valid = !s.cancellable && s.current() && gtk_selection_data_get_length(data) > 0 &&
          gtk_selection_data_get_length(data) <= 32768;
      auto** uris = valid ? gtk_selection_data_get_uris(data) : nullptr;
      for (int i = 0; uris && uris[i]; ++i) {
        char* host = nullptr;
        auto* path = g_filename_from_uri(uris[i], &host, nullptr);
        if (!path || (host && *host && g_ascii_strcasecmp(host, "localhost"))) valid = false;
        if (valid) paths.emplace_back(path);
        g_free(host); g_free(path);
      }
      g_strfreev(uris);
      valid = valid && !paths.empty() && paths.size() <= max_attachments;
      gtk_drag_finish(c, valid, FALSE, time);
      if (valid) s.queue_files(std::move(paths));
      else s.message("Drop up to four local files while Chat is idle.");
    }), this);
  }
  void refresh_projects() {
    selecting_project = true;
    auto* combo = GTK_COMBO_BOX_TEXT(project_picker);
    gtk_combo_box_text_remove_all(combo);
    gtk_combo_box_text_append(combo, "none", "No project");
    for (const auto& p : profiles.projects) gtk_combo_box_text_append(combo, p.id.c_str(), p.name.c_str());
    // Keep orphaned histories accessible without granting default server tools.
    std::vector<std::string> missing;
    for (const auto& t : threads) {
      if (t.project_id.empty() || profiles.project(t.project_id) ||
          std::find(missing.begin(), missing.end(), t.project_id) != missing.end()) continue;
      missing.push_back(t.project_id);
      gtk_combo_box_text_append(combo, t.project_id.c_str(), ("Disconnected " + t.project_id.substr(0, 8)).c_str());
    }
    gtk_combo_box_text_append(combo, "new", "New project…");
    const auto* project = profiles.project(project_id);
    if (!project && std::find(missing.begin(), missing.end(), project_id) == missing.end()) project_id.clear();
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), project_id.empty() ? "none" : project_id.c_str());
    gtk_widget_set_tooltip_text(project_picker, project ? project->root.c_str() : "Select a project or create one");
    gtk_widget_set_tooltip_text(project_options, project ? "Project permissions" : "New project");
    gtk_entry_set_placeholder_text(GTK_ENTRY(search_chats), project_id.empty() ? "Search unassigned chats" : "Search this project");
    selecting_project = false;
  }
  void activate_project(ServerProfiles next, std::string id) {
    if (cancellable || !settings_ok || !history_ok) return;
    next.selected_project = next.project(id) ? id : "";
    save_server_profiles(settings_path, next);
    if (project_id != id) select("");
    profiles = std::move(next);
    project_id = std::move(id);
    rebuilding = true;
    gtk_entry_set_text(GTK_ENTRY(search_chats), "");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(archived), FALSE);
    refresh_projects();
    rebuild();
    const auto* p = profiles.project(project_id);
    if (p) message(p->name + " • " + p->root + (p->reads ? " • Read" : "") +
        (p->edits ? " • Reviewed edits" : "") + " • Shell disabled");
    else message(project_id.empty() ? "No project. Server tool settings apply." :
        "Disconnected project. View, export or delete these chats. Sending is disabled.");
  }
  void save_project(Project project, bool adding) {
    auto next = edited_profiles();
    const auto id = project.id;
    bool rebound = false;
    if (adding) next.projects.push_back(project);
    else {
      auto it = std::find_if(next.projects.begin(), next.projects.end(), [&](const auto& p) { return p.id == id; });
      if (it == next.projects.end() || it->root != project.root) throw std::runtime_error("Project directory cannot be changed.");
      rebound = it->identity != project.identity;
      *it = project;
    }
    activate_project(std::move(next), id);
    for (auto& t : threads) if (t.project_id == id) {
      t.approved_destination.clear();
      if (rebound || !project.reads) pending_files.erase(t.id);
    }
    refresh_files();
    if (adding) new_thread();
  }
  void remove_project() {
    auto next = edited_profiles();
    const auto id = project_id;
    std::erase_if(next.projects, [&](const auto& p) { return p.id == id; });
    activate_project(std::move(next), "");
    for (auto& t : threads) if (t.project_id == id) {
      pending_files.erase(t.id);
      t.approved_destination.clear();
    }
  }
  void configure_project(bool adding) {
    if (cancellable || !settings_ok || !history_ok) return;
    const auto* existing = adding ? nullptr : profiles.project(project_id);
    if (!adding && !existing) return;
    const auto original = existing ? *existing : Project{};
    auto* dialog = gtk_dialog_new_with_buttons(adding ? "New project" : "Project permissions",
        GTK_WINDOW(window), GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_OK, nullptr);
    if (!adding) gtk_dialog_add_button(GTK_DIALOG(dialog), "_Remove project…", 1);
    auto* box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 16);
    gtk_box_set_spacing(GTK_BOX(box), 10);
    auto pack = [&](GtkWidget* widget) { gtk_box_pack_start(GTK_BOX(box), widget, FALSE, FALSE, 0); };
    auto* name = gtk_entry_new();
    accessible(name, "Project name");
    gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Project name");
    gtk_entry_set_text(GTK_ENTRY(name), original.name.c_str());
    pack(name);
    auto* directory_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    pack(directory_row);
    auto* folder = gtk_entry_new();
    accessible(folder, "Project directory");
    gtk_entry_set_placeholder_text(GTK_ENTRY(folder), "Absolute project directory");
    gtk_entry_set_text(GTK_ENTRY(folder), original.root.c_str());
    gtk_editable_set_editable(GTK_EDITABLE(folder), adding);
    gtk_box_pack_start(GTK_BOX(directory_row), folder, TRUE, TRUE, 0);
    if (adding) {
      auto* browse = gtk_button_new_with_label("Browse…");
      gtk_box_pack_start(GTK_BOX(directory_row), browse, FALSE, FALSE, 0);
      g_signal_connect(browse, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
        auto* parent = gtk_widget_get_toplevel(GTK_WIDGET(button));
        auto* chooser = gtk_file_chooser_dialog_new("Choose project directory", GTK_WINDOW(parent),
            GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Cancel", GTK_RESPONSE_CANCEL, "_Select", GTK_RESPONSE_ACCEPT, nullptr);
        gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(chooser), TRUE);
        if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
          auto* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
          if (path && g_utf8_validate(path, -1, nullptr)) gtk_entry_set_text(GTK_ENTRY(data), path);
          g_free(path);
        }
        gtk_widget_destroy(chooser);
      }), folder);
    }
    auto* reads = gtk_check_button_new_with_label("Read, list, search and attach project files");
    auto* edits = gtk_check_button_new_with_label("Create files and apply patches after diff review");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reads), original.reads);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(edits), original.edits);
    pack(reads); pack(edits);
    auto* info = gtk_label_new("This folder has its own conversations and permissions. Each tool call asks for approval. Server tools, shell commands and Git helpers are disabled here. Approved results go to the selected model server.");
    gtk_label_set_line_wrap(GTK_LABEL(info), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(info), 52);
    pack(info);
    gtk_widget_show_all(box);
    for (;;) {
      int response = gtk_dialog_run(GTK_DIALOG(dialog));
      if (response != 1 && response != GTK_RESPONSE_OK) break;
      try {
        if (response == 1) {
          if (!confirm("Disconnect project? Its files stay on disk. Existing chats remain available for viewing and export without tool access. Pending attachments will be discarded.")) continue;
          remove_project();
        } else {
          auto project = new_project(gtk_entry_get_text(GTK_ENTRY(name)), gtk_entry_get_text(GTK_ENTRY(folder)));
          if (!adding) {
            project.id = original.id;
            if (project.identity != original.identity && !confirm("This directory has been replaced. Bind these chats and permissions to the replacement at the same path?")) continue;
          }
          project.reads = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(reads));
          project.edits = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(edits));
          save_project(std::move(project), adding);
        }
        break;
      } catch (const std::exception& e) { error_dialog(e.what()); }
    }
    gtk_widget_destroy(dialog);
    refresh_projects();
  }
  void build_projects(GtkWidget* side) {
    auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(side), row, FALSE, FALSE, 0);
    project_picker = gtk_combo_box_text_new();
    accessible(project_picker, "Project");
    auto* cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(project_picker));
    if (cells) g_object_set(cells->data, "ellipsize", PANGO_ELLIPSIZE_END, "max-width-chars", 14, nullptr);
    g_list_free(cells);
    gtk_box_pack_start(GTK_BOX(row), project_picker, TRUE, TRUE, 0);
    project_options = button(row, "…", +[](Chat& s) { s.configure_project(s.project_id.empty()); });
    accessible(project_options, "Project settings");
    g_signal_connect(project_picker, "changed", G_CALLBACK(+[](GtkComboBox* picker, gpointer data) {
      auto& s = *static_cast<Chat*>(data);
      auto* key = gtk_combo_box_get_active_id(picker);
      if (!key || s.selecting_project) return;
      if (s.cancellable) { s.refresh_projects(); return; }
      const std::string id(key);
      try {
        if (id == "new") s.configure_project(true);
        else s.activate_project(s.edited_profiles(), id == "none" ? "" : id);
      } catch (const std::exception& e) { s.refresh_projects(); s.error_dialog(e.what()); }
    }), this);
  }
  void build_management(GtkWidget* side) {
    search_chats = gtk_search_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(search_chats), 12);
    gtk_entry_set_max_length(GTK_ENTRY(search_chats), 256);
    gtk_widget_set_tooltip_text(search_chats, "Search this chat list, including archived chats (Ctrl+Shift+F)");
    accessible(search_chats, "Search conversations in the current list");
    gtk_box_pack_start(GTK_BOX(side), search_chats, FALSE, FALSE, 0);
    g_signal_connect(search_chats, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, gpointer p) {
      auto& s = *static_cast<Chat*>(p);
      if (s.window && !s.rebuilding) s.rebuild(false);
    }), this);
    auto* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(side), actions, FALSE, FALSE, 0);
    manage = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(manage), "Manage ▾");
    gtk_box_pack_start(GTK_BOX(actions), manage, TRUE, TRUE, 0);
    auto* menu = gtk_menu_new();
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(manage), menu);
    const auto add = [&](const char* label, void (*fn)(Chat&)) {
      auto* item = gtk_menu_item_new_with_label(label);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
      g_object_set_data(G_OBJECT(item), "action", reinterpret_cast<gpointer>(fn));
      g_signal_connect(item, "activate", G_CALLBACK(+[](GtkWidget* w, gpointer p) {
        auto& s = *static_cast<Chat*>(p);
        auto action = reinterpret_cast<void (*)(Chat&)>(g_object_get_data(G_OBJECT(w), "action"));
        try { action(s); }
        catch (const std::exception& error) { s.error_dialog(error.what()); }
      }), this);
      return item;
    };
    add("Rename…", +[](Chat& s) { s.rename_thread(); });
    pin_item = add("Pin", +[](Chat& s) { s.change_metadata(Metadata::Pin); });
    archive_item = add("Archive", +[](Chat& s) { s.change_metadata(Metadata::Archive); });
    add("Export Markdown…", +[](Chat& s) { s.export_thread(true); });
    add("Export plain text…", +[](Chat& s) { s.export_thread(false); });
    gtk_widget_show_all(menu);
    archived = gtk_toggle_button_new_with_label("Archived");
    gtk_box_pack_start(GTK_BOX(actions), archived, TRUE, TRUE, 0);
    g_signal_connect(archived, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer p) {
      auto& s = *static_cast<Chat*>(p);
      if (s.rebuilding) return;
      gtk_entry_set_text(GTK_ENTRY(s.search_chats), "");
      s.rebuild(false);
    }), this);
  }
  void show_find() {
    gtk_widget_show(find_bar);
    find_text(false, true);
    gtk_widget_grab_focus(find_entry);
    gtk_editable_select_region(GTK_EDITABLE(find_entry), 0, -1);
  }
  void find_text(bool backwards, bool restart = false) {
    if (!gtk_widget_get_visible(find_bar)) return;
    const auto* query = gtk_entry_get_text(GTK_ENTRY(find_entry));
    auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(transcript));
    GtkTextIter first, last, a, b;
    gtk_text_buffer_get_bounds(buffer, &first, &last);
    gtk_label_set_text(GTK_LABEL(find_result), "");
    if (!*query) { gtk_text_buffer_place_cursor(buffer, &last); return; }
    auto from = backwards ? last : first;
    const bool continuing = !restart && gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
    if (continuing) from = backwards ? a : b;
    const auto search = backwards ? gtk_text_iter_backward_search : gtk_text_iter_forward_search;
    const auto flags = static_cast<GtkTextSearchFlags>(GTK_TEXT_SEARCH_CASE_INSENSITIVE | GTK_TEXT_SEARCH_TEXT_ONLY);
    if (!search(&from, query, flags, &a, &b, nullptr)) {
      if (!continuing || !search(backwards ? &last : &first, query, flags, &a, &b, nullptr)) {
        gtk_text_buffer_place_cursor(buffer, &last);
        gtk_label_set_text(GTK_LABEL(find_result), "No matches");
        return;
      }
      gtk_label_set_text(GTK_LABEL(find_result), "Wrapped");
    }
    follow_transcript = false;
    gtk_text_buffer_select_range(buffer, &a, &b);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(transcript), gtk_text_buffer_get_insert(buffer), 0, TRUE, 0, 0.4);
  }
  void build_find(GtkWidget* right) {
    find_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(right), find_bar, FALSE, FALSE, 0);
    find_entry = gtk_search_entry_new();
    accessible(find_entry, "Find in conversation");
    gtk_entry_set_placeholder_text(GTK_ENTRY(find_entry), "Find in conversation");
    gtk_entry_set_max_length(GTK_ENTRY(find_entry), 512);
    gtk_box_pack_start(GTK_BOX(find_bar), find_entry, TRUE, TRUE, 0);
    find_result = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(find_bar), find_result, FALSE, FALSE, 0);
    button(find_bar, "Previous", +[](Chat& s) { s.find_text(true); });
    button(find_bar, "Next", +[](Chat& s) { s.find_text(false); });
    button(find_bar, "Close", +[](Chat& s) { gtk_widget_hide(s.find_bar); gtk_widget_grab_focus(s.input); });
    gtk_widget_show_all(find_bar);
    gtk_widget_hide(find_bar);
    gtk_widget_set_no_show_all(find_bar, TRUE);
    g_signal_connect(find_entry, "search-changed", G_CALLBACK(+[](GtkSearchEntry*, gpointer p) {
      static_cast<Chat*>(p)->find_text(false, true);
    }), this);
    g_signal_connect(window, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* e, gpointer p) -> gboolean {
      auto& s = *static_cast<Chat*>(p);
      if ((e->state & GDK_CONTROL_MASK) && (e->state & GDK_SHIFT_MASK) && gdk_keyval_to_lower(e->keyval) == GDK_KEY_f) {
        gtk_widget_grab_focus(s.search_chats);
        gtk_editable_select_region(GTK_EDITABLE(s.search_chats), 0, -1);
        return TRUE;
      }
      if ((e->state & GDK_CONTROL_MASK) && e->keyval == GDK_KEY_f) { s.show_find(); return TRUE; }
      if (!gtk_widget_get_visible(s.find_bar)) return FALSE;
      if (e->keyval == GDK_KEY_Escape) {
        gtk_widget_hide(s.find_bar); gtk_widget_grab_focus(s.input); return TRUE;
      }
      if (e->keyval == GDK_KEY_F3 || (gtk_widget_has_focus(s.find_entry) &&
          (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter))) {
        s.find_text(e->state & GDK_SHIFT_MASK); return TRUE;
      }
      return FALSE;
    }), this);
  }
  static int transcript_offset(GtkTextView* view, GdkEventButton* event) {
    const auto type = gtk_text_view_get_window_type(view, event->window);
    if (type != GTK_TEXT_WINDOW_TEXT) return -1;
    int x, y;
    gtk_text_view_window_to_buffer_coords(view, type, event->x, event->y, &x, &y);
    GtkTextIter iter;
    if (!gtk_text_view_get_iter_at_position(view, &iter, nullptr, x, y)) return -1;
    return gtk_text_iter_get_offset(&iter);
  }
  void open_link(const std::string& url, guint32 time) {
    auto* dialog = permission_dialog("Open link in browser?", url);
    gtk_dialog_add_button(GTK_DIALOG(dialog), "_Open link", GTK_RESPONSE_OK);
    const int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (!window || response != GTK_RESPONSE_OK) return;
    GError* error = nullptr;
    if (!gtk_show_uri_on_window(GTK_WINDOW(window), url.c_str(), time, &error)) {
      message("Could not open this link in the browser.");
      g_clear_error(&error);
    }
  }
  void build() {
    window = gtk_application_window_new(app); gtk_window_set_title(GTK_WINDOW(window), "Midnight Chat");
    gtk_window_set_icon_name(GTK_WINDOW(window), "midnightbsd-chat");
    gtk_window_set_default_size(GTK_WINDOW(window), 900, 620);
    auto* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8); gtk_container_set_border_width(GTK_CONTAINER(outer), 10);
    gtk_container_add(GTK_CONTAINER(window), outer);
    auto* servers = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(outer), servers, FALSE, FALSE, 0);
    auto* server_label = gtk_label_new_with_mnemonic("Ser_ver:");
    gtk_box_pack_start(GTK_BOX(servers), server_label, FALSE, FALSE, 0);
    server = gtk_combo_box_text_new(); accessible(server, "Server");
    gtk_label_set_mnemonic_widget(GTK_LABEL(server_label), server);
    auto* cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(server));
    for (auto* cell = cells; cell; cell = cell->next)
      g_object_set(cell->data, "ellipsize", PANGO_ELLIPSIZE_END, "max-width-chars", 28, nullptr);
    g_list_free(cells);
    gtk_box_pack_start(GTK_BOX(servers), server, TRUE, TRUE, 0);
    add_server = button(servers, "_Add server…", +[](Chat& s) { s.configure(true); });
    remove_server = button(servers, "Remove server…", +[](Chat& s) { s.delete_server(); });
    g_signal_connect(server, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer data) {
      auto& self = *static_cast<Chat*>(data);
      const char* id = gtk_combo_box_get_active_id(combo);
      if (!self.selecting_server && id) self.switch_server(id);
    }), this);
    auto* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6); gtk_box_pack_start(GTK_BOX(outer), bar, FALSE, FALSE, 0);
    auto* label = gtk_label_new_with_mnemonic("_Model:"); gtk_box_pack_start(GTK_BOX(bar), label, FALSE, FALSE, 0);
    model = gtk_combo_box_text_new_with_entry(); accessible(model, "Model");
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), model);
    gtk_entry_set_max_length(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(model))), 256);
    gtk_box_pack_start(GTK_BOX(bar), model, TRUE, TRUE, 0);
    refresh = button(bar, "_Refresh models", +[](Chat& s) { s.start(true); });
    detect = button(bar, "Ca_pacity", +[](Chat& s) { s.start(true, false, {}, true); });
    gtk_widget_set_tooltip_text(detect, "Check context, vision, tool and reasoning support without sending a conversation");
    settings_button = button(bar, "S_ettings", +[](Chat& s) { s.configure(); });
    stats_button = button(bar, "Stats", +[](Chat& s) { s.show_stats(); });
    gtk_widget_set_tooltip_text(stats_button, "Show per-model token usage and throughput for this session");
    tls_warning = gtk_label_new("⚠ TLS certificate verification is disabled for this server. Its identity cannot be verified.");
    gtk_widget_set_no_show_all(tls_warning, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(tls_warning), GTK_STYLE_CLASS_WARNING);
    gtk_box_pack_start(GTK_BOX(outer), tls_warning, FALSE, FALSE, 0);
    auto* pane = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL); gtk_paned_set_position(GTK_PANED(pane), 210);
    gtk_box_pack_start(GTK_BOX(outer), pane, TRUE, TRUE, 0);
    auto* side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); gtk_paned_pack1(GTK_PANED(pane), side, FALSE, FALSE);
    build_projects(side);
    new_chat = button(side, "_New conversation", +[](Chat& s) { s.new_thread(); });
    build_management(side);
    list = gtk_list_box_new(); accessible(list, "Conversations");
    auto* empty = gtk_label_new("No conversations");
    gtk_widget_show(empty);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(list), empty);
    gtk_box_pack_start(GTK_BOX(side), scroll(list), TRUE, TRUE, 0);
    remove = button(side, "_Delete conversation", +[](Chat& s) { s.delete_thread(); });
    compact_button = button(side, "_Compact now", +[](Chat& s) { s.start(false, true); });
    reset = button(side, "Reset conte_xt", +[](Chat& s) { s.reset_context(); });
    temporary_chat = button(side, "Temporar_y chat", +[](Chat& s) { s.new_thread(true); });
    gtk_widget_set_tooltip_text(temporary_chat, "New conversation kept in memory only until deletion or exit");
    auto* right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); gtk_widget_set_margin_start(right, 8);
    gtk_paned_pack2(GTK_PANED(pane), right, TRUE, FALSE);
    build_find(right);
    transcript = gtk_text_view_new(); accessible(transcript, "Conversation transcript");
    display.init(GTK_TEXT_VIEW(transcript));
    gtk_widget_set_tooltip_text(transcript, "Right-click a message to branch here or copy a reply, code or link.");
    g_signal_connect(transcript, "button-press-event", G_CALLBACK(+[](GtkWidget* view, GdkEventButton* e, gpointer p) -> gboolean {
      auto& s = *static_cast<Chat*>(p);
      s.popup_offset = e->button == 3 ? transcript_offset(GTK_TEXT_VIEW(view), e) : -1;
      return FALSE;
    }), this);
    g_signal_connect(transcript, "populate-popup", G_CALLBACK(+[](GtkTextView* view, GtkWidget* menu, gpointer p) {
      auto& s = *static_cast<Chat*>(p);
      if (!GTK_IS_MENU_SHELL(menu) || !s.current()) return;
      auto* buffer = gtk_text_view_get_buffer(view);
      GtkTextIter iter;
      gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
      const int at = s.popup_offset >= 0 ? s.popup_offset : gtk_text_iter_get_offset(&iter);
      s.display.populate(GTK_MENU_SHELL(menu), *s.current(), at);
      const auto index = s.display.message_at(at);
      if (index < s.current()->messages.size() && !s.cancellable) {
        auto* item = gtk_menu_item_new_with_label("Branch from here");
        g_object_set_data_full(G_OBJECT(item), "source", g_strdup(s.selected.c_str()), g_free);
        g_object_set_data(G_OBJECT(item), "index", GSIZE_TO_POINTER(index));
        g_signal_connect(item, "activate", G_CALLBACK(+[](GtkWidget* w, gpointer data) {
          auto& chat = *static_cast<Chat*>(data);
          if (chat.selected == static_cast<const char*>(g_object_get_data(G_OBJECT(w), "source")))
            chat.branch_here(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(w), "index")));
        }), p);
        gtk_menu_shell_prepend(GTK_MENU_SHELL(menu), item);
        gtk_widget_show(item);
      }
      s.popup_offset = -1;
    }), this);
    g_signal_connect(transcript, "event-after", G_CALLBACK(+[](GtkTextView* view, GdkEvent* event, gpointer p) {
      if (event->type != GDK_BUTTON_RELEASE || event->button.button != 1 ||
          gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(view))) return;
      auto& s = *static_cast<Chat*>(p);
      const int offset = transcript_offset(view, &event->button);
      if (auto index = s.display.version_at(offset)) {
        s.view_versions(index);
        return;
      }
      const auto url = s.display.link(offset);
      if (!url.empty()) s.open_link(url, event->button.time);
    }), this);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(transcript), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(transcript), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(transcript), 12); gtk_text_view_set_right_margin(GTK_TEXT_VIEW(transcript), 12);
    auto* transcript_window = scroll(transcript);
    gtk_box_pack_start(GTK_BOX(right), transcript_window, TRUE, TRUE, 0);
    transcript_scroll = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(transcript_window));
    g_signal_connect(transcript_scroll, "changed", G_CALLBACK(+[](GtkAdjustment*, gpointer p) {
      static_cast<Chat*>(p)->scroll_transcript_to_end();
    }), this);
    g_signal_connect(transcript_scroll, "value-changed", G_CALLBACK(+[](GtkAdjustment* adjustment, gpointer p) {
      auto& s = *static_cast<Chat*>(p); if (s.scrolling_transcript) return;
      // A user scroll that leaves the bottom stops following until the next message.
      const double bottom = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);
      if (gtk_adjustment_get_value(adjustment) < bottom - 1) s.follow_transcript = false;
    }), this);
    input = gtk_text_view_new(); accessible(input, "Message"); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(input), GTK_WRAP_WORD_CHAR);
    build_attachments(right);
    auto* input_scroll = scroll(input); gtk_widget_set_size_request(input_scroll, -1, 88);
    gtk_box_pack_start(GTK_BOX(right), input_scroll, FALSE, FALSE, 0);
    gtk_widget_set_tooltip_text(input, "Ctrl+Enter sends. Enter inserts a new line. An empty Send retries an unanswered message.");
    auto* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6); gtk_box_pack_start(GTK_BOX(right), actions, FALSE, FALSE, 0);
    send = button(actions, "_Send / Retry", +[](Chat& s) { s.start(false); });
    stop = button(actions, "S_top", +[](Chat& s) { if (s.cancellable) g_cancellable_cancel(s.cancellable); });
    attach = button(actions, "Attach…", +[](Chat& s) { s.choose_files(); });
    gtk_widget_set_tooltip_text(attach, "Attach text, source, PDF, PNG or JPEG. You can also drop files into the editor.");
    prompts = button(actions, "Prompts…", +[](Chat& s) { s.prompt_dialog(); });
    button(actions, "↓ Bottom", +[](Chat& s) {
      s.follow_transcript = true;
      s.scroll_transcript_to_end();
    });
    button(actions, "_Find", +[](Chat& s) { s.show_find(); });
    markdown = gtk_check_button_new_with_label("Markdown");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(markdown), TRUE);
    gtk_widget_set_tooltip_text(markdown, "Format assistant replies. Turn off to see the original text.");
    gtk_box_pack_end(GTK_BOX(actions), markdown, FALSE, FALSE, 0);
    g_signal_connect(markdown, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer p) {
      static_cast<Chat*>(p)->render(true);
    }), this);
    status = gtk_label_new("Configure a local server in Settings, then refresh models.");
    gtk_label_set_line_wrap(GTK_LABEL(status), TRUE); gtk_label_set_xalign(GTK_LABEL(status), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(status), 100); gtk_box_pack_start(GTK_BOX(outer), status, FALSE, FALSE, 0);
    g_signal_connect(list, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer p) {
      auto& s = *static_cast<Chat*>(p); if (s.rebuilding || !row) return;
      s.select(static_cast<const char*>(g_object_get_data(G_OBJECT(row), "thread"))); s.render();
    }), this);
    g_signal_connect(input, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* event, gpointer p) -> gboolean {
      if ((event->state & GDK_CONTROL_MASK) && (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter)) {
        static_cast<Chat*>(p)->start(false); return TRUE;
      } return FALSE;
    }), this);
    g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer p) {
      auto& s = *static_cast<Chat*>(p); s.window = nullptr;
      if (s.stats_window) gtk_widget_destroy(s.stats_window);
      if (s.cancellable) g_cancellable_cancel(s.cancellable);
    }), this);
    try { profiles = load_server_profiles(settings_path); settings = chosen(profiles).settings; refresh_servers(); }
    catch (const std::exception& e) { settings_ok = false; message(std::string("Settings were not loaded or overwritten: ") + e.what()); }
    gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(model))), settings.model.c_str());
    try { threads = load_threads(history_path); }
    catch (const std::exception& e) { history_ok = false; message(std::string("History was not loaded or overwritten: ") + e.what()); }
    project_id = profiles.selected_project;
    refresh_projects();
    if (threads.empty() && history_ok) new_thread();
    else rebuild();
    gtk_widget_show_all(window); gtk_widget_grab_focus(input); sensitivity();
  }
};
}
int main(int argc, char** argv) {
  Chat chat;
  chat.app = gtk_application_new("org.midnightbsd.Chat", G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect(chat.app, "activate", G_CALLBACK(+[](GtkApplication*, gpointer p) {
    auto& s = *static_cast<Chat*>(p);
    try {
      if (s.window) gtk_window_present(GTK_WINDOW(s.window)); else s.build();
    } catch (const std::exception& error) {
      g_printerr("Could not open Midnight Chat: %s\n", error.what());
      s.startup_failed = true; g_application_quit(G_APPLICATION(s.app));
    }
  }), &chat);
  const int result = g_application_run(G_APPLICATION(chat.app), argc, argv);
  g_object_unref(chat.app); return chat.startup_failed ? 1 : result;
}
